package com.pes2017.recomp

import android.content.Context
import android.hardware.input.InputManager
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import kotlin.math.roundToInt

/**
 * Stik 1 / Stik 2 mapping, in the pause panel's navy and cyan: pick the
 * pad, see the device it is, and each guest button with the physical
 * source that drives it. Tap a row and press the button on the pad to
 * bind it, or pick from the list when pressing is awkward. Two guest
 * rows on one physical button is a combo -- it holds both.
 *
 * Profiles are per device (GamepadMapping) and saved as they change; the
 * match reads them again when it resumes behind this screen.
 */
class GamepadMappingActivity : LocalizedActivity() {

    private lateinit var prefs: Prefs
    private lateinit var content: LinearLayout
    private var profiles: MutableMap<String, GamepadMapping.Profile> = mutableMapOf()
    private var pads: List<InputDevice> = emptyList()
    private var selected = 0

    /** The guest row waiting for a press-to-bind, or null. */
    private var waitingGuest: String? = null
    private var waitingDialog: AlertDialog? = null

    private val deviceListener = object : InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(deviceId: Int) = refreshPads()
        override fun onInputDeviceRemoved(deviceId: Int) = refreshPads()
        override fun onInputDeviceChanged(deviceId: Int) = refreshPads()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        prefs = Prefs(this)
        profiles = GamepadMapping.loadAll(this)
        val scroll = ScrollView(this).apply {
            setBackgroundColor(getColor(R.color.pes_panel_deep))
            isFillViewport = true
        }
        content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(12), dp(16), dp(16))
        }
        scroll.addView(
            content,
            ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ),
        )
        setContentView(scroll)
        applySystemBars(lightIcons = false)
        refreshPads()
    }

    override fun onResume() {
        super.onResume()
        val manager = getSystemService(Context.INPUT_SERVICE) as InputManager
        manager.registerInputDeviceListener(deviceListener, null)
        refreshPads()
    }

    override fun onPause() {
        val manager = getSystemService(Context.INPUT_SERVICE) as InputManager
        manager.unregisterInputDeviceListener(deviceListener)
        super.onPause()
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).roundToInt()

    /** The pads a match would number: external ones win over built-in controls. */
    private fun connectedPads(): List<InputDevice> {
        val found = mutableListOf<InputDevice>()
        for (id in InputDevice.getDeviceIds()) {
            val device = InputDevice.getDevice(id) ?: continue
            if (device.isVirtual) continue
            val joystick = device.sources and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK
            val gamepad = device.sources and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD
            if (joystick || gamepad) found.add(device)
        }
        val external = Build.VERSION.SDK_INT >= 29 && found.any { it.isExternal }
        return if (external) found.filter { it.isExternal } else found
    }

    private fun refreshPads() {
        pads = connectedPads()
        if (selected >= pads.size) selected = maxOf(0, pads.size - 1)
        rebuild()
    }

    private fun selectedDevice(): InputDevice? = pads.getOrNull(selected)

    private fun profileFor(device: InputDevice): GamepadMapping.Profile {
        val key = GamepadMapping.deviceKey(device.descriptor, device.name ?: "", device.vendorId, device.productId)
        val profile = profiles.getOrPut(key) { GamepadMapping.Profile(key) }
        profile.deviceName = device.name ?: ""
        return profile
    }

    private fun save() = GamepadMapping.saveAll(this, profiles)

    private fun rebuild() {
        if (!::content.isInitialized) return
        content.removeAllViews()
        content.addView(TextView(this).apply {
            setText(R.string.gamepad_mapping_title)
            setTextColor(getColor(R.color.pes_on_dark))
            textSize = 20f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        })
        content.addView(hint(R.string.gamepad_mapping_hint))

        if (pads.isEmpty()) {
            content.addView(TextView(this).apply {
                setText(R.string.gamepad_mapping_none)
                setTextColor(getColor(R.color.pes_panel_muted))
                textSize = 15f
                setPadding(0, dp(24), 0, 0)
            })
            return
        }

        // The Stik 1 / Stik 2 selector: the connected pads in order.
        val selector = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(12), 0, dp(4))
        }
        pads.forEachIndexed { index, _ ->
            selector.addView(chip(getString(R.string.gamepad_stik, index + 1), index == selected) {
                selected = index
                rebuild()
            })
        }
        content.addView(selector)

        val device = selectedDevice() ?: return
        val profile = profileFor(device)
        content.addView(TextView(this).apply {
            text = device.name ?: getString(R.string.gamepad_mapping_unknown)
            setTextColor(getColor(R.color.pes_cyan))
            textSize = 16f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setPadding(0, dp(6), 0, 0)
        })

        // Which player this pad takes when its slot is free.
        content.addView(sectionLabel(R.string.gamepad_player))
        val players = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val playerLabels = listOf(
            R.string.gamepad_player_auto, R.string.gamepad_player_1, R.string.gamepad_player_2,
        )
        playerLabels.forEachIndexed { player, label ->
            players.addView(chip(getString(label), profile.preferredPlayer == player) {
                profile.preferredPlayer = player
                save()
                rebuild()
            })
        }
        content.addView(players)
        content.addView(hint(R.string.gamepad_combo_hint))

        // One row per guest button: its name, and what drives it.
        val assignments = GamepadMapping.resolveAssignments(profile)
        for (choice in PadButtons.choices) {
            content.addView(row(choice, assignments[choice.id] ?: ""))
        }

        // The sticks: which axis drives each direction, and its flip.
        content.addView(sectionLabel(R.string.gamepad_sticks))
        content.addView(hint(R.string.gamepad_sticks_hint))
        content.addView(sectionLabel(R.string.gamepad_left_stick))
        content.addView(axisRow(profile, "lx", R.string.gamepad_left_stick, R.string.gamepad_axis_horizontal))
        content.addView(axisRow(profile, "ly", R.string.gamepad_left_stick, R.string.gamepad_axis_vertical))
        content.addView(sectionLabel(R.string.gamepad_right_stick))
        content.addView(axisRow(profile, "rx", R.string.gamepad_right_stick, R.string.gamepad_axis_horizontal))
        content.addView(axisRow(profile, "ry", R.string.gamepad_right_stick, R.string.gamepad_axis_vertical))

        content.addView(Button(this).apply {
            setText(R.string.gamepad_revert)
            setTextColor(getColor(R.color.pes_on_dark))
            setBackgroundColor(getColor(R.color.pes_panel_navy))
            setOnClickListener {
                profile.assignments.clear()
                profile.assignments.putAll(GamepadMapping.defaultAssignments())
                profile.preferredPlayer = 0
                profile.axes = GamepadMapping.StickAxes()
                save()
                rebuild()
            }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(16) }
        })
    }

    private fun row(choice: PadButtons.Choice, source: String): View {
        val playStation = prefs.playStationButtons
        return LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(getColor(R.color.pes_panel_navy))
            setPadding(dp(14), dp(10), dp(14), dp(10))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(4) }
            isClickable = true
            isFocusable = true
            addView(TextView(this@GamepadMappingActivity).apply {
                text = choice.name(playStation)
                setTextColor(getColor(R.color.pes_on_dark))
                textSize = 15f
                setTypeface(typeface, android.graphics.Typeface.BOLD)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            })
            addView(TextView(this@GamepadMappingActivity).apply {
                text = if (source.isEmpty()) {
                    getString(R.string.gamepad_unassigned)
                } else {
                    GamepadMapping.sourceById(source)?.name(
                        playStation, getString(R.string.gamepad_analog),
                    ) ?: source
                }
                setTextColor(getColor(R.color.pes_cyan))
                textSize = 15f
                setTypeface(typeface, android.graphics.Typeface.BOLD)
            })
            setOnClickListener { bindRow(choice) }
        }
    }

    /** One stick direction: its axis, and the flip toggle beside it. */
    private fun axisRow(
        profile: GamepadMapping.Profile,
        guest: String,
        stickRes: Int,
        labelRes: Int,
    ): View {
        val axes = GamepadMapping.resolveAxes(profile)
        return LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(getColor(R.color.pes_panel_navy))
            setPadding(dp(14), dp(6), dp(14), dp(6))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(4) }
            isClickable = true
            isFocusable = true
            addView(TextView(this@GamepadMappingActivity).apply {
                setText(labelRes)
                setTextColor(getColor(R.color.pes_on_dark))
                textSize = 15f
                setTypeface(typeface, android.graphics.Typeface.BOLD)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            })
            addView(TextView(this@GamepadMappingActivity).apply {
                text = axisLabel(axes.choice(guest))
                setTextColor(getColor(R.color.pes_cyan))
                textSize = 15f
                setTypeface(typeface, android.graphics.Typeface.BOLD)
                setPadding(0, 0, dp(12), 0)
            })
            addView(chip(getString(R.string.gamepad_axis_invert), axes.inverted(guest)) {
                profile.axes.setInverted(guest, !axes.inverted(guest))
                save()
                rebuild()
            }.apply {
                (layoutParams as LinearLayout.LayoutParams).marginEnd = 0
            })
            setOnClickListener { pickAxis(profile, guest, stickRes, labelRes) }
        }
    }

    private fun axisLabel(choice: String): String =
        if (choice == "auto") getString(R.string.gamepad_axis_auto) else choice.uppercase()

    private fun pickAxis(
        profile: GamepadMapping.Profile,
        guest: String,
        stickRes: Int,
        labelRes: Int,
    ) {
        val choices = GamepadMapping.axisChoices
        val labels = choices.map { axisLabel(it) }.toTypedArray()
        val current = GamepadMapping.resolveAxes(profile).choice(guest)
        AlertDialog.Builder(this)
            .setTitle(getString(stickRes) + " — " + getString(labelRes))
            .setSingleChoiceItems(labels, choices.indexOf(current)) { dialog, which ->
                profile.axes.setChoice(guest, choices[which])
                save()
                dialog.dismiss()
                rebuild()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    /** Tap a row: press the physical button, or fall back to the list. */
    private fun bindRow(choice: PadButtons.Choice) {
        val device = selectedDevice() ?: return
        val profile = profileFor(device)
        waitingGuest = choice.id
        val dialog = AlertDialog.Builder(this)
            .setTitle(choice.name(prefs.playStationButtons))
            .setMessage(R.string.gamepad_press_to_bind)
            .setPositiveButton(R.string.gamepad_pick_list) { _, _ ->
                waitingGuest = null
                waitingDialog = null
                pickFromList(choice, profile)
            }
            .setNeutralButton(R.string.gamepad_unassign) { _, _ ->
                waitingGuest = null
                waitingDialog = null
                profile.assignments[choice.id] = ""
                save()
                rebuild()
            }
            .setNegativeButton(R.string.cancel) { _, _ ->
                waitingGuest = null
                waitingDialog = null
            }
            .setOnCancelListener {
                waitingGuest = null
                waitingDialog = null
            }
            .create()
        waitingDialog = dialog
        dialog.show()
    }

    private fun pickFromList(choice: PadButtons.Choice, profile: GamepadMapping.Profile) {
        val playStation = prefs.playStationButtons
        val sources = GamepadMapping.sources
        val labels = (listOf(getString(R.string.gamepad_unassigned)) +
            sources.map { it.name(playStation, getString(R.string.gamepad_analog)) }).toTypedArray()
        val current = GamepadMapping.resolveAssignments(profile)[choice.id] ?: ""
        val checked = if (current.isEmpty()) 0 else sources.indexOfFirst { it.id == current } + 1
        AlertDialog.Builder(this)
            .setTitle(choice.name(playStation))
            .setSingleChoiceItems(labels, checked) { dialog, which ->
                profile.assignments[choice.id] = if (which == 0) "" else sources[which - 1].id
                save()
                dialog.dismiss()
                rebuild()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun finishBind(source: String) {
        val guest = waitingGuest ?: return
        val device = selectedDevice() ?: return
        waitingGuest = null
        waitingDialog?.dismiss()
        waitingDialog = null
        profileFor(device).assignments[guest] = source
        save()
        rebuild()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (waitingGuest != null && event.action == KeyEvent.ACTION_DOWN) {
            val fromPad = event.source and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD ||
                event.source and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK ||
                event.source and InputDevice.SOURCE_DPAD == InputDevice.SOURCE_DPAD
            val source = GamepadMapping.sourceForKey(event.keyCode)
            if (fromPad && source != null &&
                (selectedDevice() == null || event.deviceId == selectedDevice()?.id)
            ) {
                finishBind(source)
                return true
            }
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (waitingGuest != null &&
            event.source and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK &&
            (selectedDevice() == null || event.deviceId == selectedDevice()?.id)
        ) {
            val lt = maxOf(
                event.getAxisValue(MotionEvent.AXIS_LTRIGGER),
                event.getAxisValue(MotionEvent.AXIS_BRAKE),
            )
            val rt = maxOf(
                event.getAxisValue(MotionEvent.AXIS_RTRIGGER),
                event.getAxisValue(MotionEvent.AXIS_GAS),
            )
            when {
                lt > 0.7f -> { finishBind("lt_axis"); return true }
                rt > 0.7f -> { finishBind("rt_axis"); return true }
            }
            // A pad that reports its d-pad only as a hat has no d-pad
            // keys to press; the hat binds the same sources.
            val hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X)
            val hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
            when {
                hatX < -0.5f -> { finishBind("left"); return true }
                hatX > 0.5f -> { finishBind("right"); return true }
                hatY < -0.5f -> { finishBind("up"); return true }
                hatY > 0.5f -> { finishBind("down"); return true }
            }
        }
        return super.dispatchGenericMotionEvent(event)
    }

    private fun chip(label: String, chosen: Boolean, onTap: () -> Unit): Button =
        Button(this).apply {
            text = label
            textSize = 14f
            minWidth = 0
            minimumWidth = 0
            if (chosen) {
                setBackgroundColor(getColor(R.color.pes_cyan))
                setTextColor(getColor(R.color.pes_panel_deep))
            } else {
                setBackgroundColor(getColor(R.color.pes_panel_navy))
                setTextColor(getColor(R.color.pes_on_dark))
            }
            setOnClickListener { onTap() }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { marginEnd = dp(8) }
        }

    private fun sectionLabel(textRes: Int): TextView = TextView(this).apply {
        setText(textRes)
        setTextColor(getColor(R.color.pes_panel_muted))
        textSize = 13f
        setTypeface(typeface, android.graphics.Typeface.BOLD)
        setPadding(0, dp(14), 0, dp(6))
    }

    private fun hint(textRes: Int): TextView = TextView(this).apply {
        setText(textRes)
        setTextColor(getColor(R.color.pes_panel_muted))
        textSize = 13f
        setPadding(0, dp(8), 0, dp(4))
    }
}
