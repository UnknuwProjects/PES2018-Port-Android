package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The sizes the resolution labels show, matched to what the runtime draws. */
class ResolutionLabelsTest {

    @Test
    fun internalShowsTheFrameAtEachMultiplier() {
        assertEquals(ResolutionLabels.Size(1280, 720), ResolutionLabels.internal(1))
        assertEquals(ResolutionLabels.Size(2560, 1440), ResolutionLabels.internal(2))
        assertEquals(ResolutionLabels.Size(3840, 2160), ResolutionLabels.internal(3))
        assertEquals(ResolutionLabels.Size(5120, 2880), ResolutionLabels.internal(4))
    }

    @Test
    fun sceneShowsTheRuntimesSixteenthSteps() {
        assertEquals(ResolutionLabels.Size(640, 360), ResolutionLabels.scene(1, 50))
        assertEquals(ResolutionLabels.Size(800, 450), ResolutionLabels.scene(1, 60))
        assertEquals(ResolutionLabels.Size(960, 540), ResolutionLabels.scene(1, 75))
        assertEquals(ResolutionLabels.Size(1120, 630), ResolutionLabels.scene(1, 85))
        assertEquals(ResolutionLabels.Size(1280, 720), ResolutionLabels.scene(1, 100))
    }

    @Test
    fun sceneSliderStepsAreTheRuntimesSixteenths() {
        // One slider position per sixteenth, each a different picture:
        // the old 5% steps had two positions (65%, 90%) that rounded to
        // their neighbour's size.
        val percents = (0..ResolutionLabels.SCENE_STEPS).map { ResolutionLabels.scenePercentForStep(it) }
        assertEquals(listOf(50, 56, 63, 69, 75, 81, 88, 94, 100), percents)
        val sizes = percents.map { ResolutionLabels.scene(1, it) }
        assertEquals(sizes.size, sizes.toSet().size)
        for (step in 0..ResolutionLabels.SCENE_STEPS) {
            assertEquals(step, ResolutionLabels.sceneStep(ResolutionLabels.scenePercentForStep(step)))
        }
    }

    @Test
    fun sceneLabelShowsThePercentageDrawn() {
        // Preset percentages land on their nearest sixteenth, and the
        // label reads that step: 60% draws 10/16 (800x450), shown as 63%.
        assertEquals(63, ResolutionLabels.sceneEffectivePercent(60))
        assertEquals(69, ResolutionLabels.sceneEffectivePercent(70))
        assertEquals(88, ResolutionLabels.sceneEffectivePercent(85))
        assertEquals(50, ResolutionLabels.sceneEffectivePercent(50))
        assertEquals(100, ResolutionLabels.sceneEffectivePercent(100))
    }

    @Test
    fun scenePercentageIsUnusedAboveOneTimes() {
        assertTrue(ResolutionLabels.sceneApplies(1))
        assertFalse(ResolutionLabels.sceneApplies(2))
        assertEquals(ResolutionLabels.Size(2560, 1440), ResolutionLabels.scene(2, 50))
        assertEquals(ResolutionLabels.Size(5120, 2880), ResolutionLabels.scene(4, 60))
    }
}
