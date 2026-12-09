package com.pes2017.recomp.patch

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.security.MessageDigest
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class StfsPackageTest {

    @Rule
    @JvmField
    val temp = TemporaryFolder()

    @Test
    fun persistentConsecutiveReadsExactSize() {
        val data = pattern(5000)
        val file = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            specs = listOf(SyntheticStfs.Spec("a.bin", data)),
        )
        StfsPackage.open(file).use { pkg ->
            assertEquals(StfsLayout.PERSISTENT, pkg.layout)
            assertEquals(0x4A3007D3L, pkg.titleId)
            assertEquals("Synthetic", pkg.displayName)
            val entry = pkg.findNamed("a.bin")
            assertNotNull(entry)
            val sink = ByteArrayOutputStream()
            val read = pkg.readEntry(entry!!, sink)
            assertEquals(5000L, read.bytes)
            assertEquals(data.size.toLong(), sink.size().toLong())
            assertArrayEquals(data, sink.toByteArray())
            assertEquals(sha1Hex(data), read.sha1)
            assertArrayEquals(data.copyOfRange(0, 100), pkg.readPrefix(entry, 100))
        }
    }

    @Test
    fun persistentChainedReadsAcrossGroupBoundary() {
        val chain = (5..169).toList() + (205 downTo 171).toList()
        val data = pattern(chain.size * 0x1000 - 123)
        val file = SyntheticStfs.build(
            temp.newFile("chained-con"),
            specs = listOf(
                SyntheticStfs.Spec(
                    name = "chain.bin",
                    data = data,
                    consecutive = false,
                    chain = chain,
                ),
            ),
        )
        StfsPackage.open(file).use { pkg ->
            val entry = pkg.findNamed("chain.bin")!!
            assertFalse(entry.consecutive)
            assertEquals(200, entry.blocks)
            val sink = ByteArrayOutputStream()
            val read = pkg.readEntry(entry, sink)
            assertEquals(data.size.toLong(), read.bytes)
            assertEquals(200, read.blocks)
            assertArrayEquals(data, sink.toByteArray())
            assertArrayEquals(data.copyOfRange(0, 5000), pkg.readPrefix(entry, 5000))
        }
    }

    @Test
    fun saveConsecutiveReadsDataBin() {
        val file = SyntheticStfs.saveCon(temp.newFile("EDIT00000000"))
        StfsPackage.open(file).use { pkg ->
            assertEquals(StfsLayout.SAVE, pkg.layout)
            val dataBin = pkg.findNamed("data.bin")!!
            val sink = ByteArrayOutputStream()
            val read = pkg.readEntry(dataBin, sink)
            assertEquals(dataBin.size, read.bytes)
            assertEquals(96L, read.bytes)
            val payload = SavePayloadParser.parse(sink.toByteArray(), read.bytes)
            assertEquals(14, payload.version)
            assertEquals(80, payload.headerSize)
            assertEquals(10_502, payload.players)
            assertEquals(401, payload.teams)
            assertEquals(16L, payload.payloadSize)
        }
    }

    @Test
    fun saveChainedReadsAcrossGroupBoundary() {
        val chain = (5..169).toList() + (205 downTo 171).toList()
        val data = pattern(chain.size * 0x1000 - 123)
        val file = SyntheticStfs.build(
            temp.newFile("chained-save"),
            layout = StfsLayout.SAVE,
            specs = listOf(
                SyntheticStfs.Spec(
                    name = "data.bin",
                    data = data,
                    consecutive = false,
                    chain = chain,
                ),
            ),
        )
        StfsPackage.open(file).use { pkg ->
            assertEquals(StfsLayout.SAVE, pkg.layout)
            val entry = pkg.findNamed("data.bin")!!
            val sink = ByteArrayOutputStream()
            val read = pkg.readEntry(entry, sink)
            assertEquals(data.size.toLong(), read.bytes)
            assertArrayEquals(data, sink.toByteArray())
        }
    }

    @Test
    fun sha1MismatchIsRejected() {
        val data = pattern(9000)
        val file = SyntheticStfs.build(
            temp.newFile("corrupt-con"),
            specs = listOf(SyntheticStfs.Spec("a.bin", data)),
        )
        RandomAccessFile(file, "rw").use { raf ->
            raf.seek(StfsLayout.PERSISTENT.offset(1) + 5)
            raf.write(byteArrayOf(0))
        }
        StfsPackage.open(file).use { pkg ->
            val entry = pkg.findNamed("a.bin")!!
            try {
                pkg.readEntry(entry, ByteArrayOutputStream())
                fail("expected a SHA-1 mismatch")
            } catch (e: StfsException) {
                assertEquals(StfsErrorKind.HASH_MISMATCH, e.kind)
                assertTrue(e.message.orEmpty().contains("SHA-1 mismatch"))
            }
        }
    }

    @Test
    fun unknownHeaderIsRejected() {
        val file = temp.newFile("unknown-header")
        val bytes = ByteArray(0x4000)
        "CON ".toByteArray(Charsets.ISO_8859_1).copyInto(bytes, 0)
        ByteBuffer.wrap(bytes).putInt(0x340, 0x1234)
        file.writeBytes(bytes)
        try {
            StfsPackage.open(file)
            fail("expected an unknown-layout failure")
        } catch (e: StfsException) {
            assertEquals(StfsErrorKind.UNKNOWN_LAYOUT, e.kind)
            assertTrue(e.message.orEmpty().contains("unknown STFS hash layout"))
        }
    }

    @Test
    fun saveOffsetsCrossSupergroupBoundary() {
        // The SAVE level-1 term is the verified PERSISTENT term with every
        // table doubled, so its table count tracks PERSISTENT at any block.
        for (block in listOf(
            0, 1, STFS_PER_TABLE, STFS_PER_LEVEL1 - 1, STFS_PER_LEVEL1,
            STFS_PER_LEVEL1 + 1, 2 * STFS_PER_LEVEL1, 86_405,
        )) {
            assertEquals(
                2 * StfsLayout.PERSISTENT.tablesBefore(block),
                StfsLayout.SAVE.tablesBefore(block),
            )
        }
        // First block of supergroup 1: 342 level-0 tables and 4 level-1
        // tables (primary + backup each) sit before it.
        assertEquals(119_840_768L, StfsLayout.SAVE.offset(STFS_PER_LEVEL1))
    }

    @Test
    fun largeSavePackageReadsAcrossSupergroupBoundary() {
        // 86,406 allocated blocks is the size of the dt80 DLC package the
        // old 0x70E4 guard rejected at scan time.
        val dataBlocks = 86_405
        val file = SyntheticStfs.buildLargeSave(temp.newFile("large-save"), dataBlocks)
        StfsPackage.open(file).use { pkg ->
            assertEquals(StfsLayout.SAVE, pkg.layout)
            assertEquals((dataBlocks + 1).toLong(), pkg.header.allocatedBlocks)
            val entry = pkg.findNamed("payload.bin")!!
            assertEquals(dataBlocks, entry.blocks)
            // verify() checks every block against its level-0 SHA-1, so a
            // wrong supergroup term fails here instead of reading garbage.
            val read = pkg.verify(entry)
            assertEquals(entry.size, read.bytes)
            assertEquals(dataBlocks, read.blocks)
            assertEquals(largeSaveSha1(dataBlocks), read.sha1)
            assertArrayEquals(
                SyntheticStfs.largeBlockBytes(1).copyOfRange(0, 100),
                pkg.readPrefix(entry, 100),
            )
        }
    }

    private fun largeSaveSha1(dataBlocks: Int): String {
        val digest = MessageDigest.getInstance("SHA-1")
        for (block in 1..dataBlocks) {
            digest.update(SyntheticStfs.largeBlockBytes(block))
        }
        return digest.digest().toHex()
    }

    @Test
    fun truncatedPackageIsRejected() {
        val file = SyntheticStfs.build(
            temp.newFile("truncated-con"),
            specs = listOf(SyntheticStfs.Spec("a.bin", pattern(5000))),
        )
        RandomAccessFile(file, "rw").use { it.setLength(0xC800) }
        try {
            StfsPackage.open(file)
            fail("expected a truncated-package failure")
        } catch (e: StfsException) {
            assertEquals(StfsErrorKind.TRUNCATED, e.kind)
        }
    }

    @Test
    fun savePayloadValidation() {
        val good = SyntheticStfs.saveDataBin(14)
        val payload = SavePayloadParser.parse(good, 96)
        assertEquals(10_502, payload.players)
        assertEquals(401, payload.teams)
        assertEquals(401, payload.field0x14)
        assertEquals(54, payload.kindByte)

        val v16 = SavePayloadParser.parse(SyntheticStfs.saveDataBin(16), 96)
        assertEquals(16, v16.version)
        assertEquals(67, v16.kindByte)

        val base = SavePayloadParser.parse(SyntheticStfs.saveDataBin(14, teams = 300), 96)
        assertEquals(300, base.teams)
        assertEquals(300, base.field0x14)

        val king = SavePayloadParser.parse(SyntheticStfs.saveDataBin(14, teams = 700), 96)
        assertEquals(700, king.teams)
        assertEquals(700, king.field0x14)

        val gemboxData = SyntheticStfs.saveDataBin(14, teams = 740)
        val gembox = SavePayloadParser.parse(gemboxData, 96)
        assertEquals(740, gembox.teams)
        assertEquals(740, gembox.field0x14)

        expectMalformed(SyntheticStfs.saveDataBin(15))

        val wrongPlayers = good.copyOf()
        ByteBuffer.wrap(wrongPlayers).putInt(0x0C, 1)
        expectMalformed(wrongPlayers)

        val belowRange = gemboxData.copyOf()
        ByteBuffer.wrap(belowRange).putInt(0x10, 299)
        ByteBuffer.wrap(belowRange).putInt(0x14, 299)
        expectMalformed(belowRange)

        val aboveRange = gemboxData.copyOf()
        ByteBuffer.wrap(aboveRange).putInt(0x10, 741)
        ByteBuffer.wrap(aboveRange).putInt(0x14, 741)
        expectMalformed(aboveRange)

        val mismatchedField = gemboxData.copyOf()
        ByteBuffer.wrap(mismatchedField).putInt(0x14, 739)
        try {
            SavePayloadParser.parse(mismatchedField, 96)
            fail("expected a 0x14 count mismatch")
        } catch (e: StfsException) {
            assertEquals(StfsErrorKind.MALFORMED, e.kind)
            assertTrue(e.message.orEmpty().contains("0x14"))
        }

        try {
            SavePayloadParser.parse(good, 97)
            fail("expected a payload-size failure")
        } catch (e: StfsException) {
            assertEquals(StfsErrorKind.MALFORMED, e.kind)
        }
    }

    private fun expectMalformed(data: ByteArray) {
        try {
            SavePayloadParser.parse(data, 96)
            fail("expected a save payload failure")
        } catch (e: StfsException) {
            assertEquals(StfsErrorKind.MALFORMED, e.kind)
        }
    }

    private fun pattern(size: Int): ByteArray =
        ByteArray(size) { index -> ((index * 37 + 11) and 0xFF).toByte() }

    private fun sha1Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-1").digest(bytes).toHex()
}
