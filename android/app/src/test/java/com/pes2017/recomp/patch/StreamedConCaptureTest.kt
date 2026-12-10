package com.pes2017.recomp.patch

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertNull
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.File

/**
 * The streamed capture that names a component in a CON too large to
 * spool: exact table ranges at the component's end, consecutive or
 * chained forward, and an honest null when the chain jumps back to
 * a block already past.
 */
class StreamedConCaptureTest {

    @get:Rule
    val folder = TemporaryFolder()

    /** Component bytes whose every block names its logical index. */
    private fun payload(blocks: Int): ByteArray {
        val data = ByteArray(blocks * 0x1000)
        for (block in 0 until blocks) {
            for (i in 0 until 0x1000) {
                data[block * 0x1000 + i] = ((block + i) and 0xFF).toByte()
            }
        }
        return data
    }

    private fun capture(
        con: File,
        ranges: List<LongRange>,
    ): List<ByteArray>? {
        val bytes = con.readBytes()
        val prefix = StfsPrefix.parse(bytes.copyOf(minOf(bytes.size, 0x20000)))
        val inner = prefix.entries.first { !it.directory }
        val headSize = minOf(bytes.size, 0x20000)
        return StreamedConCapture.capture(
            prefix.layout,
            prefix.header.allocatedBlocks,
            bytes.size.toLong(),
            inner,
            ranges,
            bytes.copyOf(headSize),
            ByteArrayInputStream(bytes, headSize, bytes.size - headSize),
        )
    }

    @Test
    fun consecutiveEndRangeIsCaptured() {
        val data = payload(300)
        val con = SyntheticStfs.build(
            File(folder.root, "con"),
            specs = listOf(SyntheticStfs.Spec("01-TEST.cpk", data)),
        )
        val range = (data.size - 5000L) until data.size.toLong()
        val captured = capture(con, listOf(range))
        assertArrayEquals(
            data.copyOfRange(range.first.toInt(), data.size),
            captured!![0],
        )
    }

    @Test
    fun chainedForwardAcrossGroupsIsCaptured() {
        val data = payload(300)
        // Forward chain with gaps, crossing the 0xAA group boundary:
        // the tail blocks sit wherever the chain put them, not at
        // the entry's tail.
        val chain = (0 until 300).map { 1 + it * 2 }
        val con = SyntheticStfs.build(
            File(folder.root, "con"),
            specs = listOf(
                SyntheticStfs.Spec(
                    "01-TEST.cpk", data,
                    consecutive = false, chain = chain,
                ),
            ),
        )
        val range = (data.size - 9000L) until data.size.toLong()
        val captured = capture(con, listOf(range))
        assertArrayEquals(
            data.copyOfRange(range.first.toInt(), data.size),
            captured!![0],
        )
    }

    @Test
    fun backwardJumpIsHonestlyNull() {
        val data = payload(100)
        // The chain visits block 90, then jumps back to block 2 for
        // the wanted range: that block streamed past long before its
        // logical place was learned, so capture must refuse rather
        // than return wrong bytes.
        val chain = listOf(1, 90) + (2..89).toList() + (91..100).toList()
        val con = SyntheticStfs.build(
            File(folder.root, "con"),
            specs = listOf(
                SyntheticStfs.Spec(
                    "01-TEST.cpk", data,
                    consecutive = false, chain = chain,
                ),
            ),
        )
        val range = (2L * 0x1000) until (3L * 0x1000)
        assertNull(capture(con, listOf(range)))
    }

    @Test
    fun stoppedCaptureReturnsNullInsteadOfReadingThrough() {
        val data = payload(100)
        val con = SyntheticStfs.build(
            File(folder.root, "con-stop"),
            specs = listOf(SyntheticStfs.Spec("01-TEST.cpk", data)),
        )
        val bytes = con.readBytes()
        val prefix = StfsPrefix.parse(bytes.copyOf(minOf(bytes.size, 0x20000)))
        val inner = prefix.entries.first { !it.directory }
        val headSize = minOf(bytes.size, 0x20000)
        val range = (99L * 0x1000) until (100L * 0x1000)
        assertNull(
            StreamedConCapture.capture(
                prefix.layout,
                prefix.header.allocatedBlocks,
                bytes.size.toLong(),
                inner,
                listOf(range),
                bytes.copyOf(headSize),
                ByteArrayInputStream(bytes, headSize, bytes.size - headSize),
                shouldContinue = { false },
            ),
        )
    }
}
