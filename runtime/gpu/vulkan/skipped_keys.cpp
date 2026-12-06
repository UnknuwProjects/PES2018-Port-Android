// The list of pipelines a run skipped for want of, and its file
// (skipped_keys.h). Nothing here opens a device or knows what Vulkan is: the
// renderer converts its recipes at the call sites, and the host test holds the
// list on its own.
#include "skipped_keys.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace vk::renderer::detail::skipped
{
    bool List::Add(const Record& record)
    {
        // Newest first: the key a frame skips again is the one added last, so
        // the common repeat costs one comparison rather than a walk of the cap.
        for (auto it = records.rbegin(); it != records.rend(); ++it)
            if (*it == record) return false;
        if (records.size() >= kMaxRecords) records.erase(records.begin());
        records.push_back(record);
        return true;
    }

    bool List::Remove(const Record& record)
    {
        for (auto it = records.begin(); it != records.end(); ++it)
            if (*it == record)
            {
                records.erase(it);
                return true;
            }
        return false;
    }

    LoadResult Load(const char* path, List& out)
    {
        out.records.clear();
        if (!path) return LoadResult::Missing;
        std::FILE* file = std::fopen(path, "rb");
        if (!file) return LoadResult::Missing;

        uint32_t header[3]{};
        if (std::fread(header, sizeof header, 1, file) != 1 || header[0] != kFileMagic ||
            header[1] != kFileVersion || header[2] > kMaxRecords)
        {
            std::fclose(file);
            return LoadResult::Invalid;
        }

        std::vector<Record> records(header[2]);
        const bool whole = header[2] == 0 ||
            std::fread(records.data(), sizeof(Record), records.size(), file) == records.size();
        std::fclose(file);
        if (!whole) return LoadResult::Invalid;
        out.records = std::move(records);
        return LoadResult::Ok;
    }

    bool Save(const char* path, const List& list)
    {
        if (!path) return false;
        const std::string part = std::string(path) + ".part";
        std::FILE* file = std::fopen(part.c_str(), "wb");
        if (!file) return false;

        const uint32_t header[3] = { kFileMagic, kFileVersion, uint32_t(list.records.size()) };
        bool ok = std::fwrite(header, sizeof header, 1, file) == 1;
        if (ok && !list.records.empty())
            ok = std::fwrite(list.records.data(), sizeof(Record), list.records.size(), file) ==
                 list.records.size();
        if (std::fclose(file) != 0) ok = false;
        if (!ok)
        {
            std::remove(part.c_str());
            return false;
        }

        // std::filesystem::rename replaces the target where the platform allows
        // it (and is a rename of the part file on POSIX), so the file is never
        // seen half written: the previous one stays until this one is whole.
        std::error_code error;
        std::filesystem::rename(part, path, error);
        if (error)
        {
            std::error_code ignored;
            std::filesystem::remove(part, ignored);
            return false;
        }
        return true;
    }
}
