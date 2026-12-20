package com.pes2017.recomp

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * The ARMv8.2 gate's two sources, fed fixtures instead of a phone: the
 * kernel's HWCAP mask out of /proc/self/auxv, and the /proc/cpuinfo parse
 * that stays as its fallback. The big.LITTLE case is the one the mask
 * exists for -- the first Features line can be a little core's, and a gate
 * that reads it turns away phones whose big cores carry every feature.
 */
class CpuFeatureTest {

    // The arm64 bits of the three gated features, plus a few neighbours.
    private val atomics = 1L shl 8
    private val fphp = 1L shl 9
    private val asimddp = 1L shl 20
    private val fullMask = 0xffL or atomics or fphp or asimddp or (1L shl 12)

    private fun auxv(vararg entries: Pair<Long, Long>): ByteArray {
        val buffer = ByteBuffer.allocate(entries.size * 16).order(ByteOrder.LITTLE_ENDIAN)
        val words = buffer.asLongBuffer()
        entries.forEach { words.put(it.first).put(it.second) }
        return buffer.array()
    }

    @Test
    fun aFullMaskParsesAndPasses() {
        // AT_HWCAP2 first, the mask second: the scan walks pairs to find it.
        val bytes = auxv(17L to 0L, 16L to fullMask, 0L to 0L)
        assertEquals(fullMask, auxvHwcap(bytes))
        assertNull(missingFromHwcap(fullMask))
    }

    @Test
    fun eachMissingBitNamesItsFeature() {
        assertEquals("LSE atomics", missingFromHwcap(fullMask and atomics.inv()))
        assertEquals("dot product", missingFromHwcap(fullMask and asimddp.inv()))
        assertEquals("half-precision FP", missingFromHwcap(fullMask and fphp.inv()))
        // The order is the gate's: atomics is reported before dot product.
        assertEquals("LSE atomics", missingFromHwcap(fullMask and atomics.inv() and asimddp.inv()))
    }

    @Test
    fun anAuxvWithoutTheMaskFallsBack() {
        assertNull(auxvHwcap(auxv(17L to 0xffffffffL, 0L to 0L)))
        assertNull(auxvHwcap(ByteArray(0)))
        assertNull(auxvHwcap(ByteArray(7)))   // not even one pair: no crash, no mask
    }

    @Test
    fun cpuinfoReadsOnlyTheFirstFeaturesLine() {
        // A little core first (no ARMv8.2 tokens), a big core after it with
        // all three: the parse still reports the little core's lack. This is
        // the flaw the auxv mask leads over; the parse is only the fallback
        // for a mask that cannot be read.
        val bigLittle = listOf(
            "processor\t: 0",
            "Features\t: fp asimd evtstrm aes pmull sha1 sha2 crc32",
            "processor\t: 4",
            "Features\t: fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp asimddp",
        )
        assertEquals("LSE atomics", missingFromCpuinfo(bigLittle))
    }

    @Test
    fun cpuinfoCompleteAndAbsent() {
        assertNull(missingFromCpuinfo(listOf("Features : fp asimd atomics fphp asimddp")))
        assertEquals("half-precision FP", missingFromCpuinfo(listOf("Features : fp asimd atomics asimddp")))
        // No Features line is "unknown", not "missing": the gate stays open.
        assertNull(missingFromCpuinfo(listOf("processor : 0", "model name : ARMv8")))
        assertNull(missingFromCpuinfo(emptyList()))
    }
}
