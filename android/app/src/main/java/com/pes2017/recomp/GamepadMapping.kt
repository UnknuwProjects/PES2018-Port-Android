package com.pes2017.recomp

import android.content.Context
import android.view.MotionEvent
import org.json.JSONObject
import kotlin.math.abs
import java.io.File

/**
 * A physical pad's own mapping: which physical source drives each guest
 * button, kept per device so Stik 1 and Stik 2 can differ and a pad keeps
 * its mapping between sessions.
 *
 * The rows are the guest buttons (PadButtons.choices); the value is a
 * physical source id from [sources]. Two guest rows may share one source:
 * that is the combo -- pressing it holds both buttons, the same OR the
 * touch combos use. A guest row may also be left unassigned ("").
 *
 * Profiles live in one json file in the app's folder, not in preferences:
 * the mapping screen runs in the launcher's process and the match in its
 * own, and a file read fresh is the one thing both always agree on.
 */
object GamepadMapping {

    /** One thing a physical pad can send that a guest button can be bound to. */
    data class Source(val id: String, val choiceId: String, val analog: Boolean = false) {
        /** The source's name in the active model; analog triggers say so. */
        fun name(playStationNames: Boolean, analogWord: String): String {
            val base = PadButtons.byId(choiceId)?.name(playStationNames) ?: id.uppercase()
            return if (analog) "$base ($analogWord)" else base
        }
    }

    /**
     * Every bindable physical source. The triggers appear twice: as the
     * digital L2/R2 keys some pads send, and as the analog axes most send.
     * The d-pad sources cover both the keys and the hat some pads report.
     */
    val sources: List<Source> = listOf(
        Source("a", "a"), Source("b", "b"), Source("x", "x"), Source("y", "y"),
        Source("lb", "lb"), Source("rb", "rb"),
        Source("l2", "lt"), Source("r2", "rt"),
        Source("lt_axis", "lt", analog = true), Source("rt_axis", "rt", analog = true),
        Source("l3", "l3"), Source("r3", "r3"),
        Source("start", "start"), Source("back", "back"),
        Source("up", "up"), Source("down", "down"),
        Source("left", "left"), Source("right", "right"),
    )

    fun sourceById(id: String): Source? = sources.firstOrNull { it.id == id }

    /** The physical source a key event is, or null when it is no pad button. */
    fun sourceForKey(keyCode: Int): String? = when (keyCode) {
        android.view.KeyEvent.KEYCODE_BUTTON_A -> "a"
        android.view.KeyEvent.KEYCODE_BUTTON_B -> "b"
        android.view.KeyEvent.KEYCODE_BUTTON_X -> "x"
        android.view.KeyEvent.KEYCODE_BUTTON_Y -> "y"
        android.view.KeyEvent.KEYCODE_BUTTON_L1 -> "lb"
        android.view.KeyEvent.KEYCODE_BUTTON_R1 -> "rb"
        android.view.KeyEvent.KEYCODE_BUTTON_L2 -> "l2"
        android.view.KeyEvent.KEYCODE_BUTTON_R2 -> "r2"
        android.view.KeyEvent.KEYCODE_BUTTON_THUMBL -> "l3"
        android.view.KeyEvent.KEYCODE_BUTTON_THUMBR -> "r3"
        android.view.KeyEvent.KEYCODE_BUTTON_START, android.view.KeyEvent.KEYCODE_MENU -> "start"
        android.view.KeyEvent.KEYCODE_BUTTON_SELECT -> "back"
        android.view.KeyEvent.KEYCODE_DPAD_UP -> "up"
        android.view.KeyEvent.KEYCODE_DPAD_DOWN -> "down"
        android.view.KeyEvent.KEYCODE_DPAD_LEFT -> "left"
        android.view.KeyEvent.KEYCODE_DPAD_RIGHT -> "right"
        else -> null
    }

    /**
     * Whether two device names are the same physical pad. A DualShock
     * arrives as two devices -- "Wireless Controller" for the buttons
     * and "Wireless Controller Touchpad" for the pad surface -- and
     * which one the mapping screen lists is not always the one the
     * button press arrives on, so a press-to-bind that demanded the
     * listed device id never heard the press.
     */
    fun samePad(selectedName: String?, eventName: String?): Boolean {
        fun base(name: String?): String =
            (name ?: "").trim().removeSuffix(" Touchpad").trim().lowercase()
        val a = base(selectedName)
        val b = base(eventName)
        return a.isNotEmpty() && a == b
    }

    /** The mapping a pad starts with: itself, triggers on their axes. */
    fun defaultAssignments(): Map<String, String> = PadButtons.choices.associate { choice ->
        choice.id to when (choice.id) {
            "lt" -> "lt_axis"
            "rt" -> "rt_axis"
            else -> choice.id
        }
    }

    /**
     * One device's profile. [preferredPlayer] is 0 for "first free slot",
     * or 1/2 for the player this pad should take when it is free.
     */
    data class Profile(
        val deviceKey: String,
        var deviceName: String = "",
        var preferredPlayer: Int = 0,
        val assignments: MutableMap<String, String> = defaultAssignments().toMutableMap(),
        var axes: StickAxes = StickAxes(),
    )

    /**
     * Which physical axis drives each stick direction, and whether it is
     * flipped. "auto" is the layout pads normally report: X/Y on the left,
     * Z/RZ on the right with RX/RY when a pad reports those instead. A
     * named axis is read as-is, so a pad that swaps or crosses its axes
     * can be put right. Guest rows are "lx", "ly", "rx", "ry".
     */
    data class StickAxes(
        var leftX: String = "auto",
        var leftY: String = "auto",
        var rightX: String = "auto",
        var rightY: String = "auto",
        var invertLeftX: Boolean = false,
        var invertLeftY: Boolean = false,
        var invertRightX: Boolean = false,
        var invertRightY: Boolean = false,
    ) {
        fun choice(guest: String): String = when (guest) {
            "lx" -> leftX
            "ly" -> leftY
            "rx" -> rightX
            else -> rightY
        }

        fun setChoice(guest: String, value: String) {
            when (guest) {
                "lx" -> leftX = value
                "ly" -> leftY = value
                "rx" -> rightX = value
                else -> rightY = value
            }
        }

        fun inverted(guest: String): Boolean = when (guest) {
            "lx" -> invertLeftX
            "ly" -> invertLeftY
            "rx" -> invertRightX
            else -> invertRightY
        }

        fun setInverted(guest: String, value: Boolean) {
            when (guest) {
                "lx" -> invertLeftX = value
                "ly" -> invertLeftY = value
                "rx" -> invertRightX = value
                else -> invertRightY = value
            }
        }
    }

    /** Every axis a stick direction can be bound to, auto first. */
    val axisChoices: List<String> = listOf("auto", "x", "y", "z", "rz", "rx", "ry")

    private fun axisConstant(choice: String): Int? = when (choice) {
        "x" -> MotionEvent.AXIS_X
        "y" -> MotionEvent.AXIS_Y
        "z" -> MotionEvent.AXIS_Z
        "rz" -> MotionEvent.AXIS_RZ
        "rx" -> MotionEvent.AXIS_RX
        "ry" -> MotionEvent.AXIS_RY
        else -> null
    }

    /** The stick axes in force for [profile]; unknown choices fall back to auto. */
    fun resolveAxes(profile: Profile?): StickAxes {
        val axes = profile?.axes?.copy() ?: StickAxes()
        for (guest in listOf("lx", "ly", "rx", "ry")) {
            if (axes.choice(guest) !in axisChoices) axes.setChoice(guest, "auto")
        }
        return axes
    }

    /** Past this a right-stick pair is the one being pushed. */
    const val RIGHT_STICK_PAIR_THRESHOLD = 0.25f

    /**
     * Which pair of axes a pad's right stick actually moves, remembered
     * between events. Some pads report both pairs and move only RX/RY,
     * leaving Z/RZ a steady zero; keying auto on presence alone left
     * those sticks dead. The pair that moves past the threshold wins
     * and stays chosen while both rest, so a gentle push after a firm
     * one still reads; the other pair takes over when it moves and
     * this one does not, or when it moves clearly harder, so a
     * drifting unused pair cannot hold the stick hostage.
     */
    class RightStickPair {
        /** True while RX/RY is the pair in use; Z/RZ until RX/RY moves. */
        var useRxRy: Boolean = false
            private set

        fun reset() {
            useRxRy = false
        }

        /**
         * Feed one event's two pairs (and whether the pad reports each
         * at all); returns the pair now in use, true for RX/RY.
         */
        fun update(
            z: Float, rz: Float, rx: Float, ry: Float,
            hasZPair: Boolean, hasRxPair: Boolean,
        ): Boolean {
            if (!hasZPair && hasRxPair) {
                useRxRy = true
                return useRxRy
            }
            if (!hasRxPair) {
                useRxRy = false
                return useRxRy
            }
            val zPush = maxOf(abs(z), abs(rz))
            val rxPush = maxOf(abs(rx), abs(ry))
            val chosenPush = if (useRxRy) rxPush else zPush
            val otherPush = if (useRxRy) zPush else rxPush
            if (otherPush > RIGHT_STICK_PAIR_THRESHOLD &&
                (chosenPush <= RIGHT_STICK_PAIR_THRESHOLD ||
                    otherPush > chosenPush + RIGHT_STICK_PAIR_THRESHOLD)
            ) {
                useRxRy = !useRxRy
            }
            return useRxRy
        }
    }

    /**
     * The guest stick values (lx, ly, rx, ry) for one motion event.
     * [read] gives a physical axis with its dead zone already taken out;
     * [has] says whether the pad reports an axis at all. Auto's right
     * stick reads whichever pair [pair] has settled on -- the pair that
     * moves, not merely the pair that exists -- so the caller keeps one
     * [RightStickPair] per pad and passes it every event. The guest's
     * sticks point up where Android's point down, so verticals are
     * negated, and an inverted direction flips once more.
     */
    fun stickValues(
        axes: StickAxes,
        has: (Int) -> Boolean,
        read: (Int) -> Float,
        pair: RightStickPair = RightStickPair(),
    ): FloatArray {
        // Both pairs are read every event, whichever is in use, or the
        // moving one could never be noticed. A named axis still wins
        // for its own direction; the pair only decides auto.
        val useRxRy = pair.update(
            read(MotionEvent.AXIS_Z), read(MotionEvent.AXIS_RZ),
            read(MotionEvent.AXIS_RX), read(MotionEvent.AXIS_RY),
            hasZPair = has(MotionEvent.AXIS_Z) || has(MotionEvent.AXIS_RZ),
            hasRxPair = has(MotionEvent.AXIS_RX) || has(MotionEvent.AXIS_RY),
        )
        fun value(guest: String, auto: Int, fallback: Int?): Float {
            val named = axisConstant(axes.choice(guest))
            val raw = when {
                named != null -> read(named)
                fallback != null && useRxRy -> read(fallback)
                else -> read(auto)
            }
            val up = if (guest == "ly" || guest == "ry") -raw else raw
            return if (axes.inverted(guest)) -up else up
        }
        return floatArrayOf(
            value("lx", MotionEvent.AXIS_X, null),
            value("ly", MotionEvent.AXIS_Y, null),
            value("rx", MotionEvent.AXIS_Z, MotionEvent.AXIS_RX),
            value("ry", MotionEvent.AXIS_RZ, MotionEvent.AXIS_RY),
        )
    }

    /** The axes as plain values for the profile file. */
    fun axesToMap(axes: StickAxes): Map<String, Any> = mapOf(
        "lx" to axes.leftX, "ly" to axes.leftY,
        "rx" to axes.rightX, "ry" to axes.rightY,
        "lx_invert" to axes.invertLeftX, "ly_invert" to axes.invertLeftY,
        "rx_invert" to axes.invertRightX, "ry_invert" to axes.invertRightY,
    )

    /**
     * The axes from plain values: anything missing, mistyped or unknown
     * is the default, so a profile written before axes existed -- or by
     * a newer build -- still loads as itself.
     */
    fun axesFromMap(values: Map<String, Any?>): StickAxes {
        val axes = StickAxes()
        for (guest in listOf("lx", "ly", "rx", "ry")) {
            val choice = values[guest] as? String
            if (choice != null && choice in axisChoices) axes.setChoice(guest, choice)
            axes.setInverted(guest, values["${guest}_invert"] as? Boolean ?: false)
        }
        return axes
    }

    /**
     * The assignments in force for [profile]: the defaults, with the
     * profile's own rows over them. Rows naming a guest button or a source
     * this build does not know are ignored rather than half-applied; an
     * empty source is a deliberate unassignment and stays.
     */
    fun resolveAssignments(profile: Profile?): Map<String, String> {
        val resolved = defaultAssignments().toMutableMap()
        if (profile != null) {
            for ((guest, source) in profile.assignments) {
                if (PadButtons.byId(guest) == null) continue
                if (source.isNotEmpty() && sourceById(source) == null) continue
                resolved[guest] = source
            }
        }
        return resolved
    }

    /** What the guest sees: button mask and the two trigger values. */
    data class PadState(val buttons: Int, val leftTrigger: Int, val rightTrigger: Int)

    /**
     * The guest state for one pad: every guest row whose source is held
     * contributes its button (two rows on one source is the combo), and a
     * trigger row bound to an axis passes that axis through as analog,
     * while one bound to a key is simply fully down.
     */
    fun stateFor(
        assignments: Map<String, String>,
        heldSources: Set<String>,
        leftAnalog: Int,
        rightAnalog: Int,
    ): PadState {
        var buttons = 0
        var leftTrigger = 0
        var rightTrigger = 0
        for (choice in PadButtons.choices) {
            val source = assignments[choice.id] ?: continue
            if (source.isEmpty()) continue
            val analogValue = when (source) {
                "lt_axis" -> leftAnalog
                "rt_axis" -> rightAnalog
                else -> null
            }
            if (analogValue != null && (choice.id == "lt" || choice.id == "rt")) {
                // A trigger on an axis is analog, below the held threshold too.
                if (choice.id == "lt") leftTrigger = maxOf(leftTrigger, analogValue)
                else rightTrigger = maxOf(rightTrigger, analogValue)
                continue
            }
            if (source !in heldSources) continue
            buttons = buttons or PadButtons.guestMask(choice.value)
            if (PadButtons.holdsLeftTrigger(choice.value)) leftTrigger = 255
            if (PadButtons.holdsRightTrigger(choice.value)) rightTrigger = 255
        }
        return PadState(buttons, leftTrigger, rightTrigger)
    }

    /**
     * How a device is recognised next time: Android's own descriptor when
     * it gives one, else its name and ids. Two identical pads share a
     * descriptor on some phones and so share a profile; that is the best
     * the platform offers, and their mappings are then the same anyway.
     */
    fun deviceKey(descriptor: String?, name: String, vendorId: Int, productId: Int): String =
        descriptor?.takeIf { it.isNotBlank() } ?: "$name|$vendorId|$productId"

    // ---- the file -----------------------------------------------------------

    private const val FILE_NAME = "gamepad_profiles.json"

    fun profilesFile(context: Context): File = File(context.filesDir, FILE_NAME)

    /** Every saved profile by device key; an unreadable file is no profiles. */
    fun loadAll(context: Context): MutableMap<String, Profile> {
        val profiles = mutableMapOf<String, Profile>()
        try {
            val file = profilesFile(context)
            if (!file.exists()) return profiles
            val root = JSONObject(file.readText())
            val array = root.optJSONArray("profiles") ?: return profiles
            for (i in 0 until array.length()) {
                val item = array.optJSONObject(i) ?: continue
                val key = item.optString("device")
                if (key.isEmpty()) continue
                val profile = Profile(
                    deviceKey = key,
                    deviceName = item.optString("name"),
                    preferredPlayer = item.optInt("player", 0).coerceIn(0, 2),
                )
                val rows = item.optJSONObject("assignments")
                if (rows != null) {
                    val keys = rows.keys()
                    while (keys.hasNext()) {
                        val guest = keys.next()
                        profile.assignments[guest] = rows.optString(guest)
                    }
                }
                val axes = item.optJSONObject("axes")
                if (axes != null) {
                    val values = mutableMapOf<String, Any?>()
                    val keys = axes.keys()
                    while (keys.hasNext()) {
                        val name = keys.next()
                        values[name] = axes.opt(name)
                    }
                    profile.axes = axesFromMap(values)
                }
                profiles[key] = profile
            }
        } catch (_: Throwable) {
            // A mapping file that cannot be read must not stop a match:
            // every pad falls back to its defaults.
        }
        return profiles
    }

    /** Writes every profile, beside-and-moved like the control layout. */
    fun saveAll(context: Context, profiles: Map<String, Profile>) {
        try {
            val array = org.json.JSONArray()
            for (profile in profiles.values) {
                val rows = JSONObject()
                for ((guest, source) in profile.assignments) rows.put(guest, source)
                array.put(
                    JSONObject()
                        .put("device", profile.deviceKey)
                        .put("name", profile.deviceName)
                        .put("player", profile.preferredPlayer)
                        .put("assignments", rows)
                        .put("axes", JSONObject(axesToMap(profile.axes))),
                )
            }
            val text = JSONObject().put("version", 1).put("profiles", array).toString(2)
            val file = profilesFile(context)
            val temporary = File(context.filesDir, "$FILE_NAME.part")
            temporary.writeText(text)
            if (!temporary.renameTo(file)) {
                file.writeText(text)
                temporary.delete()
            }
        } catch (_: Throwable) {
            // A mapping that cannot be saved is a small loss; crashing
            // over it would be a large one.
        }
    }
}
