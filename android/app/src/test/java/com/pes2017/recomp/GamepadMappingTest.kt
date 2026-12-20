package com.pes2017.recomp

import android.view.MotionEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Per-pad mapping: defaults, overrides, combos, and analog triggers. */
class GamepadMappingTest {

    @Test
    fun defaultsAreThePadItself() {
        val state = GamepadMapping.stateFor(
            GamepadMapping.defaultAssignments(),
            heldSources = setOf("a", "rb"),
            leftAnalog = 0, rightAnalog = 0,
        )
        assertEquals(NativeBridge.A or NativeBridge.RB, state.buttons)
        assertEquals(0, state.leftTrigger)
        assertEquals(0, state.rightTrigger)
    }

    @Test
    fun twoRowsOnOneButtonAreACombo() {
        val assignments = GamepadMapping.defaultAssignments().toMutableMap()
        assignments["x"] = "rb"   // X joins R1 on the physical R1
        val state = GamepadMapping.stateFor(assignments, setOf("rb"), 0, 0)
        assertEquals(NativeBridge.RB or NativeBridge.X, state.buttons)
    }

    @Test
    fun aRemappedButtonFollowsItsSource() {
        val assignments = GamepadMapping.defaultAssignments().toMutableMap()
        assignments["a"] = "b"
        assignments["b"] = "a"
        val state = GamepadMapping.stateFor(assignments, setOf("a"), 0, 0)
        assertEquals(NativeBridge.B, state.buttons)
    }

    @Test
    fun anUnassignedRowNeverFires() {
        val assignments = GamepadMapping.defaultAssignments().toMutableMap()
        assignments["start"] = ""
        val state = GamepadMapping.stateFor(assignments, setOf("start"), 0, 0)
        assertEquals(0, state.buttons)
    }

    @Test
    fun aTriggerOnItsAxisStaysAnalog() {
        val state = GamepadMapping.stateFor(
            GamepadMapping.defaultAssignments(),
            heldSources = emptySet(),
            leftAnalog = 90, rightAnalog = 200,
        )
        assertEquals(90, state.leftTrigger)
        assertEquals(200, state.rightTrigger)
        assertEquals(0, state.buttons)
    }

    @Test
    fun aTriggerOnAKeyIsFullyDown() {
        val assignments = GamepadMapping.defaultAssignments().toMutableMap()
        assignments["rt"] = "r2"
        val state = GamepadMapping.stateFor(assignments, setOf("r2"), 0, 0)
        assertEquals(255, state.rightTrigger)
    }

    @Test
    fun aButtonOnATriggerAxisFiresWhenHeld() {
        val assignments = GamepadMapping.defaultAssignments().toMutableMap()
        assignments["x"] = "rt_axis"
        // The caller marks the axis held past halfway; below that, nothing.
        val held = GamepadMapping.stateFor(assignments, setOf("rt_axis"), 0, 200)
        assertEquals(NativeBridge.X, held.buttons)
        assertEquals(200, held.rightTrigger)
        val resting = GamepadMapping.stateFor(assignments, emptySet(), 0, 40)
        assertEquals(0, resting.buttons)
    }

    @Test
    fun unknownRowsInAProfileAreIgnored() {
        val profile = GamepadMapping.Profile("dev")
        profile.assignments["a"] = "nope"
        profile.assignments["nope"] = "a"
        profile.assignments["b"] = ""
        val resolved = GamepadMapping.resolveAssignments(profile)
        assertEquals("a", resolved["a"])     // unknown source: default stands
        assertEquals("", resolved["b"])      // deliberate unassignment stands
        assertEquals(null, resolved["nope"])
    }

    private fun sticks(
        axes: GamepadMapping.StickAxes,
        present: Set<Int>,
        values: Map<Int, Float>,
        pair: GamepadMapping.RightStickPair = GamepadMapping.RightStickPair(),
    ): FloatArray = GamepadMapping.stickValues(
        axes, has = { it in present }, read = { values[it] ?: 0f }, pair = pair,
    )

    private val allAxes = setOf(
        MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_Z,
        MotionEvent.AXIS_RZ, MotionEvent.AXIS_RX, MotionEvent.AXIS_RY,
    )
    private val sample = mapOf(
        MotionEvent.AXIS_X to 0.5f, MotionEvent.AXIS_Y to -0.25f,
        MotionEvent.AXIS_Z to 0.75f, MotionEvent.AXIS_RZ to 0.1f,
        MotionEvent.AXIS_RX to 0.9f, MotionEvent.AXIS_RY to -0.9f,
    )

    @Test
    fun defaultAxesAreTheUsualLayout() {
        val values = sticks(GamepadMapping.StickAxes(), allAxes, sample)
        assertEquals(0.5f, values[0], 0.0001f)
        assertEquals(0.25f, values[1], 0.0001f)    // guest up is Android down
        assertEquals(0.75f, values[2], 0.0001f)
        assertEquals(-0.1f, values[3], 0.0001f)
    }

    @Test
    fun autoRightStickFallsBackToRxRy() {
        val present = allAxes - MotionEvent.AXIS_Z - MotionEvent.AXIS_RZ
        val values = sticks(GamepadMapping.StickAxes(), present, sample)
        assertEquals(0.9f, values[2], 0.0001f)
        assertEquals(0.9f, values[3], 0.0001f)
    }

    @Test
    fun autoRightStickFollowsTheMovingPair() {
        // Both pairs reported, Z/RZ a steady zero, the stick on RX/RY.
        val pair = GamepadMapping.RightStickPair()
        val moved = mapOf(
            MotionEvent.AXIS_Z to 0f, MotionEvent.AXIS_RZ to 0f,
            MotionEvent.AXIS_RX to 0.8f, MotionEvent.AXIS_RY to -0.6f,
        )
        val values = sticks(GamepadMapping.StickAxes(), allAxes, moved, pair)
        assertEquals(0.8f, values[2], 0.0001f)
        assertEquals(0.6f, values[3], 0.0001f)
        assertTrue(pair.useRxRy)
        // Sticky: a gentle push under the threshold still reads RX/RY.
        val gentle = mapOf(
            MotionEvent.AXIS_Z to 0f, MotionEvent.AXIS_RZ to 0f,
            MotionEvent.AXIS_RX to 0.1f, MotionEvent.AXIS_RY to 0.05f,
        )
        val gentleValues = sticks(GamepadMapping.StickAxes(), allAxes, gentle, pair)
        assertEquals(0.1f, gentleValues[2], 0.0001f)
        assertEquals(-0.05f, gentleValues[3], 0.0001f)
        // And Z/RZ moving while RX/RY rests takes the stick back.
        val back = mapOf(
            MotionEvent.AXIS_Z to -0.7f, MotionEvent.AXIS_RZ to 0.2f,
            MotionEvent.AXIS_RX to 0f, MotionEvent.AXIS_RY to 0f,
        )
        val backValues = sticks(GamepadMapping.StickAxes(), allAxes, back, pair)
        assertEquals(-0.7f, backValues[2], 0.0001f)
        assertFalse(pair.useRxRy)
    }

    @Test
    fun aDriftingUnusedPairDoesNotStealTheStick() {
        // Z/RZ in use and pushed; RX/RY drifting less hard stays unused.
        val pair = GamepadMapping.RightStickPair()
        val values = sticks(
            GamepadMapping.StickAxes(), allAxes,
            mapOf(
                MotionEvent.AXIS_Z to 0.9f, MotionEvent.AXIS_RZ to 0f,
                MotionEvent.AXIS_RX to 0.4f, MotionEvent.AXIS_RY to 0f,
            ),
            pair,
        )
        assertEquals(0.9f, values[2], 0.0001f)
        assertFalse(pair.useRxRy)
    }

    @Test
    fun aNamedAxisWinsOverAuto() {
        val axes = GamepadMapping.StickAxes(rightX = "rx", rightY = "ry")
        val values = sticks(axes, allAxes, sample)
        assertEquals(0.9f, values[2], 0.0001f)
        assertEquals(0.9f, values[3], 0.0001f)
        // Swapping the left stick's directions reads them crossed.
        val crossed = sticks(GamepadMapping.StickAxes(leftX = "y", leftY = "x"), allAxes, sample)
        assertEquals(-0.25f, crossed[0], 0.0001f)
        assertEquals(-0.5f, crossed[1], 0.0001f)
    }

    @Test
    fun invertedDirectionsFlip() {
        val axes = GamepadMapping.StickAxes(
            invertLeftX = true, invertLeftY = true,
            invertRightX = true, invertRightY = true,
        )
        val values = sticks(axes, allAxes, sample)
        assertEquals(-0.5f, values[0], 0.0001f)
        assertEquals(-0.25f, values[1], 0.0001f)
        assertEquals(-0.75f, values[2], 0.0001f)
        assertEquals(0.1f, values[3], 0.0001f)
    }

    @Test
    fun oldProfilesHaveDefaultAxes() {
        // No axes in the file at all, and nothing but defaults resolved.
        assertEquals(GamepadMapping.StickAxes(), GamepadMapping.axesFromMap(emptyMap()))
        assertEquals(GamepadMapping.StickAxes(), GamepadMapping.resolveAxes(null))
        assertEquals(
            GamepadMapping.StickAxes(),
            GamepadMapping.resolveAxes(GamepadMapping.Profile("dev")),
        )
    }

    @Test
    fun axesSurviveTheFileRoundTrip() {
        val axes = GamepadMapping.StickAxes(
            leftX = "z", rightY = "ry", invertLeftY = true, invertRightX = true,
        )
        assertEquals(axes, GamepadMapping.axesFromMap(GamepadMapping.axesToMap(axes)))
    }

    @Test
    fun unknownAxesFallBackToAuto() {
        val axes = GamepadMapping.axesFromMap(
            mapOf("lx" to "nope", "ly" to 3, "rx_invert" to "yes"),
        )
        assertEquals(GamepadMapping.StickAxes(), axes)
        val profile = GamepadMapping.Profile("dev")
        profile.axes.leftX = "nope"
        assertEquals("auto", GamepadMapping.resolveAxes(profile).leftX)
    }

    @Test
    fun deviceKeysPreferTheDescriptor() {
        assertEquals("desc", GamepadMapping.deviceKey("desc", "Pad", 1, 2))
        assertEquals("Pad|1|2", GamepadMapping.deviceKey("", "Pad", 1, 2))
        assertEquals("Pad|1|2", GamepadMapping.deviceKey(null, "Pad", 1, 2))
    }

    @Test
    fun aDualShockTouchpadIsTheSamePadAsItsButtons() {
        assertTrue(
            GamepadMapping.samePad(
                "Wireless Controller Touchpad", "Wireless Controller",
            ),
        )
        assertTrue(
            GamepadMapping.samePad(
                "Wireless Controller", "Wireless Controller Touchpad",
            ),
        )
        assertFalse(GamepadMapping.samePad("Wireless Controller", "Xbox Pad"))
        assertFalse(GamepadMapping.samePad(null, "Wireless Controller"))
        assertFalse(GamepadMapping.samePad("", ""))
    }
}
