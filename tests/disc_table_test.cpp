// What kernel::DiscTable promises, and that the installer's install::Source
// still promises what it did now that it is built on the table.
//
//   * An image and a folder holding the same disc give the same table: the
//     same names in the disc's spelling, the same sizes, a path for every
//     folder entry, an offset for every image entry.
//   * Reads at random offsets come back byte for byte, through the table's
//     readers and through install::Source alike.
//   * A reader of its own per open file: two readers on one file never move
//     each other's place.
//   * Directory entries and anything below the root are not files.
//
// With no arguments it builds a small XDVDFS image of its own, so the checks
// run anywhere. With a real image's path it checks that disc instead: the
// table against a folder the test synthesises from the table itself (sparse
// files of the same sizes, the real default.xex bytes in theirs), reads
// against the image's bytes read plainly, and, given a folder holding the
// disc's real default.xex as a second argument, those bytes against it.
//
//   disc-table-test [image.iso [folder-with-default.xex]]
#include "kernel/disc_table.h"
#include "disc.h"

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

    // `count` reads at offsets from `rng`, each checked against `content`.
    void CheckReads(kernel::DiscTable::Reader& reader, const std::vector<uint8_t>& content,
                    std::mt19937_64& rng, int count, const std::string& what)
    {
        std::vector<uint8_t> got;
        for (int i = 0; i < count && !content.empty(); i++)
        {
            const uint64_t offset = rng() % content.size();
            const size_t size = size_t(1 + rng() % std::min<uint64_t>(4096, content.size() - offset));
            got.assign(size, 0);
            Check(reader.ReadAt(offset, got.data(), size) &&
                      std::memcmp(got.data(), content.data() + offset, size) == 0,
                  what + " read at " + std::to_string(offset));
        }
    }

    // ------------------------------------------------------------------
    // A small XDVDFS image of our own, and a folder holding the same files.
    // ------------------------------------------------------------------

    struct Spec
    {
        std::string name;
        std::vector<uint8_t> content;  // empty for the directory entry
        bool directory = false;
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
            root[at + 12] = spec.directory ? 0x10 : 0x20;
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
        // A real image is full-size: pad to the end of the last sector in
        // play, so even the empty file's extent lies inside it.
        out.seekp(std::streamoff(nextSector) * kSector - 1);
        out.put(0);
        Check(bool(out), "write the synthetic image");
        return image;
    }

    int RunSynthetic()
    {
        const fs::path dir = fs::temp_directory_path() / "pes17-disc-table-test";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir / "folder" / "subdir", ec);
        Check(!ec, "make the test folder");

        std::vector<Spec> specs = {
            { "default.xex", Pattern(5000, 3) },
            { "subdir", {}, true },
            { "dt00_x36.cpk", Pattern(12345, 7) },
            { "DT99_X36.CPK", Pattern(777, 11) },
            { "empty.cpk", {} },
        };
        const fs::path image = MakeImage(dir, specs);
        for (const Spec& spec : specs)
            if (!spec.directory)
                Check(WriteFile(dir / "folder" / spec.name, spec.content), "write folder " + spec.name);
        Check(WriteFile(dir / "folder" / "subdir" / "inner.cpk", Pattern(64, 5)), "write the buried file");

        std::string error;
        kernel::DiscTable fromImage, fromFolder;
        Check(fromImage.Open(image, error) && fromImage.IsImage(), "open the image: " + error);
        Check(fromFolder.Open(dir / "folder", error) && !fromFolder.IsImage(), "open the folder: " + error);
        Check(fromImage.Entries().size() == 4, "the image table holds the four files, not the directory");
        Check(fromFolder.Entries().size() == 4, "the folder table holds the four files, not the buried one");

        std::mt19937_64 rng(20261206);
        for (const Spec& spec : specs)
        {
            if (spec.directory) continue;
            const kernel::DiscEntry* inImage = fromImage.Find(spec.name);
            const kernel::DiscEntry* inFolder = fromFolder.Find(spec.name);
            Check(inImage && inImage->size == spec.content.size(), "image entry for " + spec.name);
            Check(inFolder && inFolder->size == spec.content.size(), "folder entry for " + spec.name);
            if (!inImage || !inFolder) continue;
            Check(inImage->offset == uint64_t(spec.sector) * 2048, "image offset for " + spec.name);
            Check(inFolder->path == dir / "folder" / spec.name, "folder path for " + spec.name);

            auto imageReader = fromImage.OpenReader(*inImage);
            auto folderReader = fromFolder.OpenReader(*inFolder);
            Check(bool(imageReader) && bool(folderReader), "open readers for " + spec.name);
            if (!imageReader || !folderReader) continue;
            CheckReads(*imageReader, spec.content, rng, 24, "image " + spec.name);
            CheckReads(*folderReader, spec.content, rng, 24, "folder " + spec.name);

            // The whole file, in order, in chunks of an awkward size.
            std::vector<uint8_t> whole;
            std::vector<uint8_t> chunk(1000);
            size_t got;
            imageReader->Seek(0);
            while ((got = imageReader->Read(chunk.data(), chunk.size())) > 0)
                whole.insert(whole.end(), chunk.begin(), chunk.begin() + got);
            Check(whole == spec.content, "sequential read of " + spec.name);
        }

        // Lookups fold case, keep the disc's spelling, and never reach below
        // the root.
        const kernel::DiscEntry* folded = fromImage.Find("dt99_x36.cpk");
        Check(folded && folded->name == "DT99_X36.CPK", "a folded lookup keeps the disc's spelling");
        Check(fromImage.Find("DEFAULT.XEX") != nullptr, "an upper-case lookup finds default.xex");
        Check(fromImage.Find("subdir") == nullptr, "a directory is not a file");
        Check(fromImage.Find("dt00_x36.cpk/inner") == nullptr, "a path below the root finds nothing");

        // Two readers on one file keep their own places.
        const kernel::DiscEntry* cpk = fromImage.Find("dt00_x36.cpk");
        auto first = fromImage.OpenReader(*cpk), second = fromImage.OpenReader(*cpk);
        std::vector<uint8_t> a(100), b(100);
        first->Seek(100);
        second->Seek(5000);
        Check(first->Read(a.data(), a.size()) == 100 && second->Read(b.data(), b.size()) == 100, "both readers read");
        Check(std::memcmp(a.data(), specs[2].content.data() + 100, 100) == 0, "the first reader kept its place");
        Check(std::memcmp(b.data(), specs[2].content.data() + 5000, 100) == 0, "the second reader kept its place");
        Check(first->Position() == 200 && second->Position() == 5100, "positions are the readers' own");

        // The installer's source over the same table, unchanged.
        auto sourceImage = install::Source::Open(image, error);
        auto sourceFolder = install::Source::Open(dir / "folder", error);
        Check(bool(sourceImage) && bool(sourceFolder), "install::Source opens both");
        if (sourceImage && sourceFolder)
        {
            Check(sourceImage->Files().size() == 4 && sourceFolder->Files().size() == 4, "install::Source lists four files");
            const install::Source::File* file = sourceImage->Find("dt00_x36.cpk");
            Check(file && file->size == specs[2].content.size() && file->offset == uint64_t(specs[2].sector) * 2048,
                  "install::Source finds dt00_x36.cpk as the table does");
            std::vector<uint8_t> bytes;
            Check(sourceImage->ReadAll(*file, bytes) && bytes == specs[2].content, "install::Source reads the file whole");
            const install::Source::File* xex = sourceFolder->Find("default.xex");
            std::vector<uint8_t> some(64);
            Check(sourceFolder->Read(*xex, 100, some.data(), some.size()) &&
                      std::memcmp(some.data(), specs[0].content.data() + 100, 64) == 0,
                  "install::Source reads the folder at an offset");
        }

        // Refusals keep their wording.
        kernel::DiscTable refused;
        Check(!refused.Open(dir / "missing", error) && error.find("neither") != std::string::npos,
              "a missing path is refused: " + error);
        Check(WriteFile(dir / "notes.txt", Pattern(128, 9)), "write a text file");
        Check(!refused.Open(dir / "notes.txt", error) && error == "not an Xbox 360 disc image",
              "a text file is refused: " + error);
        fs::create_directories(dir / "empty", ec);
        Check(!refused.Open(dir / "empty", error) && error.find("cannot read the folder") == 0,
              "an empty folder is refused: " + error);

        fs::remove_all(dir, ec);
        return g_failures ? 1 : 0;
    }

    // ------------------------------------------------------------------
    // A real disc: its table against a folder synthesised from the table.
    // ------------------------------------------------------------------

    bool RawRead(std::ifstream& raw, uint64_t at, void* out, size_t size)
    {
        raw.clear();
        raw.seekg(std::streamoff(at));
        raw.read(static_cast<char*>(out), std::streamsize(size));
        return size_t(raw.gcount()) == size;
    }

    int RunReal(const fs::path& imagePath, const fs::path& xexFolder)
    {
        std::string error;
        kernel::DiscTable table;
        Check(table.Open(imagePath, error) && table.IsImage(), "open the image: " + error);
        if (g_failures) return 1;
        const uint64_t imageSize = fs::file_size(imagePath);
        std::printf("image: %zu entries, %llu bytes\n", table.Entries().size(),
                    (unsigned long long)imageSize);
        for (const kernel::DiscEntry& entry : table.Entries())
        {
            std::printf("  %-24s %12llu bytes at %12llu (0x%llx)\n", entry.name.c_str(),
                        (unsigned long long)entry.size, (unsigned long long)entry.offset,
                        (unsigned long long)entry.offset);
            Check(entry.offset + entry.size <= imageSize, "extent of " + entry.name + " lies in the image");
        }

        // The installer's source over the real disc, unchanged by the move.
        auto source = install::Source::Open(imagePath, error);
        Check(bool(source), "install::Source opens the image: " + error);
        if (source)
        {
            Check(source->Files().size() == table.Entries().size(), "install::Source lists the same count");
            for (const install::Source::File& file : source->Files())
            {
                const kernel::DiscEntry* entry = table.Find(file.name);
                Check(entry && entry->size == file.size && entry->offset == file.offset,
                      "install::Source and the table agree on " + file.name);
            }
        }

        // Reads at random offsets, checked against the image's bytes read
        // plainly, with no table in between.
        std::ifstream raw(imagePath, std::ios::binary);
        Check(bool(raw), "open the image plainly");
        std::mt19937_64 rng(20261206);
        std::vector<uint8_t> viaTable, viaRaw;
        for (const kernel::DiscEntry& entry : table.Entries())
        {
            if (entry.size == 0) continue;
            auto reader = table.OpenReader(entry);
            Check(bool(reader), "open a reader for " + entry.name);
            if (!reader) continue;
            for (int i = 0; i < 24; i++)
            {
                const uint64_t offset = rng() % entry.size;
                const size_t size = size_t(1 + rng() % std::min<uint64_t>(8192, entry.size - offset));
                viaTable.assign(size, 0);
                viaRaw.assign(size, 0);
                Check(reader->ReadAt(offset, viaTable.data(), size) &&
                          RawRead(raw, entry.offset + offset, viaRaw.data(), size) &&
                          viaTable == viaRaw,
                      entry.name + " read at " + std::to_string(offset));
            }
        }

        // A folder synthesised from the table: sparse files of the same
        // sizes, and the real default.xex bytes in theirs (read through the
        // image's table), so the two tables and a whole file can be compared.
        const fs::path dir = fs::temp_directory_path() / "pes17-disc-table-real";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const kernel::DiscEntry* xex = table.Find("default.xex");
        Check(xex != nullptr, "the disc has a default.xex");
        for (const kernel::DiscEntry& entry : table.Entries())
        {
            const fs::path file = dir / entry.name;
            if (xex && entry.name == xex->name)
            {
                auto reader = table.OpenReader(entry);
                Check(bool(reader), "open a reader to copy default.xex");
                if (!reader) continue;
                std::ofstream out(file, std::ios::binary);
                std::vector<uint8_t> chunk(1 << 20);
                uint64_t done = 0;
                while (done < entry.size)
                {
                    const size_t want = size_t(std::min<uint64_t>(chunk.size(), entry.size - done));
                    if (!reader->ReadAt(done, chunk.data(), want)) break;
                    out.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(want));
                    done += want;
                }
                Check(done == entry.size && bool(out), "write the folder's default.xex");
            }
            else
            {
                std::ofstream out(file, std::ios::binary);
                if (entry.size > 0)
                {
                    out.seekp(std::streamoff(entry.size - 1));
                    out.put(0);
                }
                Check(bool(out), "write the sparse " + entry.name);
            }
        }

        kernel::DiscTable folderTable;
        Check(folderTable.Open(dir, error) && !folderTable.IsImage(), "open the synthesised folder: " + error);
        Check(folderTable.Entries().size() == table.Entries().size(), "the folder table has the same count");
        for (const kernel::DiscEntry& entry : table.Entries())
        {
            const kernel::DiscEntry* inFolder = folderTable.Find(entry.name);
            Check(inFolder && inFolder->size == entry.size, "the folder table agrees on " + entry.name);
            if (inFolder)
                Check(inFolder->path == dir / entry.name && fs::file_size(inFolder->path) == entry.size,
                      "the folder entry for " + entry.name + " is the file of that size");
        }

        // The whole of default.xex, through both backends.
        const kernel::DiscEntry* folderXex = folderTable.Find("default.xex");
        Check(folderXex != nullptr, "the folder table has a default.xex");
        if (xex && folderXex)
        {
            auto fromDisc = table.OpenReader(*xex);
            auto fromFolder = folderTable.OpenReader(*folderXex);
            Check(bool(fromDisc) && bool(fromFolder), "open default.xex through both backends");
            if (!fromDisc || !fromFolder) { fs::remove_all(dir, ec); return 1; }
            std::vector<uint8_t> a(1 << 20), b(1 << 20);
            uint64_t done = 0;
            bool same = true;
            while (done < xex->size)
            {
                const size_t want = size_t(std::min<uint64_t>(a.size(), xex->size - done));
                if (!fromDisc->ReadAt(done, a.data(), want) || !fromFolder->ReadAt(done, b.data(), want) ||
                    std::memcmp(a.data(), b.data(), want) != 0)
                {
                    same = false;
                    break;
                }
                done += want;
            }
            Check(same && done == xex->size, "default.xex reads the same from the image and the folder");

            // And against the extracted file on disk, when one is given.
            if (!xexFolder.empty())
            {
                std::ifstream real(xexFolder / "default.xex", std::ios::binary);
                Check(bool(real), "open the extracted default.xex");
                std::vector<uint8_t> c(1 << 20);
                done = 0;
                same = true;
                while (done < xex->size)
                {
                    const size_t want = size_t(std::min<uint64_t>(a.size(), xex->size - done));
                    if (!fromDisc->ReadAt(done, a.data(), want) || !RawRead(real, done, c.data(), want) ||
                        std::memcmp(a.data(), c.data(), want) != 0)
                    {
                        same = false;
                        break;
                    }
                    done += want;
                }
                Check(same && done == xex->size, "default.xex matches the extracted file byte for byte");
            }
        }

        fs::remove_all(dir, ec);
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }
}

int main(int argc, char** argv)
{
    if (argc >= 2)
        return RunReal(argv[1], argc >= 3 ? argv[2] : "");
    const int result = RunSynthetic();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return result;
}
