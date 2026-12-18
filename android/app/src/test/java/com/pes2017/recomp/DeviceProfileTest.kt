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
            assertEquals(
                potato.copy(sceneScalePercent = 60, textureBudgetMB = low.textureBudgetMB),
                low,
            )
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
        val high = DeviceProfile.preset(DeviceProfile.Tier.HIGH)
        assertEquals(85, high.sceneScalePercent)
        assertTrue(high.multisampling)
        assertFalse(high.fsr)
        assertEquals(60, high.fpsLimit)
        assertFalse(high.frameGeneration)
        assertFalse(high.lowMemory)
        assertTrue(high.heatScale)
        assertFalse(high.loadScale)
        assertFalse(high.prewarmAllShaders)

        val medium = DeviceProfile.preset(DeviceProfile.Tier.MEDIUM)
        assertEquals(75, medium.sceneScalePercent)
        assertEquals(CrowdMode.REDUCED, medium.crowd)
        assertTrue(medium.multisampling)
        assertTrue(medium.fsr)
        assertEquals(60, medium.fpsLimit)
        assertFalse(medium.frameGeneration)
        assertFalse(medium.prewarmAllShaders)

        val low = DeviceProfile.preset(DeviceProfile.Tier.LOW)
        assertEquals(60, low.sceneScalePercent)
        assertEquals(CrowdMode.OFF, low.crowd)
        assertFalse(low.multisampling)
        assertTrue(low.fsr)
        assertEquals(30, low.fpsLimit)
        assertTrue(low.frameGeneration)
        assertTrue(low.lowMemory)
        assertTrue(low.prewarmAllShaders)
    }

    /** The weakest bundles carry the quality switches; Maxed carries no adaptive lowering. */
    @Test
    fun weakestPresetsCarryTheQualitySwitches() {
        val weakest = listOf(
            DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO),
            DeviceProfile.preset(DeviceProfile.Tier.LOW),
            DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true),
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM, mali = true),
        )
        for (p in weakest) {
            assertTrue(p.gpuDynRes)
            assertTrue(p.dynResQuality)
            assertTrue(p.adaptiveSharpen)
            // The scene is not cut for them: Potato's 50% is the floor.
            assertTrue(p.sceneScalePercent >= 50)
        }
        val maxed = DeviceProfile.extremePreset(DeviceProfile.PRESET_MAXED)
        assertFalse(maxed.gpuDynRes)
        assertFalse(maxed.dynResQuality)
        assertFalse(maxed.adaptiveSharpen)
        assertFalse(maxed.heatScale)
        assertFalse(maxed.loadScale)
    }

    /**
     * Every preset decides every performance and graphics setting: no
     * field is nullable, the key list names them all, and the shared
     * bundle's values are the same known ones on every preset.
     */
    @Test
    fun everyPresetDecidesEverySetting() {
        val fields = DeviceProfile.Preset::class.java.declaredFields
            .filter { !it.isSynthetic }
        assertEquals(DeviceProfile.PRESET_KEYS.size, fields.size)
        assertEquals(DeviceProfile.PRESET_KEYS.toSet(), fields.map { it.name }.toSet())

        val all = listOf(
            DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO),
            DeviceProfile.preset(DeviceProfile.Tier.LOW),
            DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true),
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM),
            DeviceProfile.preset(DeviceProfile.Tier.MEDIUM, mali = true),
            DeviceProfile.preset(DeviceProfile.Tier.HIGH),
            DeviceProfile.preset(DeviceProfile.Tier.HIGH, mali = true),
            DeviceProfile.extremePreset(DeviceProfile.PRESET_MAXED),
        )
        for (p in all) {
            for (field in fields) {
                field.isAccessible = true
                assertTrue("${field.name} undecided", field.get(p) != null)
            }
            // The shared bundle, stated once in DeviceProfile.
            assertEquals(1.0f, p.resolutionScale)
            assertTrue(p.textureBudgetMB in 384..1920)
            assertEquals(0, p.textureBudgetMB % 128)
            assertTrue(p.perfHint)
            assertTrue(p.prefer60Hz)
            assertTrue(p.testingCrowdReduced)
            assertTrue(p.cpuAffinity)
            assertTrue(p.displayPacing)
            // Every preset locks its own limit: 30 on the weakest
            // and Mali Medium, 60 above. All but Maxed also take the
            // two allocation-only switches; Maxed adapts nothing.
            val maxed = p === all.last()
            assertTrue(p.lockFps)
            assertTrue(p.fpsLimit == 30 || p.fpsLimit == 60)
            assertEquals(!maxed, p.bindless)
            assertEquals(!maxed, p.uploadTrim)
            // Unproven experiments are off in every preset.
            assertFalse(p.hudFit)
            assertFalse(p.guestCpu)
            assertFalse(p.leanBarriers)
            assertFalse(p.framegenLite)
            assertFalse(p.deepQueue)
            assertFalse(p.ambientCull)
        }
    }

    /** Const trim rides only the bundles that cut the constant copies: Potato, Low, 540p. */
    @Test
    fun constTrimOnlyInPotatoLowAnd540p() {
        assertTrue(DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO).constTrim)
        assertTrue(DeviceProfile.extremePreset(DeviceProfile.PRESET_540P).constTrim)
        for (mali in listOf(false, true)) {
            assertTrue(DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = mali).constTrim)
            assertFalse(DeviceProfile.preset(DeviceProfile.Tier.MEDIUM, mali = mali).constTrim)
            assertFalse(DeviceProfile.preset(DeviceProfile.Tier.HIGH, mali = mali).constTrim)
        }
        assertFalse(DeviceProfile.extremePreset(DeviceProfile.PRESET_MAXED).constTrim)
    }

    @Test
    fun preset540pIsTheBenchmarkBundle() {
        val p = DeviceProfile.extremePreset(DeviceProfile.PRESET_540P)
        assertEquals(75, p.sceneScalePercent)
        assertEquals(CrowdMode.OFF, p.crowd)
        assertFalse(p.shadows)
        assertTrue(p.playerDetailLow)
        assertEquals(120, p.fpsLimit)
        assertFalse(p.frameGeneration)
        assertFalse(p.prefer60Hz)
        assertTrue(p.constTrim)
        assertFalse(p.heatScale)
        assertFalse(p.loadScale)
        assertFalse(p.gpuDynRes)
    }

    /** The FPS slider runs 30..300, then unlimited; frame generation pairs only with 30. */
    @Test
    fun fpsSliderReachesPast120ToUnlimited() {
        assertEquals(30, DeviceProfile.fpsForSlider(0))
        assertEquals(60, DeviceProfile.fpsForSlider(30))
        assertEquals(120, DeviceProfile.fpsForSlider(90))
        assertEquals(144, DeviceProfile.fpsForSlider(114))
        assertEquals(165, DeviceProfile.fpsForSlider(135))
        assertEquals(300, DeviceProfile.fpsForSlider(270))
        assertEquals(DeviceProfile.FPS_UNLIMITED, DeviceProfile.fpsForSlider(271))
        for (fps in listOf(30, 60, 90, 120, 144, 165, 240, 300, 0)) {
            assertEquals(fps, DeviceProfile.fpsForSlider(DeviceProfile.sliderForFps(fps)))
        }
        assertEquals(0, DeviceProfile.validFpsLimit(0))
        assertEquals(240, DeviceProfile.validFpsLimit(240))
        assertEquals(300, DeviceProfile.validFpsLimit(999))
        assertEquals(30 to true, DeviceProfile.effectiveFrameRate(30, true))
        assertEquals(120 to false, DeviceProfile.effectiveFrameRate(120, true))
        assertEquals(0 to false, DeviceProfile.effectiveFrameRate(0, true))
    }

    /** Potato and Low keep the picture sharp: FSR at its sharpest, quality switches on. */
    @Test
    fun potatoPresetsKeepThePictureSharp() {
        for (p in listOf(
            DeviceProfile.extremePreset(DeviceProfile.PRESET_POTATO),
            DeviceProfile.preset(DeviceProfile.Tier.LOW),
            DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true),
        )) {
            assertTrue(p.fsr)
            assertEquals(0.0f, p.fsrSharpness)
            assertTrue(p.dynResQuality)
            assertTrue(p.adaptiveSharpen)
            assertEquals(1, p.renderScale)
            assertTrue(p.sceneScalePercent >= 50)
        }
    }

    /**
     * The picked limit is the rate: frame generation only pairs
     * with 30, and 45/60 are real frames it must not swallow.
     */
    @Test
    fun pickedLimitIsTheRate() {
        assertEquals(30 to true, DeviceProfile.effectiveFrameRate(30, true))
        assertEquals(45 to false, DeviceProfile.effectiveFrameRate(45, false))
        assertEquals(45 to false, DeviceProfile.effectiveFrameRate(45, true))
        assertEquals(60 to false, DeviceProfile.effectiveFrameRate(60, true))
        assertEquals(60 to false, DeviceProfile.effectiveFrameRate(60, false))
    }
}
