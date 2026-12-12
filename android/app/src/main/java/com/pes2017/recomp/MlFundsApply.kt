package com.pes2017.recomp

import android.content.Context
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Writing Master League budgets into a save on disk, shared by the
 * launcher's Settings page and the pause panel's cheat overlay so the
 * two doors behave the same: a backup of the saves first, then the
 * edited data.bin swapped in beside the original, so a failure
 * mid-write cannot leave half a save behind.
 *
 * The budgets land in the file, not in a running game: the player
 * loads that save again to use them, and must not save the session
 * already in memory over it first. Both doors say so.
 */
object MlFundsApply {

    /** Throws with a readable reason when the budgets cannot be written. */
    fun apply(context: Context, prefs: Prefs, slot: MlFunds.Slot, transfer: Long, salary: Long) {
        val data = slot.dataBin.readBytes()
        if (!MlFunds.write(data, transfer, salary)) {
            throw IllegalStateException("budget block not recognised")
        }
        applyBytes(context, prefs, slot, data, "data.bin.ml-funds")
    }

    /**
     * The same backup-then-swap for an already-edited save, shared with
     * the squad cheats so every save edit behaves the same way.
     */
    fun applyBytes(
        context: Context,
        prefs: Prefs,
        slot: MlFunds.Slot,
        data: ByteArray,
        stagingName: String,
    ) {
        // A way back first, with the automatic backups.
        val backupDir = SaveBackup.automaticDir(context).apply { mkdirs() }
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
        File(backupDir, "auto-$stamp.zip").outputStream().use { out ->
            SaveBackup.write(SaveBackup.savesDir(context, prefs), out)
        }
        val staging = File(slot.dataBin.parentFile, stagingName)
        staging.writeBytes(data)
        if (!staging.renameTo(slot.dataBin)) {
            staging.delete()
            throw IllegalStateException("could not replace data.bin")
        }
    }
}
