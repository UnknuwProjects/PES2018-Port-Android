package com.pes2017.recomp

import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * The pause panel's pad arithmetic, kept free of Android views so the
 * host tests can walk it: which way the d-pad hat or the left stick is
 * asking, what the right stick scrolls and steps, and when a held
 * stick repeats. The panel itself only moves real focus and sliders.
 *
 * Left stick and hat walk the controls; the right stick scrolls the
 * page up and down and steps a focused slider or switch sideways --
 * the split Connor asked for, and the one THPS4's panel uses.
 */
object PanelNav {

    const val NONE = 0
    const val LEFT = 1
    const val RIGHT = 2
    const val UP = 3
    const val DOWN = 4

    /** Past this the stick is asking; inside it, drift and rest. */
    const val DEADZONE = 0.55f

    /** A held direction steps again after this long. */
    const val FOCUS_REPEAT_MS = 220L

    /** A held right stick steps a slider again after this long. */
    const val SLIDER_REPEAT_MS = 160L

    /** Scroll ticks while the right stick is held off centre. */
    const val SCROLL_TICK_MS = 50L

    /**
     * Inside this the right stick does not scroll. Wider than the old
     * 0.25, which a drifting stick could sit past and scroll the page
     * by itself; a deliberate push past a third still scrolls, and a
     * device reporting a wider flat zone widens it further.
     */
    const val SCROLL_DEADZONE = 0.35f

    /** No motion event for this long and the held sticks are let go. */
    const val MOTION_STALE_MS = 500L

    /**
     * The direction the hat or left stick asks for. The hat wins over
     * the stick on its own axis, because many pads report the d-pad
     * only as hat axes and a resting stick must not outvote it. The
     * stronger axis wins, so a diagonal still walks one way.
     */
    fun direction(hatX: Float, hatY: Float, stickX: Float, stickY: Float): Int {
        val x = if (hatX != 0f) hatX else stickX
        val y = if (hatY != 0f) hatY else stickY
        return when {
            abs(x) > DEADZONE && abs(x) >= abs(y) -> if (x > 0) RIGHT else LEFT
            abs(y) > DEADZONE -> if (y > 0) DOWN else UP
            else -> NONE
        }
    }

    /**
     * Where a step from a radio item lands, as a list index, or null
     * to stay. Along the group's own axis the step walks the items
     * and, at the end item, leaves the group -- the old walk stayed
     * put there, so Getaran -> Label Tombol -> Edit Kontrol needed a
     * sideways press to escape the radios. Across the axis it leaves
     * the group at once.
     */
    fun radioStep(
        groupHorizontal: Boolean,
        horizontal: Boolean,
        delta: Int,
        itemIndex: Int,
        itemCount: Int,
        groupFirst: Int,
        groupLast: Int,
        listSize: Int,
    ): Int? {
        val alongRow = groupHorizontal == horizontal
        val target = if (alongRow) {
            when {
                itemIndex + delta in 0 until itemCount -> groupFirst + itemIndex + delta
                delta > 0 -> groupLast + 1
                else -> groupFirst - 1
            }
        } else if (delta > 0) {
            groupLast + 1
        } else {
            groupFirst - 1
        }
        return target.takeIf { it in 0 until listSize }
    }

    /** The slider step the right stick's sideways push asks for. */
    fun sliderStep(rightX: Float): Int = when {
        rightX > DEADZONE -> 1
        rightX < -DEADZONE -> -1
        else -> 0
    }

    /** The scroll deadzone in force: ours, or the device's flat zone if wider. */
    fun scrollDeadzone(flat: Float): Float =
        maxOf(SCROLL_DEADZONE, flat).coerceAtMost(0.8f)

    /**
     * Pixels one scroll tick moves the page for the right stick's
     * vertical push: nothing inside [deadzone], then growing with the
     * push past it so a nudge creeps and full tilt flies.
     */
    fun scrollPixels(rightY: Float, deadzone: Float = SCROLL_DEADZONE): Int {
        val push = abs(rightY)
        if (push <= deadzone) return 0
        val excess = ((push - deadzone) / (1f - deadzone).coerceAtLeast(0.05f))
            .coerceIn(0f, 1f)
        val pixels = (excess * 260f).roundToInt()
        return if (rightY < 0) -pixels else pixels
    }

    /**
     * Whether the pad has gone quiet: a steady hold repeats from the
     * ticker, but a pad that stops sending events altogether -- let
     * go, disconnected, focus lost -- must not repeat forever.
     */
    fun motionStale(lastMotionAtMs: Long, nowMs: Long): Boolean =
        lastMotionAtMs > 0 && nowMs - lastMotionAtMs > MOTION_STALE_MS

    /**
     * Whether a held input steps now: at once when it first asks or
     * changes its mind, then every [repeatMs] while it keeps asking.
     * A steady hold sends no new motion events, so the panel ticks
     * this itself instead of waiting for the pad to speak again.
     */
    fun stepDue(asked: Int, held: Int, nowMs: Long, steppedAtMs: Long, repeatMs: Long): Boolean =
        asked != NONE && (asked != held || nowMs - steppedAtMs >= repeatMs)
}
