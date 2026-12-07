package com.pes2017.recomp

import org.junit.Assert.assertEquals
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

    @Test
    fun deviceKeysPreferTheDescriptor() {
        assertEquals("desc", GamepadMapping.deviceKey("desc", "Pad", 1, 2))
        assertEquals("Pad|1|2", GamepadMapping.deviceKey("", "Pad", 1, 2))
        assertEquals("Pad|1|2", GamepadMapping.deviceKey(null, "Pad", 1, 2))
    }
}
