package com.pes2017.recomp

import android.app.ActivityManager
import android.content.Context
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/**
 * Copies of the game's saves: Master League, Become a Legend, edit data, the
 * system data and the profile. The runtime keeps them all under `saves/`
 * beside the game folder (runtime/android/jni.cpp changes to the game folder's
 * parent; docs/saves.md), one directory per content package, so a backup is
 * that folder as a zip whose entries all start with `saves/`.
 *
 * Two kinds: one the player writes wherever they like (Settings > Game files),
 * and an automatic one taken in the app's own folder each time a match is
 * started from the launcher, the last [KEEP_AUTOMATIC] of them kept.
 */
object SaveBackup {

    private const val PREFIX = "saves/"
    private const val KEEP_AUTOMATIC = 5
    private const val MAX_PACKAGE_BYTES = 100L * 1024 * 1024
    private const val MAX_TOTAL_BYTES = 512L * 1024 * 1024
    private val NOT_SAVES = setOf("patch-backups", "patch-staging")

    /** The folder the runtime saves into for the chosen game folder. */
    fun savesDir(context: Context, prefs: Prefs): File {
        val game = prefs.gameDirectory.ifEmpty { null }?.let { File(it) }
        val base = context.getExternalFilesDir(null) ?: context.filesDir
        return File(game?.parentFile ?: base, "saves")
    }

    /**
     * Where the automatic backups are kept: beside the game, in the shared
     * base, so they survive an uninstall -- a backup that goes with the app
     * is no backup. The app's own folder is the fallback before a game
     * folder is chosen, and whatever gathered there is migrated across.
     */
    fun automaticDir(context: Context): File = SharedStorage.dir(context, "save_backups")

    /** The packages in the saves folder (one directory each), for showing what a backup holds. */
    fun packages(saves: File): List<String> =
        saves.listFiles()
            ?.filter {
                it.isDirectory &&
                    !it.name.contains(".bak", ignoreCase = true) &&
                    it.name !in NOT_SAVES
            }
            ?.map { it.name }
            ?.sorted()
            ?: emptyList()

    /** One save package and when it was last written, for the Files page. */
    data class PackageDetail(val name: String, val lastModified: Long)

    /**
     * The packages with their real last-saved times, newest first. A
     * package is a directory, and a directory's own time only moves when
     * entries come and go, so the time shown is the newest file inside it:
     * the moment the game last wrote that save. (The date inside the game,
     * like a Master League season's, is the game's own calendar and is not
     * touched by this.)
     */
    fun packageDetails(saves: File): List<PackageDetail> =
        packages(saves)
            .map { name -> PackageDetail(name, lastModifiedOf(File(saves, name))) }
            .sortedByDescending { it.lastModified }

    private fun lastModifiedOf(packageDir: File): Long {
        var newest = 0L
        packageDir.walkTopDown().forEach { file ->
            if (file.isFile && file.lastModified() > newest) newest = file.lastModified()
        }
        // An empty package has no file to date it by; its folder's time is
        // the best there is.
        return if (newest > 0) newest else packageDir.lastModified()
    }

    /**
     * When an automatic backup was taken. The stamp in its name is the wall
     * time it was written, which stays right even if the file is later
     * copied about; the file's own time is the fallback for a name that
     * does not parse.
     */
    fun automaticBackupTime(backup: File): Long {
        val stamp = backup.name.removePrefix("auto-").removeSuffix(".zip")
        return try {
            SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).parse(stamp)?.time
                ?: backup.lastModified()
        } catch (_: Exception) {
            backup.lastModified()
        }
    }

    /** Whether the game's process is up: its saves must not be replaced under it. */
    fun gameRunning(context: Context): Boolean {
        val manager = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return false
        val game = context.packageName + ":game"
        return manager.runningAppProcesses?.any { it.processName == game } == true
    }

    /** Writes the save packages as a zip. Returns the number of files written. */
    fun write(saves: File, out: OutputStream): Int {
        val dirs = packages(saves).map { File(saves, it) }
        return writePackages(dirs, out)
    }

    private fun writePackages(packages: List<File>, out: OutputStream): Int {
        var count = 0
        ZipOutputStream(out.buffered()).use { zip ->
            packages.forEach { packageDir ->
                if (!packageDir.isDirectory) return@forEach
                packageDir.walkTopDown().filter { it.isFile }.forEach { file ->
                    val name = PREFIX + file.relativeTo(packageDir).invariantSeparatorsPath
                    val entryName = PREFIX + packageDir.name + "/" + name.removePrefix(PREFIX)
                    zip.putNextEntry(ZipEntry(entryName).apply { time = file.lastModified() })
                    file.inputStream().use { it.copyTo(zip) }
                    zip.closeEntry()
                    count++
                }
            }
        }
        return count
    }

    /**
     * Replaces the saves folder with a backup's. The backup is unpacked beside
     * it first and swapped in only once it is whole; the saves it replaces are
     * kept as `saves.before-restore-<time>`, so a wrong choice can be undone by
     * hand. Throws if the zip is not one of these backups.
     */
    fun restore(saves: File, input: InputStream): Int {
        val parent = saves.absoluteFile.parentFile ?: throw IllegalStateException("no folder above $saves")
        val staging = File(parent, "saves.restoring")
        staging.deleteRecursively()
        staging.mkdirs()
        var count = 0
        var total = 0L
        try {
            ZipInputStream(input.buffered()).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    val name = entry.name.replace('\\', '/')
                    if (!name.startsWith(PREFIX)) throw IllegalArgumentException("not a save backup: $name")
                    if (entry.size > MAX_PACKAGE_BYTES) {
                        throw IllegalArgumentException("a save package in the backup is too large")
                    }
                    val target = File(staging, name.removePrefix(PREFIX)).canonicalFile
                    if (!target.path.startsWith(staging.canonicalPath + File.separator)) {
                        throw IllegalArgumentException("a path outside the saves: $name")
                    }
                    if (entry.isDirectory) { target.mkdirs(); continue }
                    target.parentFile?.mkdirs()
                    var fileBytes = 0L
                    target.outputStream().use { out ->
                        val buffer = ByteArray(64 * 1024)
                        while (true) {
                            val read = zip.read(buffer)
                            if (read <= 0) break
                            fileBytes += read
                            total += read
                            if (fileBytes > MAX_PACKAGE_BYTES || total > MAX_TOTAL_BYTES) {
                                throw IllegalArgumentException("the backup is larger than a save can be")
                            }
                            out.write(buffer, 0, read)
                        }
                    }
                    if (entry.time > 0) target.setLastModified(entry.time)
                    count++
                }
            }
            if (count == 0) throw IllegalArgumentException("the backup is empty")
            var kept: File? = null
            if (saves.exists()) {
                kept = File(parent, "saves.before-restore-" + stamp())
                if (!saves.renameTo(kept)) throw IllegalStateException("could not move the current saves aside")
            }
            if (!staging.renameTo(saves)) {
                kept?.renameTo(saves)   // put the player's own saves back rather than leave none
                throw IllegalStateException("could not put the restored saves in place")
            }
            return count
        } finally {
            staging.deleteRecursively()
        }
    }

    /** The automatic backup before a match; quiet, and only when there is something to keep. */
    fun automatic(context: Context, prefs: Prefs) {
        val saves = savesDir(context, prefs)
        if (packages(saves).isEmpty()) return
        val dir = automaticDir(context)
        dir.mkdirs()
        val file = File(dir, "auto-${stamp()}.zip")
        try {
            val chosen = ArrayList<File>()
            var total = 0L
            for (name in packages(saves)) {
                val packageDir = File(saves, name)
                val bytes = sizeOf(packageDir)
                // A misrouted saves folder must never try to zip a 13 GB
                // patch package. The caps are per package and for the whole
                // archive; a skipped package is simply left out.
                if (bytes <= 0 || bytes > MAX_PACKAGE_BYTES) continue
                if (total + bytes > MAX_TOTAL_BYTES) continue
                chosen.add(packageDir)
                total += bytes
            }
            if (chosen.isEmpty()) return
            // Saves that have not changed since the newest automatic
            // backup need no new zip: re-zipping them on every launch
            // took seconds and pushed identical backups through the
            // keep-five rotation.
            val newestSave = chosen.maxOf { lastModifiedOf(it) }
            val newestBackup = automaticBackups(context).firstOrNull()
            if (newestBackup != null &&
                automaticBackupTime(newestBackup) >= newestSave
            ) return
            file.outputStream().use { writePackages(chosen, it) }
        } catch (_: Throwable) {
            file.delete()
            return
        }
        automaticBackups(context).drop(KEEP_AUTOMATIC).forEach { it.delete() }
    }

    private fun sizeOf(file: File): Long =
        if (file.isFile) file.length()
        else file.walkTopDown().filter { it.isFile }.sumOf { it.length() }

    /** The automatic backups, newest first. */
    fun automaticBackups(context: Context): List<File> =
        automaticDir(context).listFiles { f -> f.isFile && f.name.endsWith(".zip") }
            ?.sortedByDescending { it.name } ?: emptyList()

    /** The file name offered for a backup the player saves. */
    fun suggestedName(): String = "pes2018-saves-${stamp()}.zip"

    private fun stamp(): String = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
}
