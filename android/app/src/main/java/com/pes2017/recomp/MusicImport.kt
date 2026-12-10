package com.pes2017.recomp

import java.io.File
import java.io.InputStream
import java.security.MessageDigest

/**
 * Importing the player's songs into the music folder beside the game.
 *
 * Copy keeps the source where it is. Move deletes each source only after
 * its copy is complete and verified (size and SHA-256 re-read from the
 * destination), so a failure or a cancel never loses a song: the partial
 * `.part` file is removed and the source stays untouched.
 *
 * Kept free of Android so the copy/move rules run in host tests; the
 * activity supplies streams and the source delete for SAF documents.
 */
object MusicImport {

    /** One picked song: [size] is -1 when the provider does not say. */
    class Source(
        val name: String,
        val size: Long,
        val open: () -> InputStream?,
        val delete: () -> Boolean,
    )

    data class Result(
        val imported: Int = 0,
        val moved: Int = 0,
        val keptSources: Int = 0,
        val skipped: Int = 0,
        val failed: Int = 0,
        val cancelled: Boolean = false,
    )

    fun isSupported(name: String): Boolean =
        name.substringAfterLast('.', "").lowercase() in MusicPlaylist.extensions

    /** A plain file name: no folders, no leading dots, bounded length. */
    fun safeName(name: String): String {
        val base = name.substringAfterLast('/').substringAfterLast('\\')
            .replace(Regex("[\\u0000-\\u001f]"), "_")
            .trim().trimStart('.')
        val stem = base.substringBeforeLast('.', base).ifBlank { "song" }
        val ext = base.substringAfterLast('.', "").lowercase()
        val bounded = stem.take(120).trim().ifBlank { "song" }
        return if (ext.isEmpty()) bounded else "$bounded.$ext"
    }

    /** [name], or "name (2).ext" and up while that name is taken. */
    fun uniqueName(name: String, taken: Set<String>): String {
        if (name.lowercase() !in taken) return name
        val stem = name.substringBeforeLast('.', name)
        val ext = name.substringAfterLast('.', "")
        var n = 2
        while (true) {
            val candidate = if (ext.isEmpty()) "$stem ($n)" else "$stem ($n).$ext"
            if (candidate.lowercase() !in taken) return candidate
            n++
        }
    }

    /**
     * Copy (or move) every supported source into [destDir].
     * [onProgress] gets the current file name, its index, the total count
     * and the bytes written so far across the whole import.
     */
    fun importAll(
        sources: List<Source>,
        destDir: File,
        move: Boolean,
        shouldContinue: () -> Boolean = { true },
        onProgress: (name: String, index: Int, total: Int, bytes: Long) -> Unit =
            { _, _, _, _ -> },
    ): Result {
        destDir.mkdirs()
        val taken = (destDir.list()?.map { it.lowercase() } ?: emptyList()).toMutableSet()
        var result = Result()
        var bytesTotal = 0L
        for ((index, source) in sources.withIndex()) {
            if (!shouldContinue()) return result.copy(cancelled = true)
            if (!isSupported(source.name) || source.size == 0L) {
                result = result.copy(skipped = result.skipped + 1)
                continue
            }
            val name = uniqueName(safeName(source.name), taken)
            val part = File(destDir, "$name.part")
            val dest = File(destDir, name)
            onProgress(name, index, sources.size, bytesTotal)
            val copied = try {
                copyVerified(source, part) { written ->
                    onProgress(name, index, sources.size, bytesTotal + written)
                }
            } catch (_: Throwable) {
                null
            }
            if (copied == null || !shouldContinue()) {
                part.delete()
                if (!shouldContinue()) return result.copy(cancelled = true)
                result = result.copy(failed = result.failed + 1)
                continue
            }
            if (!part.renameTo(dest)) {
                part.delete()
                result = result.copy(failed = result.failed + 1)
                continue
            }
            taken += name.lowercase()
            bytesTotal += copied
            result = result.copy(imported = result.imported + 1)
            if (move) {
                if (runCatching { source.delete() }.getOrDefault(false)) {
                    result = result.copy(moved = result.moved + 1)
                } else {
                    // The song is safely imported; only the source could
                    // not be removed, and the result says so honestly.
                    result = result.copy(keptSources = result.keptSources + 1)
                }
            }
        }
        return result
    }

    /** Copy to [part], then re-read it: size and hash must match the source. */
    private fun copyVerified(source: Source, part: File, onBytes: (Long) -> Unit): Long? {
        val input = source.open() ?: return null
        val digest = MessageDigest.getInstance("SHA-256")
        var written = 0L
        input.use { stream ->
            part.outputStream().use { out ->
                val buffer = ByteArray(256 * 1024)
                while (true) {
                    val read = stream.read(buffer)
                    if (read < 0) break
                    out.write(buffer, 0, read)
                    digest.update(buffer, 0, read)
                    written += read
                    onBytes(written)
                }
            }
        }
        if (written == 0L) return null
        if (source.size > 0 && written != source.size) return null
        val verify = MessageDigest.getInstance("SHA-256")
        var reread = 0L
        part.inputStream().use { stream ->
            val buffer = ByteArray(256 * 1024)
            while (true) {
                val read = stream.read(buffer)
                if (read < 0) break
                verify.update(buffer, 0, read)
                reread += read
            }
        }
        if (reread != written) return null
        if (!digest.digest().contentEquals(verify.digest())) return null
        return written
    }
}
