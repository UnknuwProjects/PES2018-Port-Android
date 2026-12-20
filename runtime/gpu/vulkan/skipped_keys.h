#pragma once
// The pipelines a frame did not draw for want of, kept across runs
// (renderer_draw.cpp's asynchronous skip path, renderer_pipelines.cpp's
// load-time prewarm). The shader cache knows the pipelines a run built; this
// knows the ones it wanted and did not have.
//
// One kind of skip is recorded: a draw lost because its pipeline is compiling
// in the background, on a surface at least 640 wide. A smaller surface is built
// on the frame that needs it, and a refused pipeline is refused the same way
// every session -- recording either would only buy a retry per run.
//
// Vulkan-free and Android-free on purpose: tests/skipped_keys_test.cpp holds it
// on the host, where none of the renderer exists.
#include <compare>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vk::renderer::detail::skipped
{
    // The fields of detail::Recorded, in the same order: a record moves between
    // the two field for field (renderer_state.h).
    struct Record
    {
        uint64_t vertexShader = 0, pixelShader = 0;
        uint32_t colourFormat = 0, depthFormat = 0;
        uint32_t topology = 0, depthControl = 0, blendControl = 0;
        uint32_t colourMask = 0, modeCntl = 0;
        uint32_t samples = 1;
        auto operator<=>(const Record&) const = default;
    };

    // The file layout is fixed: each record is these 48 bytes, read back whole by
    // a later build, so a field added, removed or reordered must be a version
    // bump (kFileVersion), not a quiet rewrite.
    static_assert(sizeof(Record) == 48, "a skipped record is 48 bytes on disk");
    static_assert(offsetof(Record, pixelShader) == 8, "record layout");
    static_assert(offsetof(Record, colourFormat) == 16, "record layout");
    static_assert(offsetof(Record, depthControl) == 28, "record layout");
    static_assert(offsetof(Record, modeCntl) == 40, "record layout");
    static_assert(offsetof(Record, samples) == 44, "record layout");

    // A session skips a few dozen keys, and a key that keeps coming back is one
    // entry either way: the cap only bounds a pathological run, such as a title
    // that asks for a different pipeline every few frames.
    constexpr uint32_t kMaxRecords = 512;

    // Oldest first. A duplicate -- every field equal -- is one key and is not
    // added again, so a draw skipped every frame costs one scan and no growth.
    struct List
    {
        std::vector<Record> records;

        // True when the record was not already in the list. Full, the oldest
        // goes: the newest skip is the one a later run is likeliest to meet.
        bool Add(const Record& record);
        // True when the record was in the list.
        bool Remove(const Record& record);
        // Drops every record `drop` names; returns how many went.
        template <typename Drop>
        size_t Prune(Drop drop)
        {
            const size_t before = records.size();
            std::erase_if(records, [&](const Record& record) { return drop(record); });
            return before - records.size();
        }
    };

    // On disk: magic, version, count, then the records. A file that is not ours,
    // or is cut short by a write that did not finish, is refused whole rather
    // than half read.
    enum class LoadResult { Ok, Missing, Invalid };
    constexpr uint32_t kFileMagic = 0x31504B53;   // 'SKP1'
    constexpr uint32_t kFileVersion = 1;

    LoadResult Load(const char* path, List& out);
    // The whole file or nothing: written to `<path>.part` and renamed over it,
    // so a write that fails leaves the previous file as it was.
    bool Save(const char* path, const List& list);
}
