package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Combo touch buttons: the mask, its label, and the layout's own rules. */
class ComboButtonsTest {

    @Test
    fun aComboIsTheOrOfItsButtons() {
        val value = NativeBridge.RB or NativeBridge.X
        assertTrue(PadButtons.isComboValue(value))
        assertEquals(value, PadButtons.guestMask(value))
        assertFalse(PadButtons.holdsLeftTrigger(value))
        // No pick order: catalogue order. The quick pick's order reads
        // sprint first.
        assertEquals("X+RB", PadButtons.labelFor(value, playStationNames = false))
        assertEquals("SQUARE+R1", PadButtons.labelFor(value, playStationNames = true))
        assertEquals(
            "R1+SQUARE",
            PadButtons.labelFor(value, playStationNames = true, PadButtons.QUICK_ORDER),
        )
    }

    @Test
    fun aComboCanHoldATrigger() {
        val value = PadButtons.RIGHT_TRIGGER_FLAG or NativeBridge.X
        assertTrue(PadButtons.isComboValue(value))
        assertEquals(NativeBridge.X, PadButtons.guestMask(value))
        assertTrue(PadButtons.holdsRightTrigger(value))
        assertEquals("SQUARE+R2", PadButtons.labelFor(value, playStationNames = true))
    }

    @Test
    fun oneButtonAndFiveButtonsAreNotCombos() {
        assertFalse(PadButtons.isComboValue(NativeBridge.A))
        val five = NativeBridge.A or NativeBridge.B or NativeBridge.X or
            NativeBridge.Y or NativeBridge.RB
        assertFalse(PadButtons.isComboValue(five))
        assertFalse(PadButtons.isComboValue(0))
    }

    @Test
    fun theDpadStaysOutOfCombos() {
        assertFalse(PadButtons.isComboValue(NativeBridge.UP or NativeBridge.A))
        assertTrue(PadButtons.comboChoices.none { it.id in setOf("up", "down", "left", "right") })
    }

    @Test
    fun strayBitsAreNotACombo() {
        assertFalse(PadButtons.isComboValue(NativeBridge.A or NativeBridge.B or 0x40000))
    }

    @Test
    fun theLayoutAddsEditsAndRemovesCombos() {
        val layout = ControlLayout.defaults()
        assertTrue(layout.combos().isEmpty())

        val combo = layout.addCombo(PadButtons.QUICK_COMBO, PadButtons.QUICK_ORDER)
        assertNotNull(combo)
        combo!!
        assertTrue(ControlLayout.isCombo(combo))
        assertEquals("R1+SQUARE", ControlLayout.labelFor(combo, playStation = true))
        assertEquals(1, layout.combos().size)

        val other = NativeBridge.LB or NativeBridge.Y
        assertTrue(layout.updateCombo(combo, other))
        assertEquals(other, combo.value)
        assertFalse(layout.updateCombo(combo, NativeBridge.A))
        assertEquals(other, combo.value)

        assertTrue(layout.removeCombo(combo))
        assertTrue(layout.combos().isEmpty())
        // The built-ins cannot be removed through the combo path.
        assertFalse(layout.removeCombo(layout.find("a")!!))
    }

    @Test
    fun theLabelFollowsPickOrder() {
        val value = NativeBridge.A or NativeBridge.RB
        // No order (an older saved combo): catalogue order, as before.
        assertEquals("CROSS+R1", PadButtons.labelFor(value, playStationNames = true))
        // R1 picked first reads first.
        assertEquals(
            "R1+CROSS",
            PadButtons.labelFor(value, playStationNames = true, listOf("rb", "a")),
        )
        assertEquals(
            "RB+A",
            PadButtons.labelFor(value, playStationNames = false, listOf("rb", "a")),
        )
        // Stale, repeated and unknown ids drop out; the rest keep order.
        assertEquals(
            listOf("rb", "a"),
            PadButtons.orderFor(value, listOf("rb", "rb", "y", "nope", "a")),
        )
        // A partial order names its buttons first, the rest follow.
        val three = value or NativeBridge.Y
        assertEquals(
            "R1+CROSS+TRIANGLE",
            PadButtons.labelFor(three, playStationNames = true, listOf("rb")),
        )
    }

    @Test
    fun theLayoutKeepsPickOrder() {
        val layout = ControlLayout.defaults()
        val combo = layout.addCombo(NativeBridge.A or NativeBridge.RB, listOf("rb", "a"))!!
        assertEquals(listOf("rb", "a"), combo.comboOrder)
        assertEquals("R1+CROSS", ControlLayout.labelFor(combo, playStation = true))

        // Re-picking in the other order rewrites the label with it.
        assertTrue(layout.updateCombo(combo, NativeBridge.A or NativeBridge.RB, listOf("a", "rb")))
        assertEquals("CROSS+R1", ControlLayout.labelFor(combo, playStation = true))
    }

    @Test
    fun theLayoutCapsCombos() {
        val layout = ControlLayout.defaults()
        repeat(ControlLayout.MAX_COMBOS) {
            assertNotNull(layout.addCombo(PadButtons.QUICK_COMBO))
        }
        assertNull(layout.addCombo(PadButtons.QUICK_COMBO))
        // Ids stay unique even after one is removed and another added.
        assertTrue(layout.removeCombo(layout.combos().first()))
        val again = layout.addCombo(PadButtons.QUICK_COMBO)
        assertNotNull(again)
        assertEquals(
            layout.combos().size,
            layout.combos().map { it.id }.toSet().size,
        )
    }
}
