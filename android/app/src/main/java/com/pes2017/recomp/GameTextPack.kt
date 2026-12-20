package com.pes2017.recomp

import android.content.Context
import android.util.Log
import java.io.File

/**
 * The Indonesian game text, bundled with the app and laid where the game
 * reads it.
 *
 * The game's own text (menus, Master League, messages) ships translated as
 * two whole CPK files that ride the runtime's mods overlay: the runtime
 * looks in a "mods" folder before it answers from the disc -- inside the
 * game folder for an extracted copy, beside the image for an ISO (see
 * OpenFileCommon in runtime/kernel/files.cpp). So there is nothing to patch
 * and nothing to configure in the game: the app keeps its two files in that
 * folder, and the player's own files there are never touched -- a file with
 * either name that is not byte-for-byte the bundled pack is left exactly as
 * found, and the overlay serves theirs instead.
 *
 * Ownership is the content itself: a placed file counts as ours while its
 * SHA-256 is one this app shipped (the current pack, or an older one after
 * an update). A small stamp file records the pack version once both files
 * check out, so a settled install is recognised by sizes alone and the
 * hashes are only re-read when something actually looks different.
 *
 * Whether the pack belongs in place at all is the app's one language
 * choice (Prefs.appLanguage, AppLanguage.gameTextPackOn): Indonesian --
 * chosen, or the phone's own language under SYSTEM -- and it is laid
 * down; any other language and it is taken away, because Indonesian is
 * the only translation there is and the game otherwise plays in its own
 * English.
 */
object GameTextPack {

    private const val TAG = "GameTextPack"

    /** Bumped whenever the bundled translation changes. */
    const val PACK_VERSION = 1

    private const val ASSET_DIR = "game_text_id"
    private const val STAMP_NAME = "game_text_id.version"

    class PackFile(val name: String, val size: Long, val sha256: String)

    val FILES: List<PackFile> = listOf(
        PackFile(
            "dt20_eng_x36.cpk", 445_191L,
            "8869f6c62cd475a36d5fc65236051954cf6609ff9bdff3c63195e0dca3eb0b05",
        ),
        PackFile(
            "dt17_x36.cpk", 124_013L,
            "8da2bce3321ad085c279335b622640610a6bfdc4f23a377ac1ff4f58d297850a",
        ),
    )

    /** Hashes of packs older than [PACK_VERSION], by file name: still ours, so an update replaces them. */
    private val PREVIOUS_SHA256: Map<String, Set<String>> = emptyMap()

    /** What a file with a pack name in the mods folder turns out to be. */
    enum class Placed { ABSENT, CURRENT, PREVIOUS, FOREIGN }

    /** What sync does with it. */
    enum class Act { PLACE, KEEP, REPLACE, SKIP, REMOVE, LEAVE }

    fun decide(enabled: Boolean, placed: Placed): Act = when {
        !enabled ->
            if (placed == Placed.CURRENT || placed == Placed.PREVIOUS) Act.REMOVE else Act.LEAVE
        placed == Placed.ABSENT -> Act.PLACE
        placed == Placed.CURRENT -> Act.KEEP
        placed == Placed.PREVIOUS -> Act.REPLACE
        else -> Act.SKIP
    }

    /**
     * The mods folder for a game root, spelled the way the runtime works it
     * out: inside a game folder, beside a disc image. Pure path arithmetic;
     * [rootIsFile] is the only fact taken from the disk.
     */
    fun modsPath(gameDirectory: String, rootIsFile: Boolean): String {
        val root = File(gameDirectory)
        return if (rootIsFile) File(root.parentFile, "mods").path else File(root, "mods").path
    }

    fun modsDirectory(gameDirectory: String): File? {
        if (gameDirectory.isEmpty()) return null
        val root = File(gameDirectory)
        return File(modsPath(gameDirectory, root.isFile))
    }

    /**
     * Settles the pack against the player's language: places or refreshes
     * our files when the choice calls for Indonesian, takes only ours away
     * when it does not. Best effort by design -- a folder that cannot be
     * written (a shared location whose access was revoked) is logged and
     * left; the start of every run calls this again, and starting the game
     * never waits on it succeeding. Returns true when the folder now
     * matches the choice.
     */
    fun sync(context: Context, prefs: Prefs): Boolean {
        val mods = modsDirectory(prefs.gameDirectory) ?: return false
        return try {
            if (prefs.appLanguage.gameTextPackOn(systemLanguage())) place(context, mods) else remove(mods)
        } catch (t: Throwable) {
            Log.w(TAG, "game text pack not settled in $mods: ${t.message}")
            false
        }
    }

    /**
     * The phone's own language code, from the system configuration --
     * deliberately not from any context of this app, whose resources a
     * chosen language may already have wrapped. "" when it cannot be read,
     * which counts as "not Indonesian" for the pack.
     */
    fun systemLanguage(): String = try {
        val locales = android.content.res.Resources.getSystem().configuration.locales
        if (locales.isEmpty) "" else locales[0].language
    } catch (_: Throwable) {
        ""
    }

    private fun place(context: Context, mods: File): Boolean {
        if (isSettled(mods)) return true
        if (!mods.isDirectory && !mods.mkdirs() && !mods.isDirectory) {
            Log.w(TAG, "cannot create the mods folder $mods")
            return false
        }
        var ours = true
        for (pack in FILES) {
            val target = File(mods, pack.name)
            when (decide(true, classify(pack, target))) {
                Act.PLACE, Act.REPLACE -> if (!copyAsset(context, pack, target)) {
                    Log.w(TAG, "could not place ${pack.name} in $mods")
                    ours = false
                }
                Act.KEEP -> Unit
                Act.SKIP -> {
                    Log.i(TAG, "leaving $target alone: it is not the bundled pack")
                    ours = false
                }
                Act.REMOVE, Act.LEAVE -> Unit // not reachable with the setting on
            }
        }
        // The stamp is only written once both files are verified ours, so
        // the size-only fast path above can never wave a foreign file past.
        if (ours) writeStamp(mods)
        return ours
    }

    private fun remove(mods: File): Boolean {
        if (!mods.isDirectory) return true
        var settled = true
        var oursLeft = false
        for (pack in FILES) {
            val target = File(mods, pack.name)
            val placed = classify(pack, target)
            when (decide(false, placed)) {
                Act.REMOVE -> if (!target.delete() && target.exists()) {
                    Log.w(TAG, "could not remove $target")
                    settled = false
                    oursLeft = true
                }
                Act.LEAVE -> if (placed == Placed.FOREIGN) {
                    Log.i(TAG, "leaving $target alone: it is not the bundled pack")
                }
                Act.PLACE, Act.KEEP, Act.REPLACE, Act.SKIP -> Unit // the setting is off: nothing is placed
            }
        }
        // Our stamp goes with our files; a foreign file keeps the folder,
        // never the stamp.
        if (!oursLeft) File(mods, STAMP_NAME).delete()
        return settled
    }

    /** Settled = this pack's stamp, and both files present at the pack's sizes. */
    private fun isSettled(mods: File): Boolean {
        val stamp = File(mods, STAMP_NAME)
        val version = try {
            if (stamp.isFile) stamp.readText().trim().toIntOrNull() else null
        } catch (_: Throwable) {
            null
        }
        if (version != PACK_VERSION) return false
        return FILES.all { pack ->
            val file = File(mods, pack.name)
            file.isFile && file.length() == pack.size
        }
    }

    private fun classify(pack: PackFile, target: File): Placed {
        if (!target.isFile) return Placed.ABSENT
        val hash = GameFolder.sha256(target)
        return when {
            hash == pack.sha256 -> Placed.CURRENT
            PREVIOUS_SHA256[pack.name]?.contains(hash) == true -> Placed.PREVIOUS
            else -> Placed.FOREIGN
        }
    }

    /** Copies through a scratch name, so a run stopped mid-copy never leaves a short file for the game to read. */
    private fun copyAsset(context: Context, pack: PackFile, target: File): Boolean {
        val scratch = File(target.parentFile, pack.name + ".tmp")
        try {
            context.assets.open("$ASSET_DIR/${pack.name}").use { input ->
                scratch.outputStream().use { output -> input.copyTo(output) }
            }
            if (scratch.length() != pack.size || GameFolder.sha256(scratch) != pack.sha256) {
                scratch.delete()
                return false
            }
            if (scratch.renameTo(target)) return true
            // No rename across whatever this folder is: fall back to writing
            // the target directly, from the verified scratch copy.
            scratch.inputStream().use { input ->
                target.outputStream().use { output -> input.copyTo(output) }
            }
            scratch.delete()
            return target.length() == pack.size
        } catch (_: Throwable) {
            scratch.delete()
            return false
        }
    }

    private fun writeStamp(mods: File) {
        try {
            File(mods, STAMP_NAME).writeText("$PACK_VERSION\n")
        } catch (_: Throwable) {
            // No stamp: the next start just re-checks the hashes. Harmless.
        }
    }
}
