#include "disc.h"

#include "../runtime/kernel/disc_table.h"

#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;

namespace
{
    // install::Source over kernel::DiscTable, which holds the one XDVDFS
    // walk both the installer and the runtime read the disc through. The
    // installer copies one file at a time, so one reader, remade when the
    // file changes, serves it; the runtime opens readers of its own through
    // the same table.
    class TableSource final : public install::Source
    {
    public:
        bool Open(const fs::path& path, std::string& error)
        {
            if (!table_.Open(path, error)) return false;
            for (const kernel::DiscEntry& entry : table_.Entries())
                files_.push_back({ entry.name, entry.size, entry.offset });
            return true;
        }

        const std::vector<File>& Files() const override { return files_; }

        bool Read(const File& file, uint64_t offset, void* out, size_t size) override
        {
            const kernel::DiscEntry* entry = table_.Find(file.name);
            if (!entry || entry->size != file.size || entry->offset != file.offset) return false;
            if (readerFor_ != entry)
            {
                reader_ = table_.OpenReader(*entry);
                readerFor_ = entry;
            }
            return reader_ && reader_->ReadAt(offset, out, size);
        }

    private:
        kernel::DiscTable table_;
        std::vector<File> files_;
        std::unique_ptr<kernel::DiscTable::Reader> reader_;
        const kernel::DiscEntry* readerFor_ = nullptr;
    };

    bool SameName(const std::string& a, const std::string& b)
    {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(x) == std::tolower(y); });
    }
}

const install::Source::File* install::Source::Find(const std::string& name) const
{
    for (const File& file : Files())
        if (SameName(file.name, name)) return &file;
    return nullptr;
}

bool install::Source::ReadAll(const File& file, std::vector<uint8_t>& out)
{
    out.resize(file.size);
    return Read(file, 0, out.data(), out.size());
}

std::unique_ptr<install::Source> install::Source::Open(const fs::path& path, std::string& error)
{
    auto source = std::make_unique<TableSource>();
    if (!source->Open(path, error)) return nullptr;
    return source;
}
