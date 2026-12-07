package com.pes2017.recomp

import android.content.Context
import org.json.JSONObject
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
    )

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
                        .put("assignments", rows),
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
