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
        assertEquals("RB+X", PadButtons.labelFor(value, playStationNames = false))
        assertEquals("R1+X", PadButtons.labelFor(value, playStationNames = true))
    }

    @Test
    fun aComboCanHoldATrigger() {
        val value = PadButtons.RIGHT_TRIGGER_FLAG or NativeBridge.X
        assertTrue(PadButtons.isComboValue(value))
        assertEquals(NativeBridge.X, PadButtons.guestMask(value))
        assertTrue(PadButtons.holdsRightTrigger(value))
        assertEquals("R2+X", PadButtons.labelFor(value, playStationNames = true))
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

        val combo = layout.addCombo(PadButtons.QUICK_COMBO)
        assertNotNull(combo)
        combo!!
        assertTrue(ControlLayout.isCombo(combo))
        assertEquals("R1+X", ControlLayout.labelFor(combo, playStation = true))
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
