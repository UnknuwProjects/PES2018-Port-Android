package com.pes2017.recomp

import android.content.Context
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The player's own files live beside the game, not in the app package.
 *
 * Saves, logs, save backups, captures, macros and the shader cache gather
 * in the shared base (the game folder's parent, [GameFolder.sharedBase]):
 * they survive an uninstall, the player can find and send them, and a
 * reinstall picks them up where they were. What stays in the app's own
 * folders is what only this install can use -- downloaded drivers, the
 * Vulkan pipeline cache, the texture store, control layouts, preferences
 * and scratch space.
 *
 * Before a game folder is chosen, or when the shared base cannot be
 * written (all-files access not granted, or since revoked), the old
 * app-folder location is the fallback: a file in the wrong place is a
 * nuisance, a file that could not be written is a dead end. When the
 * shared base becomes writable, whatever the fallback gathered is
 * migrated into it -- merged, never overwritten -- so upgrading loses
 * nothing.
 */
object SharedStorage {

    /** Writable answers, by folder path: probing is a file created and deleted. */
    private val probed = HashMap<String, Boolean>()

    /** Loose-log migration runs once per process and target folder. */
    private val migratedLogs = HashSet<String>()

    /**
     * The shared base's [name] folder when there is one and it can really
     * be written, else the app's own external folder (internal when there
     * is no external volume). Resolving the shared folder also migrates
     * the same-named app folders into it.
     */
    fun dir(context: Context, name: String): File {
        val shared = sharedDir(context, name)
        if (shared != null) {
            migrateLegacyDirs(context, name, shared)
            return shared
        }
        val base = context.getExternalFilesDir(null) ?: context.filesDir
        return File(base, name).apply { mkdirs() }
    }

    /** The shared base's logs folder, or the app's internal files when there is none. */
    fun logsDir(context: Context): File {
        val shared = sharedDir(context, "logs")
        if (shared != null) {
            migrateLooseLogs(context, shared)
            return shared
        }
        return context.filesDir
    }

    /** The shared base's cache folder (shader cache and its skipped list). */
    fun cacheDir(context: Context): File = dir(context, "cache")

    private fun sharedDir(context: Context, name: String): File? {
        val base = runCatching { GameFolder.sharedBase(Prefs(context)) }.getOrNull() ?: return null
        val folder = File(base, name)
        return folder.takeIf { writable(it) }
    }

    private fun writable(folder: File): Boolean = synchronized(probed) {
        probed.getOrPut(folder.absolutePath) {
            try {
                if (!folder.isDirectory && !folder.mkdirs()) return@getOrPut false
                val probe = File(folder, ".write-probe-${android.os.Process.myPid()}")
                probe.writeText("1")
                probe.delete()
                true
            } catch (_: Throwable) {
                false
            }
        }
    }

    // ---- migration ---------------------------------------------------------

    /** The same-named folders the app used to write, merged into [target]. */
    private fun migrateLegacyDirs(context: Context, name: String, target: File) {
        val legacy = listOfNotNull(
            context.getExternalFilesDir(null)?.let { File(it, name) },
            File(context.filesDir, name),
        )
        for (old in legacy) {
            if (old.absolutePath == target.absolutePath) continue
            migrateDirContents(old, target)
        }
    }

    /**
     * Every file under [old] moved into [target] at the same relative
     * path. A name already there is never overwritten: the incoming file
     * lands beside it with a `-migrated` suffix, because a save backup
     * lost to a name clash is exactly what the backup was for. Emptied
     * folders are removed; anything that could not move stays put.
     */
    fun migrateDirContents(old: File, target: File) {
        if (!old.isDirectory) return
        try {
            old.walkTopDown().filter { it.isFile }.toList().forEach { file ->
                val relative = file.relativeTo(old).path
                var destination = File(target, relative)
                if (destination.exists()) {
                    val stem = destination.name.substringBeforeLast('.', destination.name)
                    val extension = destination.name.substringAfterLast('.', "")
                    var suffix = "-migrated"
                    var attempt = 1
                    while (destination.exists()) {
                        destination = File(
                            destination.parentFile,
                            stem + suffix + if (extension.isEmpty()) "" else ".$extension",
                        )
                        suffix = "-migrated-${++attempt}"
                    }
                }
                destination.parentFile?.mkdirs()
                if (moveFile(file, destination)) {
                    destination.setLastModified(file.lastModified())
                }
            }
            // Bottom-up, so a folder emptied by the move goes too.
            old.walkBottomUp().forEach { if (it.isDirectory) it.delete() }
        } catch (_: Throwable) {
            // Migration is best effort: what stayed behind is still readable
            // where it was, and the next launch tries again.
        }
    }

    /** Copy-then-delete, verified by length: rename cannot cross volumes. */
    private fun moveFile(from: File, to: File): Boolean = try {
        from.inputStream().use { input -> to.outputStream().use { input.copyTo(it) } }
        if (to.length() == from.length()) {
            from.delete()
            true
        } else {
            to.delete()
            false
        }
    } catch (_: Throwable) {
        runCatching { to.delete() }
        false
    }

    /**
     * The loose log files the app used to keep in its own folders, gathered
     * into the shared logs folder. The runtime's logs had a mirror copy in
     * the external folder for adb tools; that mirror is a duplicate of the
     * shared log and is simply removed. A fallback log from a run when the
     * shared folder could not be written is a different run, so it is
     * appended -- run headers keep the runs apart.
     */
    private fun migrateLooseLogs(context: Context, logs: File) {
        synchronized(migratedLogs) {
            if (!migratedLogs.add(logs.absolutePath)) return
        }
        try {
            val internal = context.filesDir
            val external = context.getExternalFilesDir(null)
            for (name in listOf("game.log", "game.log.1", "launcher.log", "launcher.log.1")) {
                // The external copy was a mirror of the shared log: a
                // duplicate, capped smaller. It goes; the shared one stays.
                external?.let { File(it, name) }?.let { mirror ->
                    if (mirror.isFile && File(logs, name).isFile) mirror.delete()
                    else if (mirror.isFile) moveFile(mirror, File(logs, name))
                }
                appendInto(File(internal, name), File(logs, name))
            }
            for (name in listOf(
                "events-launcher.txt", "events-launcher.txt.1",
                "events-game.txt", "events-game.txt.1",
                "last-crash-launcher.txt", "last-crash-game.txt",
                "last-crash-launcher.txt.seen", "last-crash-game.txt.seen",
            )) {
                appendInto(File(internal, name), File(logs, name))
            }
            migrateDirContents(File(internal, "crash-history"), File(logs, "crash-history"))
            // Telemetry is one run per file, rotated: the old internal run
            // becomes the shared .1 when that slot is free, and is dropped
            // when the shared folder already holds both generations.
            val telemetry = File(internal, "telemetry.csv")
            if (telemetry.isFile) {
                val current = File(logs, "telemetry.csv")
                val previous = File(logs, "telemetry.csv.1")
                when {
                    !current.exists() -> moveFile(telemetry, current)
                    !previous.exists() -> moveFile(telemetry, previous)
                    else -> telemetry.delete()
                }
            }
            val telemetryOld = File(internal, "telemetry.csv.1")
            if (telemetryOld.isFile) {
                val previous = File(logs, "telemetry.csv.1")
                if (!previous.exists()) moveFile(telemetryOld, previous) else telemetryOld.delete()
            }
        } catch (_: Throwable) {
            // Best effort, as above: the next launch tries again.
        }
    }

    /** [from] appended to [to] (or moved when [to] does not exist), then removed. */
    private fun appendInto(from: File, to: File) {
        if (!from.isFile || from.absolutePath == to.absolutePath) return
        try {
            if (!to.exists()) {
                moveFile(from, to)
                return
            }
            val before = to.length()
            from.inputStream().use { input ->
                java.io.FileOutputStream(to, true).use { output ->
                    output.write('\n'.code)
                    input.copyTo(output)
                }
            }
            if (to.length() > before) from.delete()
        } catch (_: Throwable) {
        }
    }

    // ---- the shader cache --------------------------------------------------

    /**
     * A shader cache from an old location merged into [target] as a union
     * (the [ShaderSeed] logic: entries only ever add), then removed. The
     * player's recorded pipelines are the valuable part, so neither side
     * is ever thinned to make room for the other.
     */
    fun mergeShaderCache(old: File, target: File) {
        if (!old.isFile || old.absolutePath == target.absolutePath) return
        try {
            val oldBytes = old.readBytes()
            val targetBytes = if (target.isFile) target.readBytes() else null
            when (val decision = ShaderSeed.decide(oldBytes, targetBytes)) {
                is ShaderSeed.Decision.Keep -> {
                    // Nothing merged. With no cache at the new home yet, the
                    // old file moves as it is -- a cache this build cannot
                    // parse may still be one the runtime can.
                    if (targetBytes == null) {
                        target.parentFile?.mkdirs()
                        moveFile(old, target)
                        return
                    }
                }
                is ShaderSeed.Decision.Write -> {
                    target.parentFile?.mkdirs()
                    val tmp = File(target.parentFile, target.name + ".migrate.tmp")
                    tmp.writeBytes(decision.bytes)
                    if (!tmp.renameTo(target)) {
                        tmp.copyTo(target, overwrite = true)
                        tmp.delete()
                    }
                }
            }
            old.delete()
        } catch (_: Throwable) {
            // The old cache stays where it was; the next launch retries.
        }
    }

    /**
     * The skipped-pipelines list from an old location unioned into
     * [target]: header (magic, version, count) then 48-byte records
     * (runtime/gpu/vulkan/skipped_keys.h). Oldest first, duplicates one
     * entry, capped at the runtime's 512 keeping the newest.
     */
    fun mergeSkippedPipelines(old: File, target: File) {
        if (!old.isFile || old.absolutePath == target.absolutePath) return
        try {
            val merged = LinkedHashSet<ByteArrayKey>()
            for (file in listOf(old, target)) {
                if (!file.isFile) continue
                val bytes = file.readBytes()
                if (bytes.size < 12) continue
                val head = ByteBuffer.wrap(bytes, 0, 12).order(ByteOrder.LITTLE_ENDIAN)
                if (head.int != 0x31504B53 || head.int != 1) continue
                val count = head.int
                if (count < 0 || bytes.size < 12 + count * 48) continue
                for (i in 0 until count) {
                    merged.add(ByteArrayKey(bytes.copyOfRange(12 + i * 48, 12 + (i + 1) * 48)))
                }
            }
            if (merged.isEmpty()) {
                old.delete()
                return
            }
            val kept = merged.toList().takeLast(512)
            target.parentFile?.mkdirs()
            val out = ByteBuffer.allocate(12 + kept.size * 48).order(ByteOrder.LITTLE_ENDIAN)
            out.putInt(0x31504B53)
            out.putInt(1)
            out.putInt(kept.size)
            kept.forEach { out.put(it.bytes) }
            val tmp = File(target.parentFile, target.name + ".part")
            tmp.writeBytes(out.array())
            if (!tmp.renameTo(target)) {
                tmp.copyTo(target, overwrite = true)
                tmp.delete()
            }
            old.delete()
        } catch (_: Throwable) {
        }
    }

    private class ByteArrayKey(val bytes: ByteArray) {
        override fun equals(other: Any?): Boolean =
            other is ByteArrayKey && bytes.contentEquals(other.bytes)

        override fun hashCode(): Int = bytes.contentHashCode()
    }
}
