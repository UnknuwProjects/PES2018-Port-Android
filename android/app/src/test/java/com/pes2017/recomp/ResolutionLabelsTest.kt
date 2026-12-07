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
    fun scenePercentageIsUnusedAboveOneTimes() {
        assertTrue(ResolutionLabels.sceneApplies(1))
        assertFalse(ResolutionLabels.sceneApplies(2))
        assertEquals(ResolutionLabels.Size(2560, 1440), ResolutionLabels.scene(2, 50))
        assertEquals(ResolutionLabels.Size(5120, 2880), ResolutionLabels.scene(4, 60))
    }
}
