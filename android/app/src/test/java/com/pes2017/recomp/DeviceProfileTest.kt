package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The tier presets: what a phone starts from, and the Mali saver bundle. */
class DeviceProfileTest {

    /** Every Mali tier starts from the saver bundle, whatever its tier. */
    @Test
    fun everyMaliTierStartsFromTheSaverBundle() {
        for (tier in DeviceProfile.Tier.values()) {
            val p = DeviceProfile.preset(tier, mali = true)
            assertEquals("$tier scene", 60, p.sceneScalePercent)
            assertTrue("$tier heat", p.heatScale)
            assertTrue("$tier load", p.loadScale)
            assertTrue("$tier prewarm", p.prewarmAllShaders)
            assertFalse("$tier msaa", p.multisampling)
        }
    }

    /** The tiers' own differences survive the bundle: only Mali Medium trades its frame target. */
    @Test
    fun maliTierDifferencesSurviveTheBundle() {
        val high = DeviceProfile.preset(DeviceProfile.Tier.HIGH, mali = true)
        assertEquals(60, high.fpsLimit)
        assertFalse(high.frameGeneration)
        assertFalse(high.fsr)

        val medium = DeviceProfile.preset(DeviceProfile.Tier.MEDIUM, mali = true)
        assertEquals(30, medium.fpsLimit)
        assertTrue(medium.frameGeneration)
        assertTrue(medium.fsr)

        val low = DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true)
        assertEquals(30, low.fpsLimit)
        assertFalse(low.frameGeneration)
        assertTrue(low.fsr)
    }

    /** Off Mali nothing moved: the three base presets are what they always were, prewarm included. */
    @Test
    fun nonMaliPresetsAreUnchanged() {
        assertEquals(
            DeviceProfile.Preset(75, multisampling = true, fsr = false, fpsLimit = 60, frameGeneration = false, lowMemory = false, heatScale = true, loadScale = false, prewarmAllShaders = false),
            DeviceProfile.preset(DeviceProfile.Tier.HIGH),
        )
        assertEquals(
            DeviceProfile.Preset(75, multisampling = true, fsr = true, fpsLimit = 60, frameGeneration = false, lowMemory = false, heatScale = true, loadScale = false, prewarmAllShaders = false),
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM),
        )
        assertEquals(
            DeviceProfile.Preset(60, multisampling = false, fsr = true, fpsLimit = 30, frameGeneration = false, lowMemory = false, heatScale = true, loadScale = true, prewarmAllShaders = false),
            DeviceProfile.preset(DeviceProfile.Tier.LOW),
        )
    }
}
