package com.pes2017.recomp

import kotlin.math.hypot
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

private const val L3 = "l3"
private const val R3 = "r3"

/** The stick clicks: where their defaults sit, their separation, and the migration that shows them. */
class StickClicksTest {

    @Test
    fun theDefaultStickClicksAreShownWithTheirBits() {
        val layout = ControlLayout.defaults()
        for ((id, bit) in listOf(L3 to NativeBridge.L3, R3 to NativeBridge.R3)) {
            val click = layout.find(id)
            assertNotNull(id, click)
            click!!
            assertEquals(ControlKind.BUTTON, click.kind)
            assertEquals(bit, click.value)
            assertEquals(52f, click.sizeDp, 0.01f)
            assertTrue("$id starts hidden", click.visible)
        }
    }

    /**
     * The pockets: L3 under the d-pad against the bottom edge, R3 under
     * the skill stick. Both clear every shown control across the whole
     * range the d-pad's own test uses. R3 sits under the stick rather
     * than out at the old hidden place (-320 dp from the right) because
     * that place reaches the d-pad once the window narrows.
     */
    @Test
    fun theDefaultStickClicksDoNotSitOnAnotherControl() {
        for (width in floatArrayOf(568f, 592f, 640f, 720f, 800f, 872f)) {
            for (height in floatArrayOf(320f, 336f, 360f, 411f)) {
                val layout = ControlLayout.defaults(width, height)
                assertClickClears(layout, L3, width, height)
                assertClickClears(layout, R3, width, height)
            }
        }
    }

    /**
     * Separation is guarded: a click already clear of the rest is left
     * exactly where it is. Unguarded, the search for a visible gap would
     * walk L3 out of its pocket -- no place in it clears both the move
     * stick and the d-pad by the 6 dp touch slack.
     */
    @Test
    fun separationLeavesAClearClickWhereItIs() {
        val width = 800f
        val height = 360f
        val layout = ControlLayout.defaults(width, height)
        for (id in listOf(L3, R3)) {
            val click = layout.find(id)!!
            val x = click.xFrac
            val y = click.yFrac
            layout.separateFromOthersIfCovering(id)
            assertEquals("$id moved", x, click.xFrac, 0.0001f)
            assertEquals("$id moved", y, click.yFrac, 0.0001f)
        }
    }

    /**
     * A 480 x 320 window is below the size the defaults are laid out for:
     * R3's default lands on the d-pad there (the two are placed from
     * opposite edges, so the middle closes up). The guarded separation
     * steps it clear and leaves L3, which was never covered, where it was.
     */
    @Test
    fun r3StepsOffTheDpadOnASmallWindow() {
        val width = 480f
        val height = 320f
        val layout = ControlLayout.defaults(width, height)
        val r3 = layout.find(R3)!!
        val dpad = layout.find("dpad")!!
        val before = hypot(
            (r3.xFrac - dpad.xFrac) * width,
            (r3.yFrac - dpad.yFrac) * height,
        )
        assertTrue("r3 does not cover the d-pad at ${width}x$height", before < (r3.sizeDp + dpad.sizeDp) * 0.5f)

        val l3 = layout.find(L3)!!
        val l3x = l3.xFrac
        val l3y = l3.yFrac
        layout.separateFromOthersIfCovering(R3)
        layout.separateFromOthersIfCovering(L3)

        assertClickClears(layout, R3, width, height)
        assertEquals(l3x, l3.xFrac, 0.0001f)
        assertEquals(l3y, l3.yFrac, 0.0001f)
    }

    /**
     * The migration itself: a layout saved while the clicks shipped
     * hidden has both of them in the file, switched off at the old places
     * (L3's old place covered the d-pad). Afterwards both are shown at
     * the new defaults, clear of everything.
     */
    @Test
    fun aLayoutSavedBeforeTheyWereShownGetsThemShown() {
        val width = 800f
        val height = 360f
        val layout = ControlLayout.defaults(width, height)
        val fresh = ControlLayout.defaults(width, height)
        layout.find(L3)!!.apply {
            xFrac = 200f / width
            yFrac = (height - 40f) / height
            visible = false
        }
        layout.find(R3)!!.apply {
            xFrac = (width - 320f) / width
            yFrac = (height - 45f) / height
            visible = false
        }

        ControlLayout.showStickClicks(layout, seen = setOf(L3, R3))

        for (id in listOf(L3, R3)) {
            val click = layout.find(id)!!
            assertTrue("$id still hidden", click.visible)
            assertEquals("$id not at its new default", fresh.find(id)!!.xFrac, click.xFrac, 0.0001f)
            assertEquals("$id not at its new default", fresh.find(id)!!.yFrac, click.yFrac, 0.0001f)
            assertClickClears(layout, id, width, height)
        }
    }

    /** A click the player had already switched on and placed is theirs: the migration leaves it alone. */
    @Test
    fun aClickThePlayerSwitchedOnKeepsItsPlace() {
        val width = 800f
        val height = 360f
        val layout = ControlLayout.defaults(width, height)
        val l3 = layout.find(L3)!!
        l3.xFrac = 400f / width
        l3.yFrac = 100f / height
        layout.find(R3)!!.visible = false

        ControlLayout.showStickClicks(layout, seen = setOf(L3, R3))

        assertEquals(400f / width, l3.xFrac, 0.0001f)
        assertEquals(100f / height, l3.yFrac, 0.0001f)
        assertTrue(layout.find(R3)!!.visible)
    }

    /**
     * A click missing from the saved file keeps the new default; on a
     * window too small for that default it is stepped clear, not left
     * covering the d-pad.
     */
    @Test
    fun aClickMissingFromTheFileIsSteppedClear() {
        val width = 480f
        val height = 320f
        val layout = ControlLayout.defaults(width, height)

        ControlLayout.showStickClicks(layout, seen = setOf(L3))

        assertClickClears(layout, R3, width, height)
    }

    /**
     * The click clears every shown control, no gap asked. The half dp is
     * the separation scan's grid, as in the d-pad's test.
     */
    private fun assertClickClears(layout: ControlLayout, id: String, width: Float, height: Float) {
        val click = layout.find(id) ?: error("no $id in the layout")
        for (other in layout.elements) {
            if (other === click || !other.visible || other.kind == ControlKind.LOOK) continue
            val distance = hypot(
                (click.xFrac - other.xFrac) * width,
                (click.yFrac - other.yFrac) * height,
            )
            val needed = (click.sizeDp + other.sizeDp) * 0.5f
            assertTrue(
                "$id sits on ${other.id} at ${width}x$height: $distance < $needed",
                distance >= needed - 0.51f,
            )
        }
    }
}
