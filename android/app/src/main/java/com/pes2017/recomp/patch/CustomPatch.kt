package com.pes2017.recomp.patch

import java.io.File
import java.io.FileOutputStream
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/**
 * The player's own patch component, built in the launcher.
 *
 * Loose files (a ball pack's DDS/BIN, a kit, a menu texture) are packed
 * into one new CPK, [NAME], placed in the installed patch folder and
 * named first in DpFileList.bin at the highest priority. The game then
 * loads those inner paths from the custom component instead of the disc
 * or the installed pack — the original CPKs and ISO are never touched,
 * and turning the component off in the contents menu (or removing it)
 * restores stock exactly.
 *
 * Safety: the set is validated before anything is written, the CPK is
 * built to a temp file and read back, the previous custom component and
 * DpFileList are copied to a dated backup under patch-backups/custom-*
 * before the swap, and any failure restores both. An unreadable
 * DpFileList refuses the build rather than guessing a new list.
 */
object CustomPatch {

    const val NAME = "99-USER_MOD.cpk"

    data class Built(
        val files: Int,
        val bytes: Long,
        val cpkBytes: Long,
        val backupDir: File,
        val dpBytes: ByteArray,
    )

    /**
     * Builds and installs the custom component into [patchDir]
     * (dlc/SYSTEM00000000). [root] is the game root holding
     * patch-backups. Throws with the reason; on failure the folder is
     * left as it was.
     */
    fun install(
        root: File,
        patchDir: File,
        entries: List<CpkWriteEntry>,
        now: Date = Date(),
    ): Built {
        val files = CpkWriter.validate(entries)
        patchDir.mkdirs()
        val dpFile = patchDir.listFiles()?.firstOrNull {
            it.isFile && it.name.equals(InstalledPatchContents.DP_FILE_LIST, true)
        }
        val existing = if (dpFile == null) {
            emptyList()
        } else {
            require(dpFile.length() <= 1024 * 1024) {
                "DpFileList.bin is too large to read safely"
            }
            try {
                DpFileListParser.parse(dpFile.readBytes())
            } catch (e: Exception) {
                throw IllegalStateException(
                    "DpFileList.bin cannot be read; refusing to rebuild it " +
                        "from a guess",
                    e,
                )
            }
        }
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(now)
        val backupDir = File(root, "patch-backups/custom-$stamp")
        require(!backupDir.exists()) { "backup already exists: ${backupDir.path}" }
        backupDir.mkdirs()

        val target = File(patchDir, NAME)
        val temp = File(patchDir, "$NAME.tmp")
        var swapped = false
        try {
            // Backup first: previous list and previous custom component.
            dpFile?.copyTo(File(backupDir, InstalledPatchContents.DP_FILE_LIST))
            if (target.isFile) target.copyTo(File(backupDir, NAME))

            CpkWriter.write(files, temp)
            move(temp, target)
            swapped = true

            val priority = (existing.maxOfOrNull { it.priority } ?: 100) + 1
            val kept = existing.filterNot { it.name.equals(NAME, true) }
            val entriesOut = listOf(
                DpFileListEntry(0, priority, 100, 101, NAME),
            ) + kept.mapIndexed { index, entry -> entry.copy(index = index + 1) }
            val dpBytes = DpFileListParser.serialize(entriesOut)
            // The list the game reads must parse and name our component.
            val parsed = DpFileListParser.parse(dpBytes)
            require(parsed.first().name == NAME) { "new DpFileList is wrong" }
            writeAtomically(File(patchDir, InstalledPatchContents.DP_FILE_LIST), dpBytes)
            return Built(
                files = files.size,
                bytes = files.sumOf { it.size },
                cpkBytes = target.length(),
                backupDir = backupDir,
                dpBytes = dpBytes,
            )
        } catch (t: Throwable) {
            temp.delete()
            if (swapped) {
                // Put the previous component and list back.
                val oldCpk = File(backupDir, NAME)
                if (oldCpk.isFile) {
                    runCatching { move(oldCpk.copyTo(File(patchDir, "$NAME.restore"), true), target) }
                } else {
                    target.delete()
                }
                val oldDp = File(backupDir, InstalledPatchContents.DP_FILE_LIST)
                if (oldDp.isFile) {
                    runCatching {
                        writeAtomically(
                            File(patchDir, InstalledPatchContents.DP_FILE_LIST),
                            oldDp.readBytes(),
                        )
                    }
                } else {
                    File(patchDir, InstalledPatchContents.DP_FILE_LIST).delete()
                }
            }
            throw t
        }
    }

    /**
     * Exports the installed custom component as a shareable zip: the
     * CPK, a manifest of its inner paths, and a short readme. Another
     * player imports the zip in the same screen; nothing else from the
     * installed pack travels with it.
     */
    fun export(patchDir: File, target: File): File {
        val cpk = File(patchDir, NAME)
        require(cpk.isFile) { "no custom patch is installed" }
        val inner = CpkToc.sample(cpk)
            ?: throw IllegalStateException("custom patch cannot be read")
        target.parentFile?.mkdirs()
        val temp = File(target.parentFile, target.name + ".tmp")
        ZipOutputStream(FileOutputStream(temp)).use { zip ->
            zip.putNextEntry(ZipEntry(NAME))
            cpk.inputStream().use { it.copyTo(zip) }
            zip.closeEntry()
            zip.putNextEntry(ZipEntry("custom-patch.txt"))
            val text = buildString {
                appendLine("PES 2018 custom patch")
                appendLine("Import it from Patch > Build my own patch > Import.")
                appendLine()
                inner.forEach { appendLine("${it.size}\t${it.path}") }
            }
            zip.write(text.toByteArray(Charsets.UTF_8))
            zip.closeEntry()
        }
        move(temp, target)
        return target
    }

    /**
     * Imports a custom patch zip (or a loose custom CPK) built by
     * [export]: its inner files are read back out and rebuilt through
     * the same validated path as a folder build, so a tampered archive
     * cannot smuggle paths the builder would refuse. Zip entries are
     * streamed to scratch first; entry names are never used as paths.
     */
    fun importArchive(
        root: File,
        patchDir: File,
        archive: File,
        scratch: File,
    ): Built {
        scratch.mkdirs()
        val cpkFile = if (archive.name.endsWith(".cpk", true)) {
            archive
        } else {
            var found: File? = null
            ZipInputStream(archive.inputStream()).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    if (!entry.isDirectory &&
                        entry.name.substringAfterLast('/').equals(NAME, true)
                    ) {
                        val out = File(scratch, NAME)
                        FileOutputStream(out).use { zip.copyTo(it) }
                        found = out
                        break
                    }
                }
            }
            found ?: throw IllegalArgumentException(
                "zip does not contain $NAME",
            )
        }
        val inner = CpkToc.sample(cpkFile)
            ?: throw IllegalArgumentException("custom patch CPK cannot be read")
        val head = ByteArray(0x8000)
        cpkFile.inputStream().use { it.read(head) }
        val info = CpkToc.headerInfo(head)
            ?: throw IllegalArgumentException("custom patch header cannot be read")
        var pos = info.contentOffset
        val entries = inner.map { file ->
            val offset = pos
            pos = ((pos + file.size + CpkWriter.ALIGN - 1) / CpkWriter.ALIGN) *
                CpkWriter.ALIGN
            CpkWriteEntry(file.path, file.size) {
                val raf = java.io.RandomAccessFile(cpkFile, "r")
                raf.seek(offset)
                object : java.io.InputStream() {
                    private var left = file.size
                    override fun read(): Int {
                        if (left <= 0) return -1
                        val value = raf.read()
                        if (value >= 0) left--
                        return value
                    }
                    override fun read(buffer: ByteArray, off: Int, len: Int): Int {
                        if (left <= 0) return -1
                        val n = raf.read(buffer, off, minOf(len.toLong(), left).toInt())
                        if (n > 0) left -= n
                        return n
                    }
                    override fun close() = raf.close()
                }
            }
        }
        return install(root, patchDir, entries)
    }

    /**
     * Undoes the last custom build: restores the newest
     * patch-backups/custom-* list and component. The state before the
     * undo is itself backed up, so undo can be undone by building again
     * from the newer backup folder name the caller logs.
     */
    fun undo(root: File, patchDir: File, now: Date = Date()): File {
        val backups = File(root, "patch-backups").listFiles()
            ?.filter { it.isDirectory && it.name.startsWith("custom-") }
            ?.sortedBy { it.name }
            ?: emptyList()
        val latest = backups.lastOrNull()
            ?: throw IllegalStateException("no custom patch backup to undo to")
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(now)
        val safety = File(root, "patch-backups/custom-undo-$stamp")
        require(!safety.exists()) { "backup already exists: ${safety.path}" }
        safety.mkdirs()
        patchDir.mkdirs()
        val dp = File(patchDir, InstalledPatchContents.DP_FILE_LIST)
        val cpk = File(patchDir, NAME)
        if (dp.isFile) dp.copyTo(File(safety, dp.name))
        if (cpk.isFile) cpk.copyTo(File(safety, NAME))

        val oldDp = File(latest, InstalledPatchContents.DP_FILE_LIST)
        val oldCpk = File(latest, NAME)
        if (oldCpk.isFile) {
            val temp = File(patchDir, "$NAME.restore")
            oldCpk.copyTo(temp, overwrite = true)
            move(temp, cpk)
        } else {
            cpk.delete()
        }
        if (oldDp.isFile) {
            writeAtomically(dp, oldDp.readBytes())
        } else {
            dp.delete()
        }
        return latest
    }

    private fun move(from: File, to: File) {
        try {
            Files.move(
                from.toPath(), to.toPath(),
                StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE,
            )
        } catch (_: AtomicMoveNotSupportedException) {
            Files.move(
                from.toPath(), to.toPath(),
                StandardCopyOption.REPLACE_EXISTING,
            )
        }
    }

    private fun writeAtomically(file: File, bytes: ByteArray) {
        file.parentFile?.mkdirs()
        val temp = File(file.parentFile, file.name + ".tmp")
        FileOutputStream(temp).use { out ->
            out.write(bytes)
            out.fd.sync()
        }
        move(temp, file)
    }
}
