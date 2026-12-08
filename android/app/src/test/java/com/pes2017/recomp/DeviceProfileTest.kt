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
        // The scene is lowered per tier: High keeps a step over Medium.
        val scenes = mapOf(
            DeviceProfile.Tier.LOW to 60,
            DeviceProfile.Tier.MEDIUM to 60,
            DeviceProfile.Tier.HIGH to 70,
        )
        for (tier in DeviceProfile.Tier.values()) {
            val p = DeviceProfile.preset(tier, mali = true)
            assertEquals("$tier scene", scenes.getValue(tier), p.sceneScalePercent)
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
        assertTrue(low.frameGeneration)
        assertTrue(low.fsr)
    }

    /** Low is Potato one step up, on every GPU: same helpers, scene 60% over the 50% floor. */
    @Test
    fun lowSitsOneStepAbovePotato() {
        val potato = DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO)
        assertEquals(50, potato.sceneScalePercent)
        assertEquals(CrowdMode.OFF, potato.crowd)
        assertFalse(potato.multisampling)
        assertTrue(potato.fsr)
        assertEquals(30, potato.fpsLimit)
        assertTrue(potato.frameGeneration)
        assertTrue(potato.lowMemory)
        assertTrue(potato.heatScale)
        assertTrue(potato.loadScale)
        assertTrue(potato.prewarmAllShaders)

        for (mali in listOf(false, true)) {
            val low = DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = mali)
            assertEquals(potato.copy(sceneScalePercent = 60), low)
        }
    }

    /** The scene ladder: 50, 60, 75, 85, 100 — each preset a clear step up. */
    @Test
    fun sceneLadderStepsUp() {
        assertEquals(50, DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO).sceneScalePercent)
        assertEquals(60, DeviceProfile.preset(DeviceProfile.Tier.LOW).sceneScalePercent)
        assertEquals(75, DeviceProfile.preset(DeviceProfile.Tier.MEDIUM).sceneScalePercent)
        assertEquals(85, DeviceProfile.preset(DeviceProfile.Tier.HIGH).sceneScalePercent)
        assertEquals(100, DeviceProfile.extremePreset(DeviceProfile.PRESET_MAXED).sceneScalePercent)
    }

    /** The crowd ladder: off at the bottom, reduced in Medium, full at the top, on every GPU. */
    @Test
    fun crowdStepsWithThePreset() {
        assertEquals(CrowdMode.OFF, DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO).crowd)
        assertEquals(CrowdMode.FULL, DeviceProfile.extremePreset(DeviceProfile.PRESET_MAXED).crowd)
        for (mali in listOf(false, true)) {
            assertEquals(CrowdMode.OFF, DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = mali).crowd)
            assertEquals(CrowdMode.REDUCED, DeviceProfile.preset(DeviceProfile.Tier.MEDIUM, mali = mali).crowd)
            assertEquals(CrowdMode.FULL, DeviceProfile.preset(DeviceProfile.Tier.HIGH, mali = mali).crowd)
        }
    }

    /** Off Mali, the tiers keep their own settings; Low carries the saver bundle. */
    @Test
    fun nonMaliPresetsAreUnchanged() {
        assertEquals(
            DeviceProfile.Preset(85, multisampling = true, fsr = false, fpsLimit = 60, frameGeneration = false, lowMemory = false, heatScale = true, loadScale = false, prewarmAllShaders = false),
            DeviceProfile.preset(DeviceProfile.Tier.HIGH),
        )
        assertEquals(
            DeviceProfile.Preset(75, crowd = CrowdMode.REDUCED, multisampling = true, fsr = true, fpsLimit = 60, frameGeneration = false, lowMemory = false, heatScale = true, loadScale = false, prewarmAllShaders = false),
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM),
        )
        assertEquals(
            DeviceProfile.Preset(60, crowd = CrowdMode.OFF, multisampling = false, fsr = true, fpsLimit = 30, frameGeneration = true, lowMemory = true, heatScale = true, loadScale = true, prewarmAllShaders = true, gpuDynRes = true, dynResQuality = true, adaptiveSharpen = true),
            DeviceProfile.preset(DeviceProfile.Tier.LOW),
        )
    }

    /**
     * The weakest bundles carry the quality switches; the rest have no
     * opinion, so a player's own Testing choices stand there.
     */
    @Test
    fun weakestPresetsCarryTheQualitySwitches() {
        val weakest = listOf(
            DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO),
            DeviceProfile.preset(DeviceProfile.Tier.LOW),
            DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true),
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM, mali = true),
        )
        for (p in weakest) {
            assertEquals(true, p.gpuDynRes)
            assertEquals(true, p.dynResQuality)
            assertEquals(true, p.adaptiveSharpen)
            // The scene is not cut for them: Potato's 50% is the floor.
            assertTrue(p.sceneScalePercent >= 50)
        }
        val rest = listOf(
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM),
            DeviceProfile.preset(DeviceProfile.Tier.HIGH),
            DeviceProfile.preset(DeviceProfile.Tier.HIGH, mali = true),
            DeviceProfile.extremePreset(DeviceProfile.PRESET_MAXED),
        )
        for (p in rest) {
            assertEquals(null, p.gpuDynRes)
            assertEquals(null, p.dynResQuality)
            assertEquals(null, p.adaptiveSharpen)
        }
    }
}
