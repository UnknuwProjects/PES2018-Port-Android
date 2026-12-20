#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

// Upload economy for what a draw reads besides its textures.
//
// The frame arena is a bump allocator reset every submission, so the old
// caches died with it: constant windows were recopied every frame (1.5 MB
// a frame in a match, window cache 49% at four entries), and vertex ranges
// were copied on every fetch rebuild (12 MB a frame, 0 reused -- the
// page-watch stamp that was meant to vouch for a copy is never issued
// while the guest-memory shadow is off, so no copy was ever reusable).
//
// The fix is a reserved head on each frame slot's share of the arena
// (Layout below). The bump allocator starts past it, so its bytes survive
// from one visit to a slot to the next -- and a slot is only revisited
// after its fence, so nothing the GPU is still reading is overwritten.
// Inside the reserve: rings of constant windows and fetch blocks, and a
// block store of vertex copies that persist across frames.
//
// Two rules keep it honest:
//  - Pinning. An entry a draw of the current submission references is
//    pinned to that submission and is never overwritten or evicted until
//    the slot comes round again. A ring that cannot claim an unpinned
//    place falls back to a transient arena copy, exactly as before.
//  - Validation. A cached fetch block points into arena copies of guest
//    vertex buffers. Matching fetch registers alone do not make it
//    reusable: the title can rewrite a dynamic vertex buffer between two
//    draws without touching those registers. Reuse therefore also needs
//    every copied range to still be resident (same generation), and to
//    carry a page-watch stamp that is still unwritten, a content
//    signature that still matches, or a shadow range the watch can
//    refresh before the block is reused.
namespace vk::renderer::detail::fetchcache
{
    struct Range
    {
        uint32_t physical = 0;
        uint32_t bytes = 0;
        uint64_t stamp = 0;   // zero: fall back to the signature
        uint64_t signature = 0;
        bool shadow = false;  // validated by refreshing the shadow pages
        // The persistent vertex copy this range points at, if any. A fetch
        // block outlives the frame only while every range it names is
        // still resident at the generation it was assembled against; a
        // range with no copy key points at a transient copy and the block
        // is good for its own submission only.
        uint64_t copyKey = 0;
        uint64_t generation = 0;
    };

    enum class Verdict { Reuse, KeyChanged, Untracked, Written };

    // Four independent lanes: the old serial FNV multiply chain ran over
    // every word of every small range on both rebuild and reuse, hundreds
    // of times a frame. This keeps the same all-words coverage with no
    // serial dependency between neighbouring words.
    inline uint64_t Signature(const uint32_t* words, uint32_t count)
    {
        uint64_t lane[4] = {0xCBF29CE484222325ull, 0x9E3779B97F4A7C15ull,
                            0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull};
        uint32_t i = 0;
        for (; i + 4 <= count; i += 4)
        {
            lane[0] += words[i];
            lane[1] += uint64_t(words[i + 1]) << 17;
            lane[2] += uint64_t(words[i + 2]) << 33;
            lane[3] += uint64_t(words[i + 3]) << 49;
            lane[0] = (lane[0] << 7) | (lane[0] >> 57);
            lane[1] = (lane[1] << 11) | (lane[1] >> 53);
            lane[2] = (lane[2] << 13) | (lane[2] >> 51);
            lane[3] = (lane[3] << 17) | (lane[3] >> 47);
        }
        for (; i < count; i++)
            lane[i & 3] += uint64_t(words[i]) << ((i * 7) & 31);
        uint64_t out = lane[0] ^ lane[1] ^ lane[2] ^ lane[3] ^ count;
        out ^= out >> 33;
        out *= 0xff51afd7ed558ccdull;
        out ^= out >> 33;
        return out ? out : 1;
    }

    template <typename Unwritten>
    inline Verdict Decide(bool keyMatches, const std::vector<Range>& ranges,
                          Unwritten&& unwritten)
    {
        if (!keyMatches) return Verdict::KeyChanged;
        for (const Range& range : ranges)
        {
            if (!range.stamp && !range.signature && !range.shadow)
                return Verdict::Untracked;
            if (!unwritten(range)) return Verdict::Written;
        }
        return Verdict::Reuse;
    }

    // The fetch-file dwords an assembled block actually depends on, as one
    // stamp: the two dwords of each vertex fetch slot the program reads, and
    // dwords 3 and 4 of each texture slot either stage samples -- the
    // exponent adjust and the LOD bias are all a shader takes from a texture
    // constant (shader_translator.cpp). Stamping the whole 192-dword file
    // rebuilt the block whenever any texture address changed, which is most
    // draws, even when the vertex buffers and biases it holds were the same.
    // `stampAt` answers for one dword of the file, by its index in it.
    // Equality is sound across different slot sets: assembly copies the whole
    // file, so a dword written since assembly carries a stamp past every
    // stamp the entry was keyed on, and the comparison misses.
    template <typename StampAt>
    inline uint64_t FetchStamp(const uint32_t subs[3], uint32_t textureMask,
                               StampAt&& stampAt)
    {
        uint64_t newest = 0;
        for (uint32_t sub = 0; sub < 3; sub++)
            for (uint32_t group = 0; group < 32; group++)
            {
                if (!(subs[sub] & (1u << group))) continue;
                for (uint32_t word = 0; word < 2; word++)
                {
                    const uint64_t stamp =
                        stampAt(group * 6 + sub * 2 + word);
                    if (stamp > newest) newest = stamp;
                }
            }
        for (uint32_t slot = 0; slot < 32; slot++)
        {
            if (!(textureMask & (1u << slot))) continue;
            for (uint32_t word = 3; word < 5; word++)
            {
                const uint64_t stamp = stampAt(slot * 6 + word);
                if (stamp > newest) newest = stamp;
            }
        }
        return newest;
    }

    // How far each used vertex slot reaches, as one fingerprint: assembly
    // copies lowest..highest by the slot's stride and tail, so two programs
    // naming the same slots at different strides assemble different blocks
    // from the same fetch registers and must not share one.
    inline uint64_t FetchShape(const uint32_t subs[3],
                               const uint32_t stride[96],
                               const uint32_t tail[96])
    {
        uint64_t shape = 0xCBF29CE484222325ull;
        const auto mix = [&shape](uint64_t value) {
            shape ^= value;
            shape *= 0x100000001B3ull;
        };
        for (uint32_t sub = 0; sub < 3; sub++)
            for (uint32_t group = 0; group < 32; group++)
            {
                if (!(subs[sub] & (1u << group))) continue;
                const uint32_t slot = group * 3 + sub;
                mix(slot + 1);
                mix(stride[slot]);
                mix(tail[slot]);
            }
        return shape;
    }

    // ---- the reserved head of a slot ------------------------------------
    //
    // Offsets are from the slot's base. Every ring place is strided to the
    // uniform alignment so its offset can go straight into a dynamic
    // descriptor. The vertex store is sized off the slot: a share under
    // 64 MB keeps constants only, because there the transient copies need
    // the room more than persistence does. A reserve that would take half
    // the slot is no reserve at all (reserve == 0: everything transient,
    // as before this economy existed).
    // A place a draw of the current submission references is pinned to it,
    // so the rings must hold a whole frame's distinct windows and fetch
    // keys, not just the set that repeats across frames. A match frame
    // records 350-550 draws and the vertex window's stamp moves on nearly
    // every one (a new matrix, new bones), so at 64 places a stage the
    // ring pinned out a sixth of the way through the frame: every later
    // window copied transiently, was kept nowhere, and its repeat missed
    // again -- a 25% window hit rate and about 1 MB of constants copied a
    // frame on the device log this sizing answers. The rings are sized to
    // the frame instead: 512 places a stage, and 256 for fetch blocks
    // (172 rebuilds a frame on the same log, and a fetch entry is the
    // wider scan), about 4.4 MB more reserve a slot against a share of
    // well over 64 MB. A place that survives the frame is also what the partial window copy
    // below patches, so the sizing and the patch are one mechanism.
    inline constexpr uint32_t kWindowPlaces = 512;  // a stage
    inline constexpr uint32_t kFetchPlaces = 256;
    inline constexpr uint32_t kBoolPlaces = 8;
    inline constexpr uint32_t kLoopPlaces = 8;
    inline constexpr uint32_t kWindowBytes = 256 * 16;
    inline constexpr uint32_t kFetchBytes = 96 * 16;
    // Below this a vertex range is copied transiently: the store's block
    // overhead and the signature read are not repaid on a small range, and
    // the fetch block naming it simply stays a one-submission block.
    inline constexpr uint32_t kPersistMinBytes = 1024;

    struct Layout
    {
        uint32_t header = 0;       // magic + sizes, checked on each visit
        uint32_t windows = 0;      // [2][kWindowPlaces] of windowStride
        uint32_t windowStride = 0;
        uint32_t bools = 0;        // [kBoolPlaces] of boolStride
        uint32_t boolStride = 0;
        uint32_t loops = 0;        // [kLoopPlaces] of loopStride
        uint32_t loopStride = 0;
        uint32_t fetches = 0;      // [kFetchPlaces] of fetchStride
        uint32_t fetchStride = 0;
        uint32_t vertex = 0;       // the block store's region
        uint32_t vertexBytes = 0;
        uint32_t reserve = 0;      // the bump allocator starts here
    };

    inline uint32_t AlignUp(uint32_t value, uint32_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    inline Layout MakeLayout(uint32_t alignment, uint32_t slotBytes)
    {
        Layout layout;
        const uint32_t align = std::max(alignment, 256u);
        layout.windowStride = AlignUp(kWindowBytes, align);
        layout.boolStride = AlignUp(8 * 4, align);
        layout.loopStride = AlignUp(32 * 4, align);
        layout.fetchStride = AlignUp(kFetchBytes, align);
        uint32_t at = AlignUp(64, align);   // the header's place
        layout.windows = at;
        at += 2 * kWindowPlaces * layout.windowStride;
        layout.bools = at;
        at += kBoolPlaces * layout.boolStride;
        layout.loops = at;
        at += kLoopPlaces * layout.loopStride;
        layout.fetches = at;
        at += kFetchPlaces * layout.fetchStride;
        layout.vertex = AlignUp(at, 64u << 10);
        if (slotBytes >= (64u << 20))
            layout.vertexBytes =
                std::min(8u << 20, (slotBytes / 16) & ~((1u << 20) - 1));
        layout.reserve = layout.vertex + layout.vertexBytes;
        if (!slotBytes || layout.reserve > slotBytes / 2)
        {
            layout.vertexBytes = 0;
            layout.reserve = layout.vertex;
            if (!slotBytes || layout.reserve > slotBytes / 2)
                layout.reserve = 0;
        }
        return layout;
    }

    // ---- victim choice ---------------------------------------------------
    //
    // An invalid place first, else the least recently used place that the
    // current submission has not pinned. -1 when every place is pinned:
    // the caller copies transiently rather than overwrite a live draw.
    inline int PickVictim(const bool* valid, const uint64_t* pins,
                          const uint64_t* lastUse, uint32_t places,
                          uint64_t token)
    {
        int best = -1;
        for (uint32_t i = 0; i < places; i++)
        {
            if (!valid[i]) return int(i);
            if (pins[i] == token) continue;
            if (best < 0 || lastUse[i] < lastUse[best]) best = int(i);
        }
        return best;
    }

    // ---- a ring of constant windows --------------------------------------
    //
    // Keyed by the window base and the register stamp over the vec4 the
    // copy holds: a write inside them moves the stamp past the copy's, and
    // one past them is not read. A hit pins the place to the submission.
    //
    // Indexed, not scanned: at 512 places a stage and two windows a draw,
    // the old linear Find/Claim walked up to a thousand entries a draw in
    // a match -- the ring that stopped the copies became a cost of its
    // own. A hash index answers Find, a free list and an LRU list answer
    // Claim, and the newest place of each base is remembered for the
    // partial-copy claim. `examined` counts entries looked at, so the
    // host test can hold the old scan against this.
    template <uint32_t Places>
    struct ConstantRing
    {
        struct Entry
        {
            uint64_t stamp = 0;
            uint32_t base = 0, count = 0;
            uint64_t pin = 0, lastUse = 0;
            bool valid = false;
        };
        Entry entries[Places];
        uint64_t examined = 0;

    private:
        std::unordered_map<uint64_t, std::vector<int>> byKey;
        std::unordered_map<uint32_t, int> newestByBase;
        int prevPlace[Places];
        int nextPlace[Places];
        int lruHead = -1, lruTail = -1;
        int freeHead = -1;
        bool ready = false;
        uint64_t pinToken = 0;
        uint32_t pinned = 0;

        void NoteToken(uint64_t token)
        {
            if (token != pinToken) { pinToken = token; pinned = 0; }
        }

        static uint64_t Key(uint32_t base, uint64_t stamp)
        {
            uint64_t key = stamp + 0x9E3779B97F4A7C15ull * (base + 1);
            key ^= key >> 33;
            key *= 0xff51afd7ed558ccdull;
            key ^= key >> 33;
            return key;
        }

        void Ensure()
        {
            if (ready) return;
            ready = true;
            byKey.reserve(Places * 2);
            for (int i = int(Places) - 1; i >= 0; i--)
            {
                entries[i] = Entry{};
                prevPlace[i] = -1;
                nextPlace[i] = freeHead;
                freeHead = i;
            }
        }

        void Unlink(int place)
        {
            const int prev = prevPlace[place], next = nextPlace[place];
            if (prev >= 0) nextPlace[prev] = next; else lruHead = next;
            if (next >= 0) prevPlace[next] = prev; else lruTail = prev;
            prevPlace[place] = nextPlace[place] = -1;
        }

        void Touch(int place)
        {
            if (place == lruTail) return;
            if (entries[place].valid && (prevPlace[place] >= 0 ||
                                         nextPlace[place] >= 0 ||
                                         place == lruHead))
                Unlink(place);
            prevPlace[place] = lruTail;
            nextPlace[place] = -1;
            if (lruTail >= 0) nextPlace[lruTail] = place;
            else lruHead = place;
            lruTail = place;
        }

        void Forget(int place)
        {
            const Entry& entry = entries[place];
            if (!entry.valid) return;
            const auto it = byKey.find(Key(entry.base, entry.stamp));
            if (it != byKey.end())
            {
                auto& places = it->second;
                places.erase(std::remove(places.begin(), places.end(), place),
                             places.end());
                if (places.empty()) byKey.erase(it);
            }
            const auto newest = newestByBase.find(entry.base);
            if (newest != newestByBase.end() && newest->second == place)
                newestByBase.erase(newest);
        }

    public:
        void Clear()
        {
            ready = false;
            examined = 0;
            byKey.clear();
            newestByBase.clear();
            lruHead = lruTail = freeHead = -1;
            pinToken = 0;
            pinned = 0;
            Ensure();
        }

        // The place holding at least `count` vec4 of this window at this
        // stamp, pinned and touched; -1 on a miss.
        int Find(uint32_t base, uint64_t stamp, uint32_t count,
                 uint64_t token, uint64_t tick)
        {
            Ensure();
            NoteToken(token);
            const auto it = byKey.find(Key(base, stamp));
            if (it == byKey.end()) return -1;
            for (int place : it->second)
            {
                examined++;
                Entry& entry = entries[place];
                if (entry.valid && entry.base == base &&
                    entry.count >= count && entry.stamp == stamp)
                {
                    if (entry.pin != token) pinned++;
                    entry.pin = token;
                    entry.lastUse = tick;
                    Touch(place);
                    newestByBase[base] = place;
                    return place;
                }
            }
            return -1;
        }

        // What a claim displaced: the previous copy in the place, when it
        // was a copy of this same window. Its stamp and vec4 count are
        // what a partial copy patches against (ChangedRuns below).
        struct ClaimResult
        {
            int place = -1;
            uint64_t prevStamp = 0;
            uint32_t prevCount = 0;
            bool prevSameBase = false;
        };

        // A place to copy into, pinned to this submission and marked with
        // the new key; place -1 when every place is pinned by a live draw.
        // Prefers an invalid place, then this base's stale copy, then the
        // least recently used unpinned place -- or, with preferSameBase,
        // this base's stale copy first: its bytes are the previous window,
        // so only the vec4 written since need cross into the arena again.
        // The small bool/loop rings keep the invalid-first order: every
        // entry there shares base 0, and preferring a same-base place
        // would evict a copy a later draw may still hit.
        ClaimResult ClaimEx(uint32_t base, uint64_t stamp, uint32_t count,
                            uint64_t token, uint64_t tick,
                            bool preferSameBase)
        {
            Ensure();
            NoteToken(token);
            const auto staleSameBase = [&] {
                const auto it = newestByBase.find(base);
                if (it == newestByBase.end()) return -1;
                examined++;
                const Entry& entry = entries[it->second];
                return entry.valid && entry.base == base &&
                               entry.pin != token
                           ? it->second
                           : -1;
            };
            const auto invalid = [&] { return freeHead; };
            int place = preferSameBase ? staleSameBase() : invalid();
            if (place < 0) place = preferSameBase ? invalid() : staleSameBase();
            if (place < 0 && pinned < Places)
            {
                // Least recently used first; pinned places are the live
                // submission's and sit at the recent end, so this walk
                // normally stops at the head.
                for (int at = lruHead; at >= 0; at = nextPlace[at])
                {
                    examined++;
                    if (entries[at].pin != token) { place = at; break; }
                }
            }
            if (place < 0) return {};
            ClaimResult result;
            result.place = place;
            result.prevSameBase =
                entries[place].valid && entries[place].base == base;
            if (result.prevSameBase)
            {
                result.prevStamp = entries[place].stamp;
                result.prevCount = entries[place].count;
            }
            if (entries[place].valid)
            {
                Forget(place);
                Unlink(place);
            }
            else
            {
                freeHead = nextPlace[place];
                prevPlace[place] = nextPlace[place] = -1;
            }
            entries[place] = { stamp, base, count, token, tick, true };
            pinned++;
            byKey[Key(base, stamp)].push_back(place);
            newestByBase[base] = place;
            Touch(place);
            return result;
        }

        int Claim(uint32_t base, uint64_t stamp, uint32_t count,
                  uint64_t token, uint64_t tick)
        {
            return ClaimEx(base, stamp, count, token, tick, false).place;
        }
    };

    // The vec4 of a window that have to cross again when the place being
    // copied into already holds an older copy of the same window, as runs
    // of (first vec4, vec4 count) handed to `run`; returns the vec4 the
    // runs cover. A vec4 is unchanged exactly when none of its four
    // dwords was written after the old copy was taken: the stamp counter
    // only grows, so a write after the copy carries a stamp past the
    // copy's own, and one before it does not. Vec4 past the old copy's
    // count were never in the place and always cross. Runs separated by
    // at most `mergeGap` unchanged vec4 are joined -- rewriting those
    // vec4 with the values they already hold is harmless, and the arena
    // is write-combined memory where a run of small stores costs more
    // than the bytes it saves.
    template <typename Run>
    inline uint32_t ChangedRuns(const uint64_t* stamps, uint32_t first,
                                uint32_t count, uint64_t prevStamp,
                                uint32_t prevCount, uint32_t mergeGap,
                                Run&& run)
    {
        uint32_t covered = 0;
        uint32_t at = 0;
        while (at < count)
        {
            const auto changed = [&](uint32_t vec4) {
                if (vec4 >= prevCount) return true;
                const uint64_t* stamp = stamps + first + vec4 * 4;
                return stamp[0] > prevStamp || stamp[1] > prevStamp ||
                       stamp[2] > prevStamp || stamp[3] > prevStamp;
            };
            if (!changed(at)) { at++; continue; }
            const uint32_t begin = at;
            uint32_t end = at + 1;   // one past the last changed vec4
            for (uint32_t gap = 0; end < count; end++)
            {
                if (changed(end)) { gap = 0; continue; }
                if (++gap > mergeGap) break;
            }
            // `end` stopped mergeGap+1 unchanged vec4 past the last
            // changed one, or at the window's end; the run ends at the
            // last changed vec4 either way.
            uint32_t stop = end;
            while (stop > begin && !changed(stop - 1)) stop--;
            run(begin, stop - begin);
            covered += stop - begin;
            at = end;
        }
        return covered;
    }

    // ---- the persistent vertex store -------------------------------------
    //
    // Variable-size blocks in the slot's vertex region, keyed by the
    // caller (physical address and first dword). A block survives across
    // submissions until it is evicted least-recently-used to make room;
    // a block pinned by the current submission is never evicted, and an
    // allocation that cannot be satisfied without one fails so the caller
    // copies transiently. Every overwrite bumps the generation, so a
    // fetch block assembled against the old contents can tell.
    struct BlockStore
    {
        struct Block
        {
            uint32_t offset = 0;     // from the vertex region's start
            uint32_t capacity = 0;   // bytes the block owns
            uint32_t words = 0;      // dwords of guest data it holds
            uint64_t key = 0;
            uint64_t signature = 0;  // of the held words; 0 with a stamp
            uint64_t stamp = 0;      // page-watch stamp, when issued
            uint64_t generation = 0;
            uint64_t pin = 0, lastUse = 0;
            // The draw whose validation last vouched for the held
            // contents, so a fetch-block check and the vertex lookup of
            // the same draw do not both read the range to sign it. A
            // later draw revalidates: the title may have written since.
            uint64_t checkedTick = 0;
            bool used = false;
        };

        std::vector<Block> blocks;   // sorted by offset, tiling the region
        std::unordered_map<uint64_t, uint32_t> byKey;   // key -> offset
        uint32_t regionBytes = 0;
        uint64_t evictions = 0, evictedBytes = 0;

        void Reset(uint32_t bytes)
        {
            blocks.clear();
            byKey.clear();
            regionBytes = bytes;
            evictions = evictedBytes = 0;
            if (bytes) blocks.push_back(Block{0, bytes});
        }

        // By key through the index, then by offset through the sorted
        // list: a store of small ranges holds thousands of blocks and a
        // linear scan a lookup would cost more than the copy it saves.
        // The returned pointer dies at the next Allocate or Release.
        Block* Find(uint64_t key)
        {
            const auto it = byKey.find(key);
            if (it == byKey.end()) return nullptr;
            const auto at = std::lower_bound(
                blocks.begin(), blocks.end(), it->second,
                [](const Block& block, uint32_t offset) {
                    return block.offset < offset;
                });
            return at != blocks.end() && at->offset == it->second && at->used
                       ? &*at
                       : nullptr;
        }
        const Block* Find(uint64_t key) const
        {
            return const_cast<BlockStore*>(this)->Find(key);
        }

        // Still the copy a fetch block was assembled against?
        bool Resident(uint64_t key, uint64_t generation) const
        {
            const Block* block = Find(key);
            return block && block->generation == generation;
        }

        void Pin(uint64_t key, uint64_t token, uint64_t tick)
        {
            if (Block* block = Find(key))
            {
                block->pin = token;
                block->lastUse = tick;
            }
        }

        // Merge free neighbours after a release or an eviction.
        void Coalesce()
        {
            for (size_t i = 0; i + 1 < blocks.size();)
            {
                if (!blocks[i].used && !blocks[i + 1].used)
                {
                    blocks[i].capacity += blocks[i + 1].capacity;
                    blocks.erase(blocks.begin() + i + 1);
                }
                else i++;
            }
        }

        // Drop a copy (its contents are stale and it cannot hold the new
        // range, or the caller is done with it).
        void Release(Block* block)
        {
            if (block->used) byKey.erase(block->key);
            *block = Block{block->offset, block->capacity};
            Coalesce();
        }

        // A block of at least `bytes`, marked used under `key` and pinned
        // to `token`, evicting least-recently-used unpinned copies as
        // needed. Null when the region cannot hold it without evicting a
        // pinned copy. The caller fills words/signature/stamp and copies.
        Block* Allocate(uint64_t key, uint32_t bytes, uint64_t token,
                        uint64_t tick)
        {
            if (!regionBytes || bytes > regionBytes) return nullptr;
            const uint32_t want = AlignUp(std::max(bytes, 256u), 256u);
            for (;;)
            {
                // Best fit among the free blocks.
                Block* best = nullptr;
                for (Block& block : blocks)
                    if (!block.used && block.capacity >= want &&
                        (!best || block.capacity < best->capacity))
                        best = &block;
                if (best)
                {
                    const uint32_t offset = best->offset;
                    const uint32_t capacity = best->capacity;
                    const size_t at = size_t(best - blocks.data());
                    // Split only a remainder worth keeping as its own block.
                    const uint32_t owned =
                        capacity - want >= 512 ? want : capacity;
                    blocks[at] = Block{offset, owned};
                    blocks[at].used = true;
                    blocks[at].key = key;
                    byKey[key] = offset;
                    blocks[at].pin = token;
                    blocks[at].lastUse = tick;
                    if (owned < capacity)
                        blocks.insert(blocks.begin() + at + 1,
                                      Block{offset + owned, capacity - owned});
                    return &blocks[at];
                }
                // Evict the least recently used copy this submission has
                // not pinned, then look again -- neighbours may merge
                // into a block that fits.
                Block* victim = nullptr;
                for (Block& block : blocks)
                    if (block.used && block.pin != token &&
                        (!victim || block.lastUse < victim->lastUse))
                        victim = &block;
                if (!victim) return nullptr;
                evictions++;
                evictedBytes += victim->words * 4ull;
                Release(victim);
            }
        }

        uint32_t UsedBytes() const
        {
            uint32_t used = 0;
            for (const Block& block : blocks)
                if (block.used) used += block.capacity;
            return used;
        }
    };
}
