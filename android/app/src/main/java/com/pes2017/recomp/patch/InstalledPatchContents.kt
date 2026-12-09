package com.pes2017.recomp.patch

import java.io.File
import java.io.FileOutputStream
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.Locale

/** One CPK of the installed patch, and whether the game is told to load it. */
data class InstalledContentItem(
    val name: String,
    val size: Long,
    val category: PatchContentCategory,
    val enabled: Boolean,
    val priority: Int,
    val unknown0: Int = DpFileListParser.UNKNOWN0.toInt(),
    val unknown1: Int = DpFileListParser.UNKNOWN1.toInt(),
)

/**
 * The contents menu for a patch that is already installed.
 *
 * A component is on exactly when the installed `DpFileList.bin` names it;
 * the game mounts only what the list names. So turning a component off
 * never touches its file — the list is rebuilt to name only the components
 * left on, in their original order with their original priorities, and
 * turning it back on rebuilds the list again. Nothing is reinstalled and
 * no space is freed or needed: the files stay where they are.
 *
 * The one thing the list cannot remember is a disabled component's place:
 * once it leaves the list, its order and priority are gone. That is what
 * the record is for — one `priority<TAB>unknown0<TAB>unknown1<TAB>name` line per CPK on disk, in
 * list order, kept in `patch-state.properties` by the caller. The first
 * toggle writes it from the list as installed, so a later re-enable puts
 * every component back exactly where it was. A record that no longer
 * matches the folder (a CPK added or removed by hand) is rebuilt from the
 * list and the folder instead of trusted.
 *
 * Everything off is a real state, not a broken one: the list is removed,
 * the game loads none of the patch, and the record still knows how to
 * bring it all back. A folder with CPKs and no list at all — copied in by
 * hand — reads the same way, everything off, and enabling components
 * writes the list it was missing.
 *
 * Pure File work, no Android: the temp-dir tests drive it directly.
 */
object InstalledPatchContents {

    const val DP_FILE_LIST = "DpFileList.bin"

    /** What one [apply] did, for the caller's state record and log. */
    data class Applied(
        /** The record to store: every CPK's order and priority. */
        val record: String,
        /** The list bytes now on disk; null when everything is off. */
        val dpBytes: ByteArray?,
        val enabled: Int,
        val total: Int,
        /** List entries that named files not on disk and were dropped. */
        val droppedMissing: List<String>,
    )

    /**
     * The installed components in list order, or null when a list is
     * present but cannot be read — toggling then would rebuild from a
     * guess and could silently drop components, so the caller refuses.
     * An empty list means no CPKs are installed.
     */
    fun read(dir: File, record: String?): List<InstalledContentItem>? {
        val cpks = cpkFiles(dir)
        if (cpks.isEmpty()) return emptyList()
        val entries = readEntries(dir) ?: return null
        return items(cpks, entries, parseRecord(record))
    }

    /**
     * Rebuilds the list to name exactly [enabledNames] (case-insensitive),
     * leaving every file in place. Throws when the current list cannot be
     * read, leaving it untouched.
     */
    fun apply(dir: File, enabledNames: Set<String>, record: String?): Applied {
        val cpks = cpkFiles(dir)
        val entries = readEntries(dir)
            ?: throw IllegalStateException(
                "DpFileList.bin cannot be read; refusing to rebuild it from a guess",
            )
        val current = items(cpks, entries, parseRecord(record))
        val wanted = enabledNames.map { it.lowercase(Locale.US) }.toSet()
        val onDisk = cpks.map { it.name.lowercase(Locale.US) }.toSet()
        val dropped = entries
            .filter { it.name.lowercase(Locale.US) !in onDisk }
            .map { it.name }
        val enabled = current.filter { it.name.lowercase(Locale.US) in wanted }
        val dp = dpFile(dir)
        val bytes = if (enabled.isEmpty()) {
            null
        } else {
            DpFileListParser.serialize(
                enabled.mapIndexed { index, item ->
                    DpFileListEntry(
                        index = index,
                        priority = item.priority,
                        unknown0 = item.unknown0,
                        unknown1 = item.unknown1,
                        name = item.name,
                    )
                },
            )
        }
        if (bytes == null) {
            // Everything off: no list, the game loads none of the patch.
            // The record below is what brings it back.
            if (dp != null && dp.exists() && !dp.delete()) {
                throw IllegalStateException("cannot remove ${dp.path}")
            }
        } else {
            writeAtomically(File(dir, DP_FILE_LIST), bytes)
        }
        return Applied(
            record = encodeRecord(current),
            dpBytes = bytes,
            enabled = enabled.size,
            total = current.size,
            droppedMissing = dropped,
        )
    }

    /** The record for a fresh install: list order first, unlisted CPKs last. */
    fun recordFor(entries: List<DpFileListEntry>, cpkNames: List<String>): String {
        val listed = entries.map { it.name.lowercase(Locale.US) }.toSet()
        val items = entries.map {
            InstalledContentItem(
                it.name, 0, PatchContents.categorize(it.name), true, it.priority,
                it.unknown0, it.unknown1,
            )
        } + unlisted(cpkNames.filter { it.lowercase(Locale.US) !in listed }, entries)
        return encodeRecord(items)
    }

    /**
     * The record after a partial install merges into the installed patch:
     * components already there keep their recorded place, a replaced CPK
     * keeps its place too, and genuinely new ones append in list order.
     * Without this, installing one extra CPK would forget where every
     * disabled component belongs.
     */
    fun mergeRecord(
        existing: String?,
        entries: List<DpFileListEntry>,
        cpkNames: List<String>,
    ): String {
        val recorded = parseRecord(existing)
        if (recorded.isEmpty()) return recordFor(entries, cpkNames)
        val fresh = parseRecord(recordFor(entries, cpkNames))
        val known = recorded.map { it.name.lowercase(Locale.US) }.toSet()
        // New components append below every recorded priority, whatever
        // priority their own pack gave them.
        var next = recorded.minOf { it.priority } - 1
        val merged = recorded + fresh
            .filter { it.name.lowercase(Locale.US) !in known }
            .map { it.copy(priority = next--) }
        return merged.joinToString("\n") {
            "${it.priority}\t${it.unknown0}\t${it.unknown1}\t${it.name}"
        }
    }

    // ---- reading ---------------------------------------------------------

    private fun cpkFiles(dir: File): List<File> =
        if (!dir.isDirectory) {
            emptyList()
        } else {
            dir.listFiles()
                ?.filter { it.isFile && it.name.endsWith(".cpk", ignoreCase = true) }
                ?: emptyList()
        }

    private fun dpFile(dir: File): File? =
        dir.listFiles()?.firstOrNull {
            it.isFile && it.name.equals(DP_FILE_LIST, ignoreCase = true)
        }

    /** The list's entries; empty when there is no list, null when unreadable. */
    private fun readEntries(dir: File): List<DpFileListEntry>? {
        val dp = dpFile(dir) ?: return emptyList()
        if (dp.length() > MAX_DP_FILE_BYTES) return null
        return runCatching { DpFileListParser.parse(dp.readBytes()) }.getOrNull()
    }

    /**
     * Components in canonical order: the record's order when it still
     * covers exactly the folder, otherwise list order with unlisted files
     * after it. Enabled and priority come from the list where it speaks;
     * a disabled component's priority is the record's.
     */
    private fun items(
        cpks: List<File>,
        entries: List<DpFileListEntry>,
        record: List<Recorded>,
    ): List<InstalledContentItem> {
        val byLower = cpks.associateBy { it.name.lowercase(Locale.US) }
        val entryByLower = entries.associateBy { it.name.lowercase(Locale.US) }
        val recordNames = record.map { it.name.lowercase(Locale.US) }
        val order: List<Recorded> =
            if (recordNames.size == cpks.size &&
                recordNames.toSet() == byLower.keys
            ) {
                record
            } else {
                val listed = entries
                    .filter { it.name.lowercase(Locale.US) in byLower }
                    .map {
                        Recorded(
                            byLower.getValue(it.name.lowercase(Locale.US)).name,
                            it.priority, it.unknown0, it.unknown1,
                        )
                    }
                val rest = cpks
                    .filter { it.name.lowercase(Locale.US) !in entryByLower }
                    .map { it.name }
                    .sortedBy { it.lowercase(Locale.US) }
                listed + unlisted(rest, entries).map {
                    Recorded(it.name, it.priority, it.unknown0, it.unknown1)
                }
            }
        return order.map { recorded ->
            val file = byLower.getValue(recorded.name.lowercase(Locale.US))
            val entry = entryByLower[recorded.name.lowercase(Locale.US)]
            InstalledContentItem(
                name = file.name,
                size = file.length(),
                category = PatchContents.categorize(file.name),
                enabled = entry != null,
                priority = entry?.priority ?: recorded.priority,
                unknown0 = entry?.unknown0 ?: recorded.unknown0,
                unknown1 = entry?.unknown1 ?: recorded.unknown1,
            )
        }
    }

    /**
     * Files the list does not name get priorities below every listed one,
     * in name order, so enabling one appends it after the pack's own
     * components instead of jumping ahead of them.
     */
    private fun unlisted(
        names: List<String>,
        entries: List<DpFileListEntry>,
    ): List<InstalledContentItem> {
        var next = (entries.minOfOrNull { it.priority } ?: FIRST_PRIORITY) - 1
        return names.map { name ->
            InstalledContentItem(
                name, 0, PatchContents.categorize(name), false, next--,
            )
        }
    }

    // ---- the record ------------------------------------------------------

    private fun encodeRecord(items: List<InstalledContentItem>): String =
        items.joinToString("\n") {
            "${it.priority}\t${it.unknown0}\t${it.unknown1}\t${it.name}"
        }

    /** One recorded place: name, priority and the record constants. */
    private data class Recorded(
        val name: String,
        val priority: Int,
        val unknown0: Int,
        val unknown1: Int,
    )

    private fun parseRecord(record: String?): List<Recorded> {
        if (record.isNullOrBlank()) return emptyList()
        val seen = HashSet<String>()
        return record.lines().mapNotNull { line ->
            val parts = line.split('\t', limit = 4)
            if (parts.size < 4) return@mapNotNull null
            val priority = parts[0].trim().toIntOrNull() ?: return@mapNotNull null
            val unknown0 = parts[1].trim().toIntOrNull() ?: return@mapNotNull null
            val unknown1 = parts[2].trim().toIntOrNull() ?: return@mapNotNull null
            val name = parts[3].trim()
            if (name.isEmpty() || !seen.add(name.lowercase(Locale.US))) {
                null
            } else {
                Recorded(name, priority, unknown0, unknown1)
            }
        }
    }

    /** One rename, so a process death leaves the old list or the new one. */
    private fun writeAtomically(file: File, bytes: ByteArray) {
        file.parentFile?.mkdirs()
        val temp = File(file.parentFile, file.name + ".tmp")
        FileOutputStream(temp).use { out ->
            out.write(bytes)
            out.fd.sync()
        }
        try {
            Files.move(
                temp.toPath(),
                file.toPath(),
                StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE,
            )
        } catch (_: AtomicMoveNotSupportedException) {
            Files.move(
                temp.toPath(),
                file.toPath(),
                StandardCopyOption.REPLACE_EXISTING,
            )
        }
    }

    private const val MAX_DP_FILE_BYTES = 1024 * 1024

    /** Where an unlisted file's priority starts when there is no list. */
    private const val FIRST_PRIORITY = 101
}
