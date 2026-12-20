package com.pes2017.recomp

/**
 * The guest pad's buttons as one catalogue, shared by the touch combo
 * buttons and the physical-pad mapping so both speak the same values.
 *
 * A choice's [Choice.value] is what an element or a mapping target carries:
 * the guest button bit for an ordinary button, or one of the two trigger
 * flags for L2/R2 -- the triggers are analog on the guest pad, so they have
 * no bit of their own and ride above the button mask instead. A combo is
 * simply the OR of two to four choices' values; [guestMask] and the trigger
 * tests split it back apart where the state is pushed.
 */
object PadButtons {

    /** Carried in a value when the left trigger is part of it. */
    const val LEFT_TRIGGER_FLAG = 0x10000

    /** Carried in a value when the right trigger is part of it. */
    const val RIGHT_TRIGGER_FLAG = 0x20000

    /** One guest button a player can pick. [combo] is false for the d-pad. */
    data class Choice(
        val id: String,
        val value: Int,
        val xbox: String,
        val playStation: String,
        val combo: Boolean = true,
    ) {
        fun name(playStationNames: Boolean): String = if (playStationNames) playStation else xbox
    }

    /**
     * Every guest button, in the order the pickers list them: the actions,
     * the shoulders, the stick clicks, the menu pair, then the d-pad (a
     * mapping target, but never part of a touch combo -- a direction held
     * by a combo button would fight the cross and the stick).
     */
    val choices: List<Choice> = listOf(
        Choice("a", NativeBridge.A, "A", "CROSS"),
        Choice("b", NativeBridge.B, "B", "CIRCLE"),
        Choice("x", NativeBridge.X, "X", "SQUARE"),
        Choice("y", NativeBridge.Y, "Y", "TRIANGLE"),
        Choice("lb", NativeBridge.LB, "LB", "L1"),
        Choice("rb", NativeBridge.RB, "RB", "R1"),
        Choice("lt", LEFT_TRIGGER_FLAG, "LT", "L2"),
        Choice("rt", RIGHT_TRIGGER_FLAG, "RT", "R2"),
        Choice("l3", NativeBridge.L3, "L3", "L3"),
        Choice("r3", NativeBridge.R3, "R3", "R3"),
        Choice("start", NativeBridge.START, "START", "START"),
        Choice("back", NativeBridge.BACK, "SELECT", "SELECT"),
        Choice("up", NativeBridge.UP, "D-UP", "D-UP", combo = false),
        Choice("down", NativeBridge.DOWN, "D-DOWN", "D-DOWN", combo = false),
        Choice("left", NativeBridge.LEFT, "D-LEFT", "D-LEFT", combo = false),
        Choice("right", NativeBridge.RIGHT, "D-RIGHT", "D-RIGHT", combo = false),
    )

    /** The choices a touch combo may be built from. */
    val comboChoices: List<Choice> = choices.filter { it.combo }

    fun byId(id: String): Choice? = choices.firstOrNull { it.id == id }

    /** The guest button bits in [value], with the trigger flags taken out. */
    fun guestMask(value: Int): Int = value and (LEFT_TRIGGER_FLAG or RIGHT_TRIGGER_FLAG).inv()

    fun holdsLeftTrigger(value: Int): Boolean = value and LEFT_TRIGGER_FLAG != 0

    fun holdsRightTrigger(value: Int): Boolean = value and RIGHT_TRIGGER_FLAG != 0

    /** The choices present in [value], in catalogue order. */
    fun presentIn(value: Int): List<Choice> = choices.filter { value and it.value != 0 }

    /**
     * The ids in [value], in [order] where it names them (the order the
     * player picked them), catalogue order for the rest. Ids not in the
     * value, repeats and unknown ids drop out.
     */
    fun orderFor(value: Int, order: List<String>): List<String> {
        val present = presentIn(value)
        val picked = order.distinct().filter { id -> present.any { it.id == id } }
        return picked + present.map { it.id }.filter { it !in picked }
    }

    /**
     * "R1+X" for a combo (or a mapping target), in the active model's
     * names and the player's pick order when [order] carries one. A
     * single button is just its name; nothing is an empty label.
     */
    fun labelFor(value: Int, playStationNames: Boolean, order: List<String> = emptyList()): String =
        orderFor(value, order).joinToString("+") { byId(it)!!.name(playStationNames) }

    /** A touch combo holds two to four buttons, and nothing outside the catalogue. */
    fun isComboValue(value: Int): Boolean {
        val present = presentIn(value)
        if (present.size !in 2..4) return false
        if (present.any { !it.combo }) return false
        // No stray bits: the value is exactly the choices it names.
        return present.fold(0) { acc, choice -> acc or choice.value } == value
    }

    /** The quick pick in the combo dialog: sprint and pressure together. */
    val QUICK_COMBO: Int = NativeBridge.RB or NativeBridge.X

    /** The quick pick's label order: sprint first, as it reads. */
    val QUICK_ORDER: List<String> = listOf("rb", "x")
}
