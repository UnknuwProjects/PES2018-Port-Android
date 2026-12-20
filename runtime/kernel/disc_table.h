#pragma once
// The files at the root of the game's disc, as one table, whether they still
// sit in an Xbox 360 disc image (XDVDFS) or in a folder the disc was
// extracted to.
//
// The installer has always read the disc through launcher/disc.cpp's
// install::Source, whose image reader shares one stream between every read
// -- fine for copying one file at a time, no use to a runtime that reads
// several files at once. So the walk lives here, and both sides build on it:
// the table is the same root-only table the installer has always produced,
// and a Reader gives each open file a stream of its own.
//
// The disc's namespace is flat: the title reads only root files and keeps
// everything else inside the CPKs, so a table of the root is the whole
// story. Entries keep the disc's own spelling of each name; lookups fold
// case, as the folder resolution they stand in for does.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace kernel
{
    // One file at the root of the disc.
    struct DiscEntry
    {
        std::string name;            // as the disc spells it
        uint64_t size = 0;
        uint64_t offset = 0;         // an image: where the file starts in it; a folder: unused
        std::filesystem::path path;  // a folder: the file itself; an image: empty
    };

    class DiscTable
    {
    public:
        class Reader;

        // Opens a disc image or an extracted folder. False with `error` set
        // when the path is neither, or the image is not an Xbox 360 disc.
        bool Open(const std::filesystem::path& path, std::string& error);

        bool IsImage() const { return image_; }
        // The image file, or the folder, the table was built from.
        const std::filesystem::path& Source() const { return source_; }
        const std::vector<DiscEntry>& Entries() const { return entries_; }
        // The entry for `name`, in whatever case the caller spells it; null
        // when the disc has no such file. A name with a directory part in it
        // never matches: the root is all there is.
        const DiscEntry* Find(std::string_view name) const;

        // A reader of its own for `entry`, which must come from this table.
        // Null when the underlying file cannot be opened.
        std::unique_ptr<Reader> OpenReader(const DiscEntry& entry) const;

    private:
        std::filesystem::path source_;
        bool image_ = false;
        std::vector<DiscEntry> entries_;
    };

    // One open file from a DiscTable, reading through a stream of its own, so
    // readers never move each other's place in the file.
    class DiscTable::Reader
    {
    public:
        uint64_t Size() const { return size_; }
        uint64_t Position() const { return position_; }

        // Reads `size` bytes at `offset`; false when the range would leave
        // the file or the read comes up short. Does not move the position.
        bool ReadAt(uint64_t offset, void* out, size_t size);
        // Reads up to `size` bytes at the position and moves past them.
        // Returns how many were read: less than asked only at the end of
        // the file, and 0 when the stream fails.
        size_t Read(void* out, size_t size);
        void Seek(uint64_t offset) { position_ = offset; }

    private:
        friend class DiscTable;
        Reader(const std::filesystem::path& file, uint64_t base, uint64_t size)
            : stream_(file, std::ios::binary), base_(base), size_(size) {}

        std::ifstream stream_;
        uint64_t base_ = 0;  // an image: the entry's offset in it; a folder: 0
        uint64_t size_ = 0;
        uint64_t position_ = 0;
    };
}
