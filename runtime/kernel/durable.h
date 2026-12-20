#pragma once
#include <cstdio>
#include <filesystem>

// Durable writes. Everything this runtime saves is small, written rarely and
// irreplaceable, and both hosts it runs on can take the process away mid-write:
// Android's low memory killer does it by design, and a lost Vulkan device exits
// outright (gpu/vulkan/renderer.cpp, OnDeviceLost). See durable.cpp for why
// neither fflush nor opening the target for writing is enough.
//
// Deliberately free of any dependency on the guest or the recompiled image, so
// the checks in tests/durable_test.cpp can build against it on its own.
namespace kernel
{
    // Pushes a stream's bytes to storage. fflush alone only moves them into the
    // kernel's page cache, which is written back whenever the kernel chooses.
    bool SyncStream(std::FILE* f);

    // Writes `path` so that losing the process part-way cannot destroy what was
    // there before: a temporary beside it, synced, then renamed over it, with
    // the previous contents kept as "<path>.bak".
    bool WriteFileAtomically(const std::filesystem::path& path, const void* bytes, size_t size);

    // Removes a directory tree file by file, so one entry the host refuses
    // to unlink (a media file Android's shared storage trashes instead of
    // deleting, say) does not stop the rest going. True when nothing is
    // left at `path`.
    bool RemoveDirectoryTree(const std::filesystem::path& path);

    // Moves a save package aside to "<package>.bak", one generation deep,
    // so its name is free for the title to write a fresh package into.
    // The previous backup goes first; if the host will not let it go, it
    // is renamed out of the way instead, and if the package itself cannot
    // take the ".bak" name it takes a numbered one -- the name being free
    // is the promise, which name the old save ended under is not. True
    // when nothing is left at `package`.
    bool RotateDirectoryAside(const std::filesystem::path& package);

    // Puts back any file in a package that Android's shared storage
    // trashed instead of deleting: ".trashed-<number>-data.png" becomes
    // "data.png" again when that name is missing. A package missing its
    // data.png is one the title will not overwrite -- it reads the old
    // files back before saving and quietly gives up -- so the damage an
    // old delete did has to be undone before the title looks. Returns
    // how many files were put back.
    int RestoreTrashedFiles(const std::filesystem::path& package);
}
