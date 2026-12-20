package com.pes2017.recomp

import android.content.Context
import android.util.Log
import java.io.File
import java.util.Base64
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * The Indonesian game text, bundled with the app and laid where the game
 * reads it.
 *
 * The game's own text (menus, Master League, messages) ships translated as
 * two whole CPK files, encrypted in the APK (AES-256-GCM, .cpk.enc assets)
 * and decrypted into the app's private storage, where the runtime's
 * overlay serves them (PES17_TEXT_PACK_DIR, see OpenFileCommon in
 * runtime/kernel/files.cpp). The plaintext never sits in shared storage.
 * The player's own mods folder is still answered first, and their files
 * there are never touched -- a file with either name that is not
 * byte-for-byte the bundled pack is left exactly as found, and the
 * overlay serves theirs instead. Copies an older build placed in shared
 * storage are taken away.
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
    const val PACK_VERSION = 2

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
        val mods = modsDirectory(prefs.gameDirectory)
        val privateDir = File(context.filesDir, ASSET_DIR)
        return try {
            // Plaintext an older build left in shared storage comes away;
            // a foreign file there stays, and still wins over the pack.
            if (mods != null) remove(mods)
            if (prefs.appLanguage.gameTextPackOn(systemLanguage())) {
                val placed = place(context, privateDir)
                NativeBridge.nativeSetOption(
                    "PES17_TEXT_PACK_DIR", if (placed) privateDir.absolutePath else "",
                )
                placed
            } else {
                NativeBridge.nativeSetOption("PES17_TEXT_PACK_DIR", "")
                remove(privateDir)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "game text pack not settled: ${t.message}")
            runCatching { NativeBridge.nativeSetOption("PES17_TEXT_PACK_DIR", "") }
            false
        }
    }

    /**
     * One encrypted pack asset, opened: "PESENC1\0" + 12-byte nonce +
     * AES-256-GCM ciphertext and tag, the file name as associated data so
     * the two assets cannot be swapped. Throws on a wrong key or a
     * tampered asset; the caller treats that as no pack.
     */
    fun decryptPack(data: ByteArray, name: String, key: ByteArray): ByteArray {
        val magic = "PESENC1\u0000".toByteArray(Charsets.US_ASCII)
        require(data.size > magic.size + 12 + 16) { "pack asset too short" }
        require(data.copyOfRange(0, magic.size).contentEquals(magic)) {
            "pack asset has no header"
        }
        val nonce = data.copyOfRange(magic.size, magic.size + 12)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(
            Cipher.DECRYPT_MODE,
            SecretKeySpec(key, "AES"),
            GCMParameterSpec(128, nonce),
        )
        cipher.updateAAD(name.toByteArray(Charsets.US_ASCII))
        return cipher.doFinal(data, magic.size + 12, data.size - magic.size - 12)
    }

    private fun packKey(): ByteArray? = try {
        val encoded = BuildConfig.TEXT_PACK_KEY_B64
        if (encoded.isEmpty()) null
        else Base64.getDecoder().decode(encoded).takeIf { it.size == 32 }
    } catch (_: Throwable) {
        null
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
                Act.PLACE, Act.REPLACE -> if (!decryptAsset(context, pack, target)) {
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

    /**
     * Decrypts through a scratch name, so a run stopped mid-write never
     * leaves a short file for the game to read. The plaintext is verified
     * against the pack hash before it is renamed into place.
     */
    private fun decryptAsset(context: Context, pack: PackFile, target: File): Boolean {
        val key = packKey() ?: return false
        val scratch = File(target.parentFile, pack.name + ".tmp")
        try {
            val encrypted = context.assets.open("$ASSET_DIR/${pack.name}.enc")
                .use { it.readBytes() }
            val plain = decryptPack(encrypted, pack.name, key)
            if (plain.size.toLong() != pack.size) return false
            scratch.outputStream().use { it.write(plain) }
            if (GameFolder.sha256(scratch) != pack.sha256) {
                scratch.delete()
                return false
            }
            if (scratch.renameTo(target)) return true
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
