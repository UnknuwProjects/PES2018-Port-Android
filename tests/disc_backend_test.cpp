// What the guest's file layer does with a disc image, run on the host: the
// path arithmetic and the table answers files.cpp is built on
// (runtime/kernel/disc_paths.h over runtime/kernel/disc_table.cpp), driven
// the way NtCreateFile drives them -- a guest path split into its device
// and name, the name resolved in the disc's table, the file read through a
// reader of its own, the root listed for a directory query.
//
//   * Guest paths in both spellings ("game:\..." and "\Device\Cdrom0\...")
//     resolve in whatever case the caller spells them.
//   * Reads come back byte for byte: the executable's header, a range in
//     the middle of a CPK, checked against the image read plainly.
//   * Two readers on one file keep their own places.
//   * A name with a directory part in it, and a name the disc does not
//     have, resolve to nothing -- the namespace is flat.
//   * A listing is the table's entries, sorted, patterns folded.
//
// With no arguments it builds a small XDVDFS image of its own, so the
// checks run anywhere. With a real image's path it runs them against that
// disc instead, and, given a folder holding the disc's extracted
// default.xex as a second argument, checks the executable against it.
//
//   disc-backend-test [image.iso [folder-with-default.xex]]
#include "kernel/disc_table.h"
#include "kernel/disc_paths.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    int g_failures = 0;
    int g_checks = 0;

    void Check(bool ok, const std::string& what)
    {
        g_checks++;
        if (ok) return;
        g_failures++;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }

    // The resolution NtCreateFile makes for a name on the disc: split the
    // guest path, then let the table answer the name under the device.
    const kernel::DiscEntry* ResolveGuest(const kernel::DiscTable& table, const std::string& guestPath,
                                            std::string& device)
    {
        std::string relative;
        kernel::SplitDevice(guestPath, device, relative);
        return kernel::DiscResolve(table, relative);
    }

    bool RawRead(std::ifstream& raw, uint64_t at, void* out, size_t size)
    {
        raw.clear();
        raw.seekg(std::streamoff(at));
        raw.read(static_cast<char*>(out), std::streamsize(size));
        return size_t(raw.gcount()) == size;
    }

    std::vector<uint8_t> Pattern(size_t size, uint8_t seed)
    {
        std::vector<uint8_t> out(size);
        for (size_t i = 0; i < size; i++) out[i] = uint8_t(seed + (i * 31));
        return out;
    }

    bool WriteFile(const fs::path& path, const std::vector<uint8_t>& bytes)
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        return bool(out);
    }

    // ------------------------------------------------------------------
    // A small XDVDFS image of our own (the disc table test's builder, in
    // miniature), and the checks over it.
    // ------------------------------------------------------------------

    struct Spec
    {
        std::string name;
        std::vector<uint8_t> content;
        uint32_t sector = 0;
    };

    fs::path MakeImage(const fs::path& dir, std::vector<Spec>& specs)
    {
        constexpr uint32_t kSector = 2048;
        uint32_t nextSector = 34;  // 32: volume descriptor, 33: the root directory
        for (Spec& spec : specs)
        {
            spec.sector = nextSector;
            nextSector += uint32_t((spec.content.size() + kSector - 1) / kSector);
        }

        std::vector<uint8_t> root(kSector, 0);
        const auto put16 = [&root](size_t at, uint16_t v) { root[at] = uint8_t(v); root[at + 1] = uint8_t(v >> 8); };
        const auto put32 = [&root](size_t at, uint32_t v) {
            root[at] = uint8_t(v); root[at + 1] = uint8_t(v >> 8); root[at + 2] = uint8_t(v >> 16); root[at + 3] = uint8_t(v >> 24);
        };
        uint32_t at = 0;
        for (size_t i = 0; i < specs.size(); i++)
        {
            const Spec& spec = specs[i];
            const uint32_t record = uint32_t(14 + spec.name.size() + 3) & ~3u;
            put16(at + 0, 0);  // no left child
            put16(at + 2, i + 1 < specs.size() ? uint16_t((at + record) / 4) : 0);
            put32(at + 4, spec.sector);
            put32(at + 8, uint32_t(spec.content.size()));
            root[at + 12] = 0x20;
            root[at + 13] = uint8_t(spec.name.size());
            std::memcpy(root.data() + at + 14, spec.name.data(), spec.name.size());
            at += record;
        }

        std::vector<uint8_t> volume(kSector, 0);
        std::memcpy(volume.data(), "MICROSOFT*XBOX*MEDIA", 20);
        const auto vput32 = [&volume](size_t at, uint32_t v) {
            volume[at] = uint8_t(v); volume[at + 1] = uint8_t(v >> 8); volume[at + 2] = uint8_t(v >> 16); volume[at + 3] = uint8_t(v >> 24);
        };
        vput32(0x14, 33);
        vput32(0x18, kSector);

        const fs::path image = dir / "disc.iso";
        std::ofstream out(image, std::ios::binary);
        const std::vector<uint8_t> zeros(kSector, 0);
        for (uint32_t sector = 0; sector < 32; sector++) out.write(reinterpret_cast<const char*>(zeros.data()), kSector);
        out.write(reinterpret_cast<const char*>(volume.data()), kSector);
        out.write(reinterpret_cast<const char*>(root.data()), kSector);
        for (const Spec& spec : specs)
        {
            out.seekp(spec.sector * kSector);
            out.write(reinterpret_cast<const char*>(spec.content.data()), std::streamsize(spec.content.size()));
        }
        out.seekp(std::streamoff(nextSector) * kSector - 1);
        out.put(0);
        Check(bool(out), "write the synthetic image");
        return image;
    }

    int RunSynthetic()
    {
        const fs::path dir = fs::temp_directory_path() / "pes17-disc-backend-test";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        Check(!ec, "make the test folder");

        std::vector<Spec> specs = {
            { "default.xex", Pattern(5000, 3) },
            { "dt00_x36.cpk", Pattern(12345, 7) },
            { "DT99_X36.CPK", Pattern(777, 11) },
        };
        const fs::path image = MakeImage(dir, specs);

        std::string error;
        kernel::DiscTable table;
        Check(table.Open(image, error) && table.IsImage(), "open the image: " + error);
        if (g_failures) return 1;

        // Guest paths, both spellings, in whatever case.
        std::string device;
        const kernel::DiscEntry* xex = ResolveGuest(table, "game:\\default.xex", device);
        Check(device == "game" && xex && xex->name == "default.xex", "game:\\default.xex resolves");
        const kernel::DiscEntry* cpk = ResolveGuest(table, "\\Device\\Cdrom0\\DT00_X36.CPK", device);
        Check(device == "cdrom0" && cpk && cpk->name == "dt00_x36.cpk", "the Cdrom0 spelling resolves, case folded");
        Check(ResolveGuest(table, "game:dt99_x36.cpk", device) == table.Find("DT99_X36.CPK"),
              "a name with no separator resolves");

        // What does not resolve: a directory part, an absent name, the root.
        Check(ResolveGuest(table, "game:\\zone\\common.ff", device) == nullptr, "a path below the root misses");
        Check(ResolveGuest(table, "game:\\nosuch.cpk", device) == nullptr, "an absent name misses");
        Check(ResolveGuest(table, "game:\\", device) == nullptr, "the root itself is no entry");

        // Reads through the resolved entry: the header, then in order.
        if (xex)
        {
            auto reader = table.OpenReader(*xex);
            Check(bool(reader), "open a reader for default.xex");
            std::vector<uint8_t> head(24);
            Check(reader && reader->ReadAt(0, head.data(), head.size()) &&
                      std::memcmp(head.data(), specs[0].content.data(), head.size()) == 0,
                  "the executable's first bytes");
            std::vector<uint8_t> whole;
            std::vector<uint8_t> chunk(999);
            size_t got;
            reader->Seek(0);
            while (reader && (got = reader->Read(chunk.data(), chunk.size())) > 0)
                whole.insert(whole.end(), chunk.begin(), chunk.begin() + got);
            Check(whole == specs[0].content, "default.xex read in order");
        }

        // Two readers on the CPK keep their own places.
        if (cpk)
        {
            auto first = table.OpenReader(*cpk), second = table.OpenReader(*cpk);
            std::vector<uint8_t> a(512), b(512);
            first->Seek(1000);
            second->Seek(8000);
            Check(first->Read(a.data(), a.size()) == 512 && second->Read(b.data(), b.size()) == 512,
                  "both readers read");
            Check(std::memcmp(a.data(), specs[1].content.data() + 1000, 512) == 0, "the first reader kept its place");
            Check(std::memcmp(b.data(), specs[1].content.data() + 8000, 512) == 0, "the second reader kept its place");
            Check(first->Position() == 1512 && second->Position() == 8512, "positions are the readers' own");
        }

        // The root's listing: everything, sorted; then by pattern.
        const auto all = kernel::DiscListing(table, "*");
        Check(all.size() == 3, "the listing holds every file");
        Check(all.size() == 3 && all[0].first == "DT99_X36.CPK" && all[1].first == "default.xex" &&
                  all[2].first == "dt00_x36.cpk",
              "the listing is sorted by name");
        Check(all.size() == 3 && all[2].second == specs[1].content.size(), "the listing carries sizes");
        const auto cpks = kernel::DiscListing(table, "*.cpk");
        Check(cpks.size() == 2, "the pattern keeps only the CPKs");
        Check(kernel::DiscListing(table, "dt*").size() == 2, "the pattern folds case");
        Check(kernel::DiscListing(table, "*.xex").size() == 1, "the pattern picks the executable");

        fs::remove_all(dir, ec);
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }

    // ------------------------------------------------------------------
    // A real disc: the same drive over Connor's image.
    // ------------------------------------------------------------------

    int RunReal(const fs::path& imagePath, const fs::path& xexFolder)
    {
        std::string error;
        kernel::DiscTable table;
        Check(table.Open(imagePath, error) && table.IsImage(), "open the image: " + error);
        if (g_failures) return 1;
        std::ifstream raw(imagePath, std::ios::binary);
        Check(bool(raw), "open the image plainly");
        std::printf("image: %zu entries\n", table.Entries().size());

        // The executable, by its guest path: the header the title's own
        // header copy reads, checked byte for byte against the image.
        std::string device;
        const kernel::DiscEntry* xex = ResolveGuest(table, "game:\\default.xex", device);
        Check(xex != nullptr, "game:\\default.xex resolves");
        if (xex)
        {
            auto reader = table.OpenReader(*xex);
            Check(bool(reader), "open a reader for default.xex");
            std::vector<uint8_t> head(24), plain(24);
            Check(reader && reader->ReadAt(0, head.data(), head.size()) &&
                      RawRead(raw, xex->offset, plain.data(), plain.size()) && head == plain,
                  "the executable's header matches the image");
            Check(head.size() == 24 && std::memcmp(head.data(), "XEX2", 4) == 0, "the header is an XEX2 header");
            const uint32_t headerSize = uint32_t(head[8]) << 24 | head[9] << 16 | head[10] << 8 | head[11];
            Check(headerSize >= 24 && headerSize <= (1u << 20), "the header size is sane");
            std::vector<uint8_t> tail(64), tailPlain(64);
            Check(reader && headerSize >= 64 &&
                      reader->ReadAt(headerSize - 64, tail.data(), tail.size()) &&
                      RawRead(raw, xex->offset + headerSize - 64, tailPlain.data(), tailPlain.size()) &&
                      tail == tailPlain,
                  "the header's tail matches the image");
        }

        // The biggest CPK: two handles open at once, interleaved reads in
        // the middle of the file, each checked against the image read
        // plainly, neither moving the other.
        const kernel::DiscEntry* biggest = nullptr;
        for (const kernel::DiscEntry& entry : table.Entries())
            if (!biggest || entry.size > biggest->size) biggest = &entry;
        Check(biggest != nullptr, "the disc has a biggest file");
        if (biggest)
        {
            std::string name = biggest->name;
            for (char& c : name) c = char(std::tolower(uint8_t(c)));
            const kernel::DiscEntry* viaGuest = ResolveGuest(table, "\\Device\\Cdrom0\\" + name, device);
            Check(device == "cdrom0" && viaGuest == biggest, "the biggest file resolves by its guest path");
            auto first = table.OpenReader(*biggest), second = table.OpenReader(*biggest);
            Check(bool(first) && bool(second), "open two readers on the biggest file");
            if (first && second)
            {
                const uint64_t atA = biggest->size / 3, atB = biggest->size / 2;
                constexpr size_t kChunk = 65536;
                std::vector<uint8_t> a(kChunk), b(kChunk), plain(kChunk);
                first->Seek(atA);
                second->Seek(atB);
                Check(first->Read(a.data(), kChunk) == kChunk &&
                          RawRead(raw, biggest->offset + atA, plain.data(), kChunk) && a == plain,
                      "the first handle reads its range");
                Check(second->Read(b.data(), kChunk) == kChunk &&
                          RawRead(raw, biggest->offset + atB, plain.data(), kChunk) && b == plain,
                      "the second handle reads its range");
                Check(first->Position() == atA + kChunk && second->Position() == atB + kChunk,
                      "neither handle moved the other");
                // And on, from where each stands.
                Check(first->Read(a.data(), kChunk) == kChunk &&
                          RawRead(raw, biggest->offset + atA + kChunk, plain.data(), kChunk) && a == plain,
                      "the first handle reads on");
            }
            // A case variant of the same name resolves to the same entry.
            std::string upper = biggest->name;
            for (char& c : upper) c = char(std::toupper(uint8_t(c)));
            Check(ResolveGuest(table, "game:\\" + upper, device) == biggest, "an upper-case spelling resolves");
        }

        // Misses, as the title would meet them.
        Check(ResolveGuest(table, "game:\\zone\\common.ff", device) == nullptr, "a path below the root misses");
        Check(ResolveGuest(table, "game:\\nosuch.cpk", device) == nullptr, "an absent name misses");

        // The listing: the whole root, sorted, and the CPKs by pattern.
        const auto all = kernel::DiscListing(table, "*");
        Check(all.size() == table.Entries().size(), "the listing holds the whole root");
        bool sorted = true;
        for (size_t i = 1; i < all.size(); i++)
            if (all[i - 1].first >= all[i].first) sorted = false;
        Check(sorted, "the listing is sorted");
        size_t cpkCount = 0;
        for (const kernel::DiscEntry& entry : table.Entries())
        {
            std::string lower = entry.name;
            for (char& c : lower) c = char(std::tolower(uint8_t(c)));
            if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".cpk") == 0) cpkCount++;
        }
        Check(kernel::DiscListing(table, "*.cpk").size() == cpkCount, "the pattern lists the CPKs");
        bool sizes = true;
        for (const auto& [listedName, listedSize] : all)
        {
            const kernel::DiscEntry* entry = table.Find(listedName);
            if (!entry || entry->size != listedSize) sizes = false;
        }
        Check(sizes, "the listing's sizes are the table's");

        // The executable against its extracted file, when one is given.
        if (xex && !xexFolder.empty())
        {
            std::ifstream real(xexFolder / "default.xex", std::ios::binary);
            Check(bool(real), "open the extracted default.xex");
            auto reader = table.OpenReader(*xex);
            std::vector<uint8_t> a(1 << 20), b(1 << 20);
            uint64_t done = 0;
            bool same = bool(real) && bool(reader);
            while (same && done < xex->size)
            {
                const size_t want = size_t(std::min<uint64_t>(a.size(), xex->size - done));
                if (!reader->ReadAt(done, a.data(), want) || !RawRead(real, done, b.data(), want) ||
                    std::memcmp(a.data(), b.data(), want) != 0)
                    same = false;
                done += want;
            }
            Check(same && done == xex->size, "default.xex matches the extracted file byte for byte");
        }

        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }
}

int main(int argc, char** argv)
{
    if (argc >= 2)
        return RunReal(argv[1], argc >= 3 ? argv[2] : "");
    return RunSynthetic();
}
