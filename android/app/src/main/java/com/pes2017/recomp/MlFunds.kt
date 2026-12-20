package com.pes2017.recomp

import java.io.File

/**
 * Master League budgets inside an ML save's data.bin.
 *
 * The two budgets are big-endian u32 counts of $100: the transfer budget at
 * [TRANSFER_OFFSET] and the season's salary cap sixteen bytes later. The
 * game shows them in the player's currency (at 0.7 the $3,327,200 /
 * $7,077,500 in a sampled save read as the £2,329,040 / £4,954,250 on its
 * finance screen, which is how the fields were pinned down). The salary
 * figure is the cap: what the finance screen calls the remaining salary
 * budget is the cap minus the squad's wages.
 *
 * A block is only trusted when its surroundings match the shape every
 * sampled save has: the same small value twice just before it, and zeroes
 * in the unused words around the two budgets. The known offset is tried
 * first; a scan is only a fallback and only when it finds exactly one
 * candidate, so a save whose layout moved is refused rather than guessed
 * at. Nothing else in the file is touched.
 */
object MlFunds {

    const val TRANSFER_OFFSET = 0xA3E46C
    private const val SALARY_GAP = 16
    private const val BLOCK_BYTES = 48
    private const val HEADER_BYTES = 0x50

    /** The most either budget may be set to, in dollars. */
    const val MAX_DOLLARS = 999_999_900L
    private const val MAX_UNITS = 21_474_836L

    data class Budgets(val transferDollars: Long, val salaryCapDollars: Long)

    data class Slot(val name: String, val dataBin: File, val budgets: Budgets, val lastModified: Long)

    /** The ML slots under [saves] whose budget block reads cleanly, newest first. */
    fun slots(saves: File): List<Slot> =
        saves.listFiles()
            ?.filter { it.isDirectory && ML_SLOT.matches(it.name) }
            ?.mapNotNull { dir ->
                val dataBin = File(dir, "data.bin")
                val budgets = try {
                    if (dataBin.isFile) read(dataBin.readBytes()) else null
                } catch (_: Throwable) {
                    null
                }
                budgets?.let { Slot(dir.name, dataBin, it, dataBin.lastModified()) }
            }
            ?.sortedByDescending { it.lastModified }
            ?: emptyList()

    private val ML_SLOT = Regex("ML\\d{8}")

    /** The budgets in [data], or null when no block can be trusted. */
    fun read(data: ByteArray): Budgets? {
        val offset = locate(data) ?: return null
        return Budgets(u32(data, offset) * 100, u32(data, offset + SALARY_GAP) * 100)
    }

    /**
     * Writes both budgets into [data] in place. Dollars are rounded down to
     * a whole $100, the save's own unit. Returns false, changing nothing,
     * when the block cannot be trusted or a value is out of range.
     */
    fun write(data: ByteArray, transferDollars: Long, salaryCapDollars: Long): Boolean {
        if (transferDollars !in 0..MAX_DOLLARS || salaryCapDollars !in 0..MAX_DOLLARS) {
            return false
        }
        val offset = locate(data) ?: return false
        put32(data, offset, transferDollars / 100)
        put32(data, offset + SALARY_GAP, salaryCapDollars / 100)
        return true
    }

    private fun locate(data: ByteArray): Int? {
        if (trusted(data, TRANSFER_OFFSET)) return TRANSFER_OFFSET
        var found: Int? = null
        var offset = HEADER_BYTES + 8
        while (offset + BLOCK_BYTES <= data.size) {
            if (trusted(data, offset)) {
                if (found != null) return null // two candidates: refuse to guess
                found = offset
            }
            offset += 4
        }
        return found
    }

    private fun trusted(data: ByteArray, offset: Int): Boolean {
        if (offset - 8 < HEADER_BYTES || offset + BLOCK_BYTES > data.size) return false
        val before = u32(data, offset - 8)
        if (before != u32(data, offset - 4) || before !in 1..4000) return false
        for (gap in intArrayOf(4, 8, 12, 20, 24, 28)) {
            if (u32(data, offset + gap) != 0L) return false
        }
        val transfer = u32(data, offset)
        val salary = u32(data, offset + SALARY_GAP)
        return transfer <= MAX_UNITS && salary <= MAX_UNITS && (transfer > 0 || salary > 0)
    }

    private fun u32(data: ByteArray, offset: Int): Long =
        ((data[offset].toLong() and 0xFF) shl 24) or
            ((data[offset + 1].toLong() and 0xFF) shl 16) or
            ((data[offset + 2].toLong() and 0xFF) shl 8) or
            (data[offset + 3].toLong() and 0xFF)

    private fun put32(data: ByteArray, offset: Int, value: Long) {
        data[offset] = (value ushr 24).toByte()
        data[offset + 1] = (value ushr 16).toByte()
        data[offset + 2] = (value ushr 8).toByte()
        data[offset + 3] = value.toByte()
    }
}
