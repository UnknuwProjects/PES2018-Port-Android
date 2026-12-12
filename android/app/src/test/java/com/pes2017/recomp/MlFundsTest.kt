package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files

/** The Master League budget block, on synthetic saves shaped like the real ones. */
class MlFundsTest {

    private fun save(offset: Int = MlFunds.TRANSFER_OFFSET, size: Int = offset + 64): ByteArray {
        val data = ByteArray(size)
        put(data, offset - 8, 94)
        put(data, offset - 4, 94)
        put(data, offset, 33_272) // $3,327,200
        put(data, offset + 16, 70_775) // $7,077,500 salary cap
        return data
    }

    private fun put(data: ByteArray, offset: Int, value: Long) {
        data[offset] = (value ushr 24).toByte()
        data[offset + 1] = (value ushr 16).toByte()
        data[offset + 2] = (value ushr 8).toByte()
        data[offset + 3] = value.toByte()
    }

    @Test
    fun readsBothBudgetsAtTheKnownOffset() {
        assertEquals(MlFunds.Budgets(3_327_200, 7_077_500), MlFunds.read(save()))
    }

    @Test
    fun writesOnlyTheTwoBudgetWords() {
        val data = save()
        val before = data.copyOf()
        assertTrue(MlFunds.write(data, 999_999_900, 500_000_050))
        assertEquals(MlFunds.Budgets(999_999_900, 500_000_000), MlFunds.read(data))
        val changed = data.indices.filter { data[it] != before[it] }
        assertTrue(changed.all { it in MlFunds.TRANSFER_OFFSET until MlFunds.TRANSFER_OFFSET + 4 ||
            it in MlFunds.TRANSFER_OFFSET + 16 until MlFunds.TRANSFER_OFFSET + 20 })
    }

    @Test
    fun refusesOutOfRangeAndUntrustedBlocks() {
        val data = save()
        assertFalse(MlFunds.write(data, -100, 0))
        assertFalse(MlFunds.write(data, 0, MlFunds.MAX_DOLLARS + 100))
        assertEquals(MlFunds.Budgets(3_327_200, 7_077_500), MlFunds.read(data))

        val broken = save()
        put(broken, MlFunds.TRANSFER_OFFSET + 4, 1) // an unused word is no longer zero
        assertNull(MlFunds.read(broken))
        assertFalse(MlFunds.write(broken, 1_000_000, 1_000_000))
    }

    @Test
    fun aMovedBlockIsFoundOnlyWhenItIsTheOnlyCandidate() {
        val moved = save(offset = 0x1000, size = 0x2000)
        assertEquals(MlFunds.Budgets(3_327_200, 7_077_500), MlFunds.read(moved))

        val doubled = save(offset = 0x1000, size = 0x4000)
        put(doubled, 0x2000 - 8, 94)
        put(doubled, 0x2000 - 4, 94)
        put(doubled, 0x2000, 10_000)
        put(doubled, 0x2000 + 16, 20_000)
        assertNull(MlFunds.read(doubled))
    }

    @Test
    fun slotsComeNewestFirstWithTheirSaveTimes() {
        val saves = Files.createTempDirectory("ml-slots").toFile()
        try {
            fun slot(name: String, modified: Long) {
                val dir = File(saves, name).apply { mkdirs() }
                val dataBin = File(dir, "data.bin")
                dataBin.writeBytes(save())
                assertTrue(dataBin.setLastModified(modified))
            }
            slot("ML00000000", 1_000_000L)
            slot("ML00000001", 3_000_000L)
            slot("ML00000002", 2_000_000L)
            File(saves, "SYSTEM00000000").mkdirs()
            val slots = MlFunds.slots(saves)
            assertEquals(listOf("ML00000001", "ML00000002", "ML00000000"), slots.map { it.name })
            assertEquals(3_000_000L, slots[0].lastModified)
        } finally {
            saves.deleteRecursively()
        }
    }
}
