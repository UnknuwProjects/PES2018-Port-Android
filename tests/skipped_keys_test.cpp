// The list of pipelines a run skipped for want of (runtime/gpu/vulkan/
// skipped_keys.h). It is what makes a persisted skip useful, so what is checked
// is what a later run depends on:
//
//   * a key is one entry however many frames skip it, and every field is part
//     of the key -- two recipes differing in one register bit are two pipelines;
//   * past the cap the oldest goes, and a duplicate at the cap evicts nothing;
//     a file at exactly the cap is still a file this build wrote;
//   * what is written reads back whole, including the empty list;
//   * a file cut short by a write that did not finish -- by a record or by a
//     single byte -- or written by another build, is refused rather than half
//     read, and a failed write leaves the previous file whole and no `.part`
//     behind;
//   * the on-disk record is the fixed 48 bytes the reader assumes.
//
// No GPU, no device, no game files: the module has no Vulkan in it at all.
#include "gpu/vulkan/skipped_keys.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using vk::renderer::detail::skipped::kFileMagic;
using vk::renderer::detail::skipped::kFileVersion;
using vk::renderer::detail::skipped::kMaxRecords;
using vk::renderer::detail::skipped::List;
using vk::renderer::detail::skipped::Load;
using vk::renderer::detail::skipped::LoadResult;
using vk::renderer::detail::skipped::Record;
using vk::renderer::detail::skipped::Save;

namespace
{
    int g_checks = 0;
    int g_failures = 0;

    // The reader walks the file by these offsets and this size: a build that
    // changes the record must change kFileVersion too, and this fails first.
    static_assert(sizeof(Record) == 48, "the on-disk record is 48 bytes");
    static_assert(offsetof(Record, vertexShader) == 0, "on-disk record layout");
    static_assert(offsetof(Record, pixelShader) == 8, "on-disk record layout");
    static_assert(offsetof(Record, colourFormat) == 16, "on-disk record layout");
    static_assert(offsetof(Record, depthControl) == 28, "on-disk record layout");
    static_assert(offsetof(Record, modeCntl) == 40, "on-disk record layout");
    static_assert(offsetof(Record, samples) == 44, "on-disk record layout");

    void Check(bool ok, const std::string& what)
    {
        g_checks++;
        if (ok) return;
        g_failures++;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }

    // A distinct pipeline per index, with every field moving, so a field left
    // out of the comparison or the file shows up.
    Record MakeRecord(uint32_t index)
    {
        Record record;
        record.vertexShader = 0x100000000ull + index;
        record.pixelShader = 0x200000000ull + index;
        record.colourFormat = 10 + index;
        record.depthFormat = 20 + index;
        record.topology = 30 + index;
        record.depthControl = 0x40 + index;
        record.blendControl = 0x50 + index;
        record.colourMask = 0x60 + index;
        record.modeCntl = 0x70 + index;
        record.samples = 1 + (index % 4);
        return record;
    }

    bool Has(const List& list, const Record& record)
    {
        for (const Record& other : list.records)
            if (other == record) return true;
        return false;
    }

    void AddAndDedupe()
    {
        List list;
        Check(list.Add(MakeRecord(1)), "the first record is added");
        Check(list.Add(MakeRecord(2)), "a second, distinct record is added");
        Check(list.records.size() == 2, "both are in the list");

        Check(!list.Add(MakeRecord(1)), "the same key again is not added");
        Check(list.records.size() == 2, "and the list does not grow");

        // One field apart is another pipeline.
        Record almost = MakeRecord(2);
        almost.samples = 4;
        Check(list.Add(almost), "a record differing in samples is another key");
        Check(list.records.size() == 3, "and is kept beside it");
    }

    void CapEvictsOldest()
    {
        List list;
        for (uint32_t i = 0; i < kMaxRecords + 40; i++) Check(list.Add(MakeRecord(i)), "each record is added");
        Check(list.records.size() == kMaxRecords, "the list is capped");
        Check(!Has(list, MakeRecord(0)), "the oldest record was evicted");
        Check(!Has(list, MakeRecord(39)), "the fortieth oldest was too");
        Check(Has(list, MakeRecord(40)), "the first that fits is still there");
        Check(Has(list, MakeRecord(kMaxRecords + 39)), "the newest is there");

        // A duplicate when full is still no change: it must not push a live key
        // out to make room for itself.
        Check(!list.Add(MakeRecord(kMaxRecords + 39)), "a duplicate at the cap is refused");
        Check(list.records.size() == kMaxRecords, "and evicts nothing");
        Check(Has(list, MakeRecord(40)), "the oldest live key survived it");
    }

    void RemoveAndPrune()
    {
        List list;
        list.Add(MakeRecord(1));
        list.Add(MakeRecord(2));
        list.Add(MakeRecord(3));
        Check(list.Remove(MakeRecord(2)), "a record in the list is removed");
        Check(!list.Remove(MakeRecord(2)), "a second removal finds nothing");
        Check(list.records.size() == 2, "the list shrank by one");

        // What the load does with the keys this run already has: drop one, keep
        // the rest.
        const size_t dropped = list.Prune([&](const Record& r) { return r == MakeRecord(3); });
        Check(dropped == 1, "prune reports what it dropped");
        Check(!Has(list, MakeRecord(3)), "and the record is gone");
        Check(Has(list, MakeRecord(1)), "the rest stay");
    }

    void RoundTrip(const fs::path& dir)
    {
        const std::string path = (dir / "skipped.bin").string();
        List list;
        for (uint32_t i = 0; i < 7; i++) list.Add(MakeRecord(i));

        Check(Save(path.c_str(), list), "the list is written");
        Check(!fs::exists(path + ".part"), "a successful write leaves no part file");

        List read;
        Check(Load(path.c_str(), read) == LoadResult::Ok, "the file reads back");
        Check(read.records == list.records, "every field of every record round-trips");

        // An empty list is a real state: the run paid off every skip.
        List empty;
        Check(Save(path.c_str(), empty), "an empty list is written");
        List readEmpty;
        Check(Load(path.c_str(), readEmpty) == LoadResult::Ok, "and reads back");
        Check(readEmpty.records.empty(), "as empty");

        // Missing is the first run, not an error.
        List readMissing;
        Check(Load((dir / "not-there.bin").string().c_str(), readMissing) == LoadResult::Missing,
              "a file that does not exist is Missing");
        Check(readMissing.records.empty(), "and leaves the list empty");

        // A run with nowhere to persist (no shader cache named) writes nothing
        // and reads as a first run, rather than naming a path of its own.
        Check(!Save(nullptr, list), "no path means no write");
        List readNull;
        Check(Load(nullptr, readNull) == LoadResult::Missing, "and no path reads as Missing");
        Check(readNull.records.empty(), "with nothing in it");
    }

    // The cap is a bound on a pathological run, not a corrupt file's count: a
    // list of exactly kMaxRecords is one this build wrote and must load whole.
    void CountAtTheCapLoads(const fs::path& dir)
    {
        std::vector<Record> records;
        records.reserve(kMaxRecords);
        for (uint32_t i = 0; i < kMaxRecords; i++) records.push_back(MakeRecord(i));

        const uint32_t header[3] = { kFileMagic, kFileVersion, kMaxRecords };
        const fs::path path = dir / "at-cap.bin";
        std::FILE* file = std::fopen(path.string().c_str(), "wb");
        bool wrote = file != nullptr;
        if (file)
        {
            wrote = std::fwrite(header, sizeof header, 1, file) == 1 &&
                    std::fwrite(records.data(), sizeof(Record), records.size(), file) ==
                        records.size();
            if (std::fclose(file) != 0) wrote = false;
        }
        Check(wrote, "a file of exactly the cap is written");

        List read;
        Check(Load(path.string().c_str(), read) == LoadResult::Ok,
              "a count of exactly the cap is accepted");
        Check(read.records.size() == kMaxRecords, "and every record is read");
        Check(read.records == records, "and each one round-trips");
    }

    void WriteBytes(const fs::path& path, const void* bytes, size_t size)
    {
        std::FILE* file = std::fopen(path.string().c_str(), "wb");
        if (!file) return;
        std::fwrite(bytes, 1, size, file);
        std::fclose(file);
    }

    void RefusesCorrupt(const fs::path& dir)
    {
        const std::string path = (dir / "corrupt.bin").string();
        List list;
        list.Add(MakeRecord(1));
        Check(Save(path.c_str(), list), "a good file to corrupt");

        std::vector<uint8_t> good;
        {
            std::FILE* file = std::fopen(path.c_str(), "rb");
            if (file)
            {
                uint8_t block[256];
                size_t got;
                while ((got = std::fread(block, 1, sizeof block, file)) > 0)
                    good.insert(good.end(), block, block + got);
                std::fclose(file);
            }
        }
        Check(good.size() > 16, "the good file has a header and a record");

        const auto refused = [&](const std::vector<uint8_t>& bytes, const char* what) {
            const fs::path bad = dir / "bad.bin";
            WriteBytes(bad, bytes.data(), bytes.size());
            List read;
            const bool invalid = Load(bad.string().c_str(), read) == LoadResult::Invalid;
            Check(invalid, what);
            Check(read.records.empty(), "a refused file contributes nothing");
        };

        // Offsets into the header, little-endian as both targets are: magic at
        // 0, version at 4, count at 8.
        {
            auto bytes = good;
            bytes[0] ^= 0xFF;   // not 'SKP1'
            refused(bytes, "another build's magic is refused");
        }
        {
            auto bytes = good;
            bytes[4] = uint8_t(kFileVersion + 1);   // another version
            refused(bytes, "another version is refused");
        }
        {
            auto bytes = good;
            // count far past the cap: a file this build could not have written
            bytes[8] = 0xFF;
            bytes[9] = 0xFF;
            bytes[10] = 0xFF;
            bytes[11] = 0x7F;
            refused(bytes, "a count past the cap is refused");
        }
        {
            auto bytes = good;
            bytes.resize(bytes.size() - 8);   // a write that stopped mid-record
            refused(bytes, "a record cut short is refused");
        }
        {
            auto bytes = good;
            bytes.resize(bytes.size() - 1);   // one byte of the last record missing
            refused(bytes, "a record one byte short is refused");
        }
        {
            // Header only, count 0: a run that paid every skip off, and not a
            // corrupt file -- there is simply nothing in it.
            const uint32_t header[3] = { kFileMagic, kFileVersion, 0 };
            const fs::path emptyPath = dir / "header-only.bin";
            WriteBytes(emptyPath, header, sizeof header);
            List read;
            Check(Load(emptyPath.string().c_str(), read) == LoadResult::Ok,
                  "a file of nothing but a header reads as an empty list");
            Check(read.records.empty(), "with no records");
        }
    }

    void FailedWriteKeepsTheOldFile(const fs::path& dir)
    {
        const fs::path target = dir / "blocked";
        fs::create_directories(target);   // a directory where the file goes: the rename must fail
        List list;
        list.Add(MakeRecord(1));
        Check(!Save(target.string().c_str(), list), "a write that cannot replace its target reports failure");
        Check(!fs::exists(target.string() + ".part"), "and removes the part file it made");
        Check(fs::is_directory(target), "the target it could not replace is untouched");
    }

    // The part file itself cannot be opened: a directory is in its place. The
    // save must give up before touching the target, which keeps the previous
    // run's list (here: none).
    void PartFileThatCannotOpen(const fs::path& dir)
    {
        const fs::path target = dir / "part-blocked.bin";
        const fs::path part = target.string() + ".part";
        fs::create_directories(part);
        List list;
        list.Add(MakeRecord(1));
        Check(!Save(target.string().c_str(), list),
              "a save whose part file cannot be opened reports failure");
        Check(fs::is_directory(part), "and leaves what stood in its place");
        Check(!fs::exists(target), "and writes no target");
    }
}

int main()
{
    fs::path dir = fs::temp_directory_path() / "pes17_skipped_test";
    std::error_code ignored;
    fs::remove_all(dir, ignored);
    if (!fs::create_directories(dir, ignored))
    {
        std::fprintf(stderr, "cannot make %s\n", dir.string().c_str());
        return 1;
    }

    AddAndDedupe();
    CapEvictsOldest();
    RemoveAndPrune();
    RoundTrip(dir);
    CountAtTheCapLoads(dir);
    RefusesCorrupt(dir);
    FailedWriteKeepsTheOldFile(dir);
    PartFileThatCannotOpen(dir);

    fs::remove_all(dir, ignored);
    if (g_failures)
    {
        std::fprintf(stderr, "%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("%d checks passed\n", g_checks);
    return 0;
}
