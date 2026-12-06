#include "disc_table.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace fs = std::filesystem;

namespace
{
    // Paths as UTF-8, which the log takes, whatever the system's code page.
    // launcher/disc.h has the same two lines for its side of the tree.
    std::string Utf8(const fs::path& path)
    {
        const auto text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    constexpr uint64_t kSector = 2048;
    constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";

    uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
    uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

    bool SameName(const std::string& a, std::string_view b)
    {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char x, char y)
                          { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); });
    }
}

bool kernel::DiscTable::Open(const fs::path& path, std::string& error)
{
    entries_.clear();
    source_.clear();
    image_ = false;

    std::error_code ec;
    if (fs::is_directory(path, ec))
    {
        // A disc already extracted: the files at the top of the folder.
        for (const auto& entry : fs::directory_iterator(path, ec))
            if (entry.is_regular_file(ec))
                entries_.push_back({ Utf8(entry.path().filename()), entry.file_size(ec), 0, entry.path() });
        if (ec || entries_.empty()) { error = "cannot read the folder " + Utf8(path); return false; }
        source_ = path;
        return true;
    }
    if (!fs::is_regular_file(path, ec)) { error = Utf8(path) + " is neither a disc image nor a folder"; return false; }

    // XDVDFS. The volume descriptor is in sector 32 of the game partition,
    // which starts at one of a few offsets depending on how the disc was
    // dumped (a full dump carries the video partition first). The stream
    // used here is only for the walk: readers open their own.
    std::ifstream file(path, std::ios::binary);
    if (!file) { error = "cannot open " + Utf8(path); return false; }
    file.seekg(0, std::ios::end);
    const auto endPos = file.tellg();
    if (endPos <= 0) { error = "empty disc image"; return false; }
    const uint64_t imageSize = uint64_t(endPos);
    file.seekg(0, std::ios::beg);

    const auto readAt = [&file, imageSize](uint64_t at, void* out, size_t size) {
        if (at > imageSize || size > imageSize - at) return false;
        file.clear();
        file.seekg(std::streamoff(at));
        file.read(static_cast<char*>(out), std::streamsize(size));
        return size_t(file.gcount()) == size;
    };

    uint64_t base = 0;
    for (uint64_t candidate : { 0x0ull, 0xFD90000ull, 0x2080000ull, 0x18300000ull, 0x18310000ull })
    {
        char magic[20];
        if (readAt(candidate + 32 * kSector, magic, 20) && std::memcmp(magic, kMagic, 20) == 0)
        {
            base = candidate;
            break;
        }
        if (candidate == 0x18310000ull) { error = "not an Xbox 360 disc image"; return false; }
    }

    uint8_t volume[kSector];
    if (!readAt(base + 32 * kSector, volume, kSector)) { error = "the disc image is cut short"; return false; }
    const uint32_t rootSector = Le32(volume + 0x14), rootSize = Le32(volume + 0x18);
    if (rootSize == 0 || rootSize > 32 * 1024 * 1024 ||
        base + uint64_t(rootSector) * kSector > imageSize ||
        rootSize > imageSize - (base + uint64_t(rootSector) * kSector))
    {
        error = "the disc image has invalid root directory metadata";
        return false;
    }

    std::vector<uint8_t> root(rootSize);
    if (!readAt(base + rootSector * kSector, root.data(), root.size()))
    {
        error = "the disc image is cut short";
        return false;
    }

    // A directory is a binary tree of entries at 4-byte offsets:
    // { left u16, right u16, sector u32, size u32, attributes u8, name length u8, name }.
    // Only the root's files are kept: everything the title reads is there.
    std::vector<uint32_t> pending{ 0 }, seen;
    while (!pending.empty())
    {
        const uint32_t at = pending.back() * 4;
        pending.pop_back();
        if (std::find(seen.begin(), seen.end(), at) != seen.end() || at + 14 > root.size()) continue;
        seen.push_back(at);
        const uint8_t* e = root.data() + at;
        const uint16_t left = Le16(e), right = Le16(e + 2);
        if (left == 0xFFFF) continue;
        if (left) pending.push_back(left);
        if (right) pending.push_back(right);
        const uint8_t attributes = e[12], length = e[13];
        if (attributes & 0x10 || at + 14 + length > root.size()) continue;  // a directory

        std::string name(reinterpret_cast<const char*>(e + 14), length);
        if (name.empty() || name == "." || name == ".." ||
            name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
            continue;

        const uint64_t fileOffset = base + uint64_t(Le32(e + 4)) * kSector;
        const uint32_t fileSize = Le32(e + 8);
        if (fileOffset > imageSize || fileSize > imageSize - fileOffset) continue;

        entries_.push_back({ name, fileSize, fileOffset, {} });
    }
    if (entries_.empty()) { error = "the disc image has no files"; return false; }

    source_ = path;
    image_ = true;
    return true;
}

const kernel::DiscEntry* kernel::DiscTable::Find(std::string_view name) const
{
    for (const DiscEntry& entry : entries_)
        if (SameName(entry.name, name)) return &entry;
    return nullptr;
}

std::unique_ptr<kernel::DiscTable::Reader> kernel::DiscTable::OpenReader(const DiscEntry& entry) const
{
    auto reader = std::unique_ptr<Reader>(new Reader(image_ ? source_ : entry.path,
                                                     image_ ? entry.offset : 0, entry.size));
    if (!reader->stream_) return nullptr;
    return reader;
}

bool kernel::DiscTable::Reader::ReadAt(uint64_t offset, void* out, size_t size)
{
    if (offset > size_ || size > size_ - offset) return false;
    if (size == 0) return true;
    stream_.clear();
    stream_.seekg(std::streamoff(base_ + offset));
    stream_.read(static_cast<char*>(out), std::streamsize(size));
    return size_t(stream_.gcount()) == size;
}

size_t kernel::DiscTable::Reader::Read(void* out, size_t size)
{
    if (position_ >= size_) return 0;
    const size_t want = size_t(std::min<uint64_t>(size, size_ - position_));
    if (want == 0) return 0;
    stream_.clear();
    stream_.seekg(std::streamoff(base_ + position_));
    stream_.read(static_cast<char*>(out), std::streamsize(want));
    const size_t got = size_t(stream_.gcount());
    position_ += got;
    return got;
}
