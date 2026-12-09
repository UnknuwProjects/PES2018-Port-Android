package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The pause panel's pad arithmetic: hat, left stick, right stick, repeats. */
class PanelNavTest {

    @Test
    fun theHatWalksTheControls() {
        assertEquals(PanelNav.UP, PanelNav.direction(0f, -1f, 0f, 0f))
        assertEquals(PanelNav.DOWN, PanelNav.direction(0f, 1f, 0f, 0f))
        assertEquals(PanelNav.LEFT, PanelNav.direction(-1f, 0f, 0f, 0f))
        assertEquals(PanelNav.RIGHT, PanelNav.direction(1f, 0f, 0f, 0f))
    }

    @Test
    fun theLeftStickWalksTheControls() {
        assertEquals(PanelNav.UP, PanelNav.direction(0f, 0f, 0.1f, -0.9f))
        assertEquals(PanelNav.DOWN, PanelNav.direction(0f, 0f, -0.1f, 0.9f))
        assertEquals(PanelNav.LEFT, PanelNav.direction(0f, 0f, -0.9f, 0.2f))
        assertEquals(PanelNav.RIGHT, PanelNav.direction(0f, 0f, 0.9f, -0.2f))
    }

    @Test
    fun restAndDriftAskForNothing() {
        assertEquals(PanelNav.NONE, PanelNav.direction(0f, 0f, 0f, 0f))
        assertEquals(PanelNav.NONE, PanelNav.direction(0f, 0f, 0.4f, -0.4f))
        assertEquals(0, PanelNav.sliderStep(0.4f))
        assertEquals(0, PanelNav.scrollPixels(0.2f))
        assertEquals(0, PanelNav.scrollPixels(-0.2f))
        // Drift past the old 0.25 threshold no longer scrolls by itself.
        assertEquals(0, PanelNav.scrollPixels(0.3f))
        assertEquals(0, PanelNav.scrollPixels(-0.34f))
        // A device flat zone wider than ours widens the deadzone.
        assertEquals(0, PanelNav.scrollPixels(0.45f, PanelNav.scrollDeadzone(0.5f)))
        assertTrue(PanelNav.scrollPixels(0.6f, PanelNav.scrollDeadzone(0.5f)) > 0)
        assertEquals(PanelNav.SCROLL_DEADZONE, PanelNav.scrollDeadzone(0.05f), 0.0001f)
    }

    @Test
    fun theHatOutvotesARestingStick() {
        assertEquals(PanelNav.DOWN, PanelNav.direction(0f, 1f, -0.9f, 0f))
        assertEquals(PanelNav.LEFT, PanelNav.direction(-1f, 0f, 0f, 0.9f))
    }

    @Test
    fun aDiagonalWalksTheStrongerAxis() {
        assertEquals(PanelNav.RIGHT, PanelNav.direction(0f, 0f, 0.95f, 0.7f))
        assertEquals(PanelNav.DOWN, PanelNav.direction(0f, 0f, 0.7f, 0.95f))
    }

    @Test
    fun theRightStickStepsSidewaysAndScrollsVertically() {
        assertEquals(1, PanelNav.sliderStep(0.9f))
        assertEquals(-1, PanelNav.sliderStep(-0.9f))
        assertTrue(PanelNav.scrollPixels(1f) > PanelNav.scrollPixels(0.5f))
        assertTrue(PanelNav.scrollPixels(0.5f) > 0)
        assertTrue(PanelNav.scrollPixels(-1f) < 0)
        assertEquals(-PanelNav.scrollPixels(1f), PanelNav.scrollPixels(-1f))
    }

    @Test
    fun aQuietPadStopsRepeating() {
        assertFalse(PanelNav.motionStale(1000, 1500))
        assertTrue(PanelNav.motionStale(1000, 1501))
        // No event yet is not stale; nothing is held to let go of.
        assertFalse(PanelNav.motionStale(0, 100000))
    }

    @Test
    fun aFreshAskStepsAtOnceAndAHoldRepeatsOnPace() {
        // First ask, and a change of mind, step immediately.
        assertTrue(PanelNav.stepDue(PanelNav.DOWN, PanelNav.NONE, 1000, 0, 220))
        assertTrue(PanelNav.stepDue(PanelNav.UP, PanelNav.DOWN, 1010, 1000, 220))
        // The same hold waits its pace, then steps again.
        assertFalse(PanelNav.stepDue(PanelNav.DOWN, PanelNav.DOWN, 1100, 1000, 220))
        assertTrue(PanelNav.stepDue(PanelNav.DOWN, PanelNav.DOWN, 1220, 1000, 220))
        // Nothing asked, nothing steps.
        assertFalse(PanelNav.stepDue(PanelNav.NONE, PanelNav.DOWN, 5000, 1000, 220))
    }

    @Test
    fun aVerticalRadioGroupWalksThroughWithUpAndDown() {
        // Kontrol page: Getaran(4), PlayStation(5), Xbox(6), Edit(7).
        fun step(item: Int, delta: Int, horizontal: Boolean = false) =
            PanelNav.radioStep(false, horizontal, delta, item, 2, 5, 6, 12)
        assertEquals(6, step(0, 1))
        assertEquals(7, step(1, 1))
        assertEquals(5, step(1, -1))
        assertEquals(4, step(0, -1))
        // Across the axis leaves the group at once.
        assertEquals(7, step(0, 1, horizontal = true))
        assertEquals(4, step(1, -1, horizontal = true))
    }

    @Test
    fun aHorizontalRadioGroupWalksThroughWithLeftAndRight() {
        fun step(item: Int, delta: Int, horizontal: Boolean = true) =
            PanelNav.radioStep(true, horizontal, delta, item, 3, 2, 4, 9)
        assertEquals(3, step(0, 1))
        assertEquals(5, step(2, 1))
        assertEquals(1, step(0, -1))
        assertEquals(5, step(0, 1, horizontal = false))
        assertEquals(1, step(2, -1, horizontal = false))
    }
}
