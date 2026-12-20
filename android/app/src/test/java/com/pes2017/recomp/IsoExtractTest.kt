package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/** Extracting the ISO beside itself, and when the image may be deleted. */
class IsoExtractTest {

    @Test
    fun extractLandsBesideTheImage() {
        val iso = File("/storage/emulated/0/Download/PES/PES 2018.iso")
        val target = IsoExtract.targetFor(iso)
        assertEquals("/storage/emulated/0/Download/PES/PES 2018", target.path)
        // Same parent either way: saves, DLC, patches and logs stay put.
        assertEquals(iso.parentFile, target.parentFile)
    }

    @Test
    fun oddNamesStillGetAFolder() {
        assertEquals("game", IsoExtract.targetFor(File("/x/.iso")).name)
        assertEquals("PES2018", IsoExtract.targetFor(File("/x/PES2018.ISO")).name)
        assertTrue(IsoExtract.isIsoName("a.IsO"))
        assertFalse(IsoExtract.isIsoName("a.iso.part"))
    }

    @Test
    fun deleteNeedsChoiceSuccessAndVerification() {
        val iso = File("/x/PES/PES 2018.iso")
        val target = IsoExtract.targetFor(iso)
        assertTrue(IsoExtract.shouldDelete(true, true, true, iso, target))
        assertFalse(IsoExtract.shouldDelete(false, true, true, iso, target))
        assertFalse(IsoExtract.shouldDelete(true, false, true, iso, target))
        assertFalse(IsoExtract.shouldDelete(true, true, false, iso, target))
    }

    @Test
    fun deleteNeverTouchesTheExtract() {
        val target = File("/x/PES/game")
        assertFalse(IsoExtract.shouldDelete(true, true, true, File("/x/PES/game/disc.iso"), target))
        assertFalse(IsoExtract.shouldDelete(true, true, true, target, target))
    }

    @Test
    fun spaceBackIsHonest() {
        val iso = 8_738_846_720L
        assertEquals(iso - IsoExtract.ESTIMATED_BYTES, IsoExtract.spaceBack(iso))
        assertEquals(0L, IsoExtract.spaceBack(1024L))
    }
}
