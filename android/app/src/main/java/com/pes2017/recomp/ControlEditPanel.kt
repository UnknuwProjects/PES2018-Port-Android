package com.pes2017.recomp

import android.app.Activity
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.widget.SwitchCompat
import kotlin.math.roundToInt

/**
 * The pad editor's own strip. Everything on it acts on whichever control is
 * selected; dragging and pinching happen on the control itself. Shared by the
 * match (pause > Edit controls) and Settings > Controls > Arrange, so both edit
 * the same controls.json the same way.
 *
 * The strip sits at the bottom, and moves to the top while a control in the
 * lower half is selected, so it never covers the control being edited.
 */
class ControlEditPanel(
    private val activity: Activity,
    private val root: FrameLayout,
    private val overlay: TouchOverlayView,
    private val onDone: () -> Unit,
) {
    private val view: View = activity.layoutInflater.inflate(R.layout.edit_panel, root, false)
    private val title: TextView = view.findViewById(R.id.edit_title)
    private val size: SeekBar = view.findViewById(R.id.edit_size)
    private val opacity: SeekBar = view.findViewById(R.id.edit_opacity)
    private val visible: SwitchCompat = view.findViewById(R.id.edit_visible)
    private val toggle: SwitchCompat = view.findViewById(R.id.edit_toggle)
    private val snap: SwitchCompat = view.findViewById(R.id.edit_snap)
    /** What is left of the editor while nothing is selected: a hint, the combo adder, and the way out. */
    private val idle: View = LinearLayout(activity).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        setBackgroundColor(0xB3101418.toInt())
        val dp = activity.resources.displayMetrics.density
        setPadding((12 * dp).roundToInt(), (4 * dp).roundToInt(), (4 * dp).roundToInt(), (4 * dp).roundToInt())
        addView(TextView(activity).apply {
            setText(R.string.edit_pick_one)
            setTextColor(0xFFFFFFFF.toInt())
            textSize = 12f
        })
        addView(Button(activity).apply {
            setText(R.string.combo_add)
            textSize = 12f
            minWidth = 0
            minimumWidth = 0
            setOnClickListener { addCombo() }
        }, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { marginStart = (10 * dp).roundToInt() })
    }
    private val editCombo: Button = view.findViewById(R.id.edit_combo)
    private val deleteCombo: Button = view.findViewById(R.id.edit_delete_combo)
    private val resetOne: Button = view.findViewById(R.id.edit_reset_one)

    /** Reset this / Reset all / Done: top right, on screen for the whole edit. */
    private val actions: View = LinearLayout(activity).apply {
        orientation = LinearLayout.HORIZONTAL
        val dp = activity.resources.displayMetrics.density
        setPadding((4 * dp).roundToInt(), (4 * dp).roundToInt(), (4 * dp).roundToInt(), (4 * dp).roundToInt())
        for (id in intArrayOf(R.id.edit_reset_one, R.id.edit_reset_all, R.id.edit_done)) {
            val button = view.findViewById<Button>(id)
            (button.parent as ViewGroup).removeView(button)
            button.textSize = 12f
            button.minWidth = 0
            button.minimumWidth = 0
            addView(button, LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { marginStart = (6 * dp).roundToInt() })
        }
    }

    companion object {
        /**
         * A pad key as the editor's dialogs understand it. The combo
         * picker is a multi-choice dialog: it ticks with DPAD_CENTER
         * and cancels with BACK, and a pad's A/B are neither, so
         * without this the combo editor could not be driven -- or
         * even left -- from the pad that opened it.
         */
        fun editorKey(event: KeyEvent): KeyEvent {
            val mapped = when (event.keyCode) {
                KeyEvent.KEYCODE_BUTTON_A -> KeyEvent.KEYCODE_DPAD_CENTER
                KeyEvent.KEYCODE_BUTTON_B -> KeyEvent.KEYCODE_BACK
                else -> return event
            }
            return KeyEvent(
                event.downTime, event.eventTime, event.action, mapped,
                event.repeatCount, event.metaState, event.deviceId,
                event.scanCode, event.flags, event.source,
            )
        }
    }

    private var current: ControlElement? = null
    private var attached = false
    private var atTop = false

    init {
        size.max = 100
        opacity.max = 100
        size.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                if (!fromUser) return
                val element = current ?: return
                val (smallest, largest) = ControlLayout.sizeRange(element.kind)
                element.sizeDp = smallest + (largest - smallest) * (value / 100f)
                overlay.refresh()
            }

            override fun onStartTrackingTouch(bar: SeekBar) = Unit
            override fun onStopTrackingTouch(bar: SeekBar) {
                // Grown into a neighbour: step it aside.
                current?.let { overlay.keepApart(it) }
                save()
            }
        })
        opacity.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                if (!fromUser) return
                val element = current ?: return
                element.alpha = (value / 100f).coerceIn(0.05f, 1f)
                overlay.refresh()
            }

            override fun onStartTrackingTouch(bar: SeekBar) = Unit
            override fun onStopTrackingTouch(bar: SeekBar) = save()
        })
        visible.setOnCheckedChangeListener { _, checked ->
            val element = current ?: return@setOnCheckedChangeListener
            if (element.visible == checked) return@setOnCheckedChangeListener
            element.visible = checked
            if (checked) overlay.keepApart(element)
            overlay.refresh()
            save()
        }
        toggle.setOnCheckedChangeListener { _, checked ->
            val element = current ?: return@setOnCheckedChangeListener
            element.toggle = checked
            save()
        }
        snap.setOnCheckedChangeListener { _, checked -> overlay.snapToGrid = checked }
        actions.findViewById<Button>(R.id.edit_reset_one).setOnClickListener {
            val element = current ?: return@setOnClickListener
            overlay.layout.reset(element.id)
            overlay.layout.find(element.id)?.let { overlay.keepApart(it) }
            overlay.select(overlay.layout.find(element.id))
            overlay.refresh()
            save()
        }
        actions.findViewById<Button>(R.id.edit_reset_all).setOnClickListener {
            AlertDialog.Builder(activity)
                .setTitle(R.string.reset_all)
                .setMessage(R.string.reset_all_explained)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.reset) { _, _ ->
                    overlay.layout.resetAll()
                    overlay.select(null)
                    overlay.refresh()
                    save()
                }
                .show()
        }
        actions.findViewById<Button>(R.id.edit_done).setOnClickListener { onDone() }
        editCombo.setOnClickListener {
            val element = current ?: return@setOnClickListener
            pickCombo(element.value, element.comboOrder) { value, order ->
                if (overlay.layout.updateCombo(element, value, order)) {
                    overlay.refresh()
                    show(element)
                    save()
                }
            }
        }
        deleteCombo.setOnClickListener {
            val element = current ?: return@setOnClickListener
            AlertDialog.Builder(activity)
                .setTitle(R.string.combo_delete)
                .setMessage(
                    activity.getString(
                        R.string.combo_delete_explained,
                        ControlLayout.labelFor(element, overlay.playStation),
                    ),
                )
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.combo_delete) { _, _ ->
                    if (overlay.layout.removeCombo(element)) {
                        overlay.select(null)
                        overlay.refresh()
                        save()
                    }
                }
                .show()
        }
    }

    /** A new combo button, picked from the pad's buttons and dropped in clear of the rest. */
    private fun addCombo() {
        if (overlay.layout.combos().size >= ControlLayout.MAX_COMBOS) {
            android.widget.Toast.makeText(
                activity,
                activity.getString(R.string.combo_full, ControlLayout.MAX_COMBOS),
                android.widget.Toast.LENGTH_LONG,
            ).show()
            return
        }
        pickCombo(PadButtons.QUICK_COMBO, PadButtons.QUICK_ORDER) { value, order ->
            val element = overlay.layout.addCombo(value, order) ?: return@pickCombo
            overlay.select(element)
            overlay.refresh()
            save()
        }
    }

    /**
     * Pick two to four buttons for a combo. The names follow the pad model
     * on show; the neutral button is the quick pick (sprint + pressure),
     * and saving with the wrong count says so instead of closing.
     */
    private fun pickCombo(
        initial: Int,
        initialOrder: List<String>,
        onPicked: (Int, List<String>) -> Unit,
    ) {
        val choices = PadButtons.comboChoices
        val names = choices.map { it.name(overlay.playStation) }.toTypedArray()
        val checked = BooleanArray(choices.size) { initial and choices[it].value != 0 }
        // Pick order for the label: first ticked, first named. Unticking
        // drops a button from the order; ticking it again puts it last.
        val order = PadButtons.orderFor(initial, initialOrder).toMutableList()
        // AlertDialog drops the multi-choice list when a message is set, which
        // left this dialog with only the quick pick. The hint travels in a
        // custom title above the choices instead, as in PatchesActivity.
        val pad = (20 * activity.resources.displayMetrics.density).toInt()
        val header = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad, pad, 0)
        }
        header.addView(TextView(activity, null, 0, R.style.DialogTitle).apply {
            text = activity.getString(R.string.combo_pick_title)
        })
        header.addView(TextView(activity, null, 0, R.style.DialogBody).apply {
            text = activity.getString(R.string.combo_pick_hint)
            setPadding(0, (6 * activity.resources.displayMetrics.density).toInt(), 0, 0)
        })
        lateinit var dialog: AlertDialog
        fun refreshSave() {
            var value = 0
            for (i in choices.indices) if (checked[i]) value = value or choices[i].value
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).isEnabled =
                PadButtons.isComboValue(value)
        }
        dialog = AlertDialog.Builder(activity)
            .setCustomTitle(header)
            .setMultiChoiceItems(names, checked) { _, which, isChecked ->
                checked[which] = isChecked
                if (isChecked) order.add(choices[which].id) else order.remove(choices[which].id)
                refreshSave()
            }
            .setNegativeButton(R.string.cancel, null)
            .setNeutralButton(
                activity.getString(
                    R.string.combo_quick,
                    PadButtons.labelFor(PadButtons.QUICK_COMBO, overlay.playStation, PadButtons.QUICK_ORDER),
                ),
                null,
            )
            .setPositiveButton(R.string.combo_save, null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                for (i in choices.indices) {
                    checked[i] = PadButtons.QUICK_COMBO and choices[i].value != 0
                    dialog.listView.setItemChecked(i, checked[i])
                }
                order.clear()
                order.addAll(PadButtons.QUICK_ORDER)
                refreshSave()
            }
            refreshSave()
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                var value = 0
                for (i in choices.indices) if (checked[i]) value = value or choices[i].value
                if (!PadButtons.isComboValue(value)) {
                    android.widget.Toast.makeText(
                        activity, R.string.combo_pick_count, android.widget.Toast.LENGTH_SHORT,
                    ).show()
                    return@setOnClickListener
                }
                dialog.dismiss()
                onPicked(value, order.toList())
            }
        }
        dialog.show()
    }

    private fun save() = overlay.layout.save(activity)

    fun attach() {
        if (attached) return
        root.addView(view, params(top = false))
        root.addView(
            actions,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END,
            ),
        )
        root.addView(
            idle,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL,
            ),
        )
        atTop = false
        attached = true
        show(null)
    }

    fun detach() {
        if (!attached) return
        root.removeView(view)
        root.removeView(idle)
        root.removeView(actions)
        attached = false
    }

    private fun params(top: Boolean) = FrameLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        if (top) Gravity.TOP else Gravity.BOTTOM,
    )

    fun show(element: ControlElement?) {
        current = element
        // Only a selected control has anything to adjust; until then the strip stays out of the way.
        view.visibility = if (element == null) View.GONE else View.VISIBLE
        idle.visibility = if (element == null) View.VISIBLE else View.GONE
        // A combo has no default place to reset to; it has its own edit and delete.
        val combo = element != null && ControlLayout.isCombo(element)
        resetOne.isEnabled = element != null && !combo
        editCombo.visibility = if (combo) View.VISIBLE else View.GONE
        deleteCombo.visibility = if (combo) View.VISIBLE else View.GONE
        val wantTop = element != null && element.yFrac > 0.55f
        if (attached && wantTop != atTop) {
            view.layoutParams = params(wantTop)
            atTop = wantTop
        }
        if (element == null) {
            title.setText(R.string.edit_pick_one)
            size.isEnabled = false
            opacity.isEnabled = false
            visible.isEnabled = false
            toggle.visibility = View.VISIBLE
            toggle.isEnabled = false
            return
        }
        title.text = activity.getString(R.string.edit_selected, ControlLayout.labelFor(element, overlay.playStation))
        size.isEnabled = true
        opacity.isEnabled = true
        visible.isEnabled = true
        val supportsToggle = element.kind == ControlKind.BUTTON || element.kind == ControlKind.TRIGGER
        // The d-pad reads one finger as four directions, so a held direction
        // would stick: it has no toggle at all, and no switch to offer one.
        if (element.kind == ControlKind.DPAD && element.toggle) {
            element.toggle = false
            save()
        }
        toggle.visibility = if (element.kind == ControlKind.DPAD) View.GONE else View.VISIBLE
        toggle.isEnabled = supportsToggle
        val (smallest, largest) = ControlLayout.sizeRange(element.kind)
        size.progress = (((element.sizeDp - smallest) / (largest - smallest)) * 100f)
            .roundToInt().coerceIn(0, 100)
        opacity.progress = (element.alpha * 100f).roundToInt().coerceIn(0, 100)
        visible.isChecked = element.visible
        toggle.isChecked = element.toggle
    }
}
