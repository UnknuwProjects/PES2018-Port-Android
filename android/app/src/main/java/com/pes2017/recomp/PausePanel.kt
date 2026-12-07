package com.pes2017.recomp

import android.view.ContextThemeWrapper
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.SeekBar
import android.widget.TextView
import androidx.appcompat.widget.SwitchCompat
import androidx.core.content.ContextCompat
import java.io.File
import kotlin.math.roundToInt

/**
 * The pause panel: the match's own settings, in the game's own colours —
 * the deep navy of its menus, white flat rows, and the cyan bar it draws
 * under a chosen entry. It replaces the old pause list of dialogs.
 *
 * Two kinds of setting live here, and the panel keeps them apart. Controls
 * and the HUD level act at once, through the host. Everything on the
 * Graphics, Performance, Cheats and Testing pages is staged in a
 * [QuickGraphics.Values] and only leaves the panel through the footer's
 * "Apply & restart", because the renderer reads those settings once as a
 * run starts — the footer appears only while something staged differs.
 * The Performance page leads with a saver preset that stages the bundle
 * the Mali phones start from, in one tap.
 * The language, though it sits on the Controls page, is staged the same
 * way: it is the app's one global choice, stored by the launcher like
 * everything else staged here, and the whole app comes back in it.
 *
 * The panel is a plain view on the game screen's root (the control
 * editor's pattern), so it pauses nothing by itself: the host pairs
 * [Host] calls with `nativeSetPaused`, and the panel only reports.
 */
class PausePanel(
    private val activity: GameActivity,
    private val root: FrameLayout,
    private val prefs: Prefs,
    private val host: Host,
) {
    /** What the panel asks of the screen around it; GameActivity answers. */
    interface Host {
        /** Close the panel and let the match run again. */
        fun panelResume()

        /** Ask whether the match really ends; the panel stays open behind the question. */
        fun panelConfirmQuit()

        /** Close the panel into the pad editor, which holds the pause itself. */
        fun panelEditControls()

        /** Send the staged values to the launcher and start the match again. */
        fun panelApplyRestart(values: QuickGraphics.Values)

        fun panelSetTouchControls(on: Boolean)
        fun panelSetGamepad(on: Boolean)

        /** The on-screen pad's button names changed under it. */
        fun panelButtonStyleChanged()

        /** The HUD level changed; its readout follows at once. */
        fun panelHudLevelChanged()

        /** Play a macro, or stop the one playing (developer tools). */
        fun panelMacroPressed()

        /** Open the launcher's driver screen; the panel stays open and paused behind it. */
        fun panelOpenDriver()

        /** Open the Stik 1 / Stik 2 mapping screen; the panel stays open and paused behind it. */
        fun panelOpenGamepadMapping()
    }

    private companion object {
        const val TAB_GRAPHICS = 0
        const val TAB_PERFORMANCE = 1
        const val TAB_CONTROLS = 2
        const val TAB_DRIVER = 3
        const val TAB_CHEATS = 4
        const val TAB_TESTING = 5

        // The saver preset's bundle: the settings DeviceProfile starts
        // every Mali phone from, with the 30 fps / frame generation
        // pairing made explicit so the preset is complete on any phone.
        const val SAVER_SCENE = 60
        const val SAVER_FPS = 30
    }

    private val view: View by lazy { inflate() }
    private lateinit var card: View
    private lateinit var resumeButton: Button
    private lateinit var applyButton: Button
    private lateinit var footerNote: TextView
    private val tabButtons = mutableListOf<Button>()
    private val tabPages = mutableListOf<View>()

    // Staged (restart-only) widgets.
    private lateinit var saverButton: Button
    private lateinit var presetGroup: RadioGroup
    private lateinit var presetCustom: TextView
    private val tierButtons = mutableListOf<RadioButton>()
    private lateinit var scaleLabel: TextView
    private lateinit var scaleBar: SeekBar
    private lateinit var sceneLabel: TextView
    private lateinit var sceneBar: SeekBar
    private lateinit var sharpLabel: TextView
    private lateinit var sharpBar: SeekBar
    private lateinit var fpsLabel: TextView
    private lateinit var fpsBar: SeekBar
    private lateinit var textureLabel: TextView
    private lateinit var textureBar: SeekBar
    private lateinit var ballLabel: TextView
    private lateinit var ballBar: SeekBar
    private lateinit var languageGroup: RadioGroup
    private lateinit var crowdGroup: RadioGroup
    private lateinit var testingCrowdReducedSwitch: SwitchCompat
    private lateinit var testingGpuDynResSwitch: SwitchCompat
    private lateinit var testingCpuAffinitySwitch: SwitchCompat
    private lateinit var testingDisplayPacingSwitch: SwitchCompat
    private lateinit var testingBindlessSwitch: SwitchCompat
    private lateinit var stagedSwitches: Map<SwitchCompat, (QuickGraphics.Values, Boolean) -> Unit>

    /** The crowd levels on the Graphics page, in CrowdMode's order. */
    private val crowdIds = listOf(
        R.id.panel_crowd_full, R.id.panel_crowd_reduced, R.id.panel_crowd_off,
    )

    /** The language choices on the Controls page, in AppLanguage's order. */
    private val languageIds = listOf(
        R.id.panel_language_system, R.id.panel_language_id, R.id.panel_language_en,
        R.id.panel_language_es, R.id.panel_language_pt,
    )

    /** The preset row, weakest first; the middle three are the detected tiers. */
    private val presetNames = listOf(
        DeviceProfile.PRESET_POTATO, DeviceProfile.Tier.LOW.name,
        DeviceProfile.Tier.MEDIUM.name, DeviceProfile.Tier.HIGH.name,
        DeviceProfile.PRESET_MAXED,
    )

    private var values: QuickGraphics.Values = QuickGraphics.Values.from(prefs)
    private var quiet = false
    private var tab = TAB_GRAPHICS

    var isOpen = false
        private set

    private fun inflate(): View {
        // Under the panel's own overlay, so the widgets' accents come out in
        // the game's cyan instead of the game theme's gold.
        val themed = ContextThemeWrapper(activity, R.style.ThemeOverlay_PES17_PausePanel)
        val panel = LayoutInflater.from(themed).inflate(R.layout.pause_panel, root, false)
        card = panel.findViewById(R.id.pause_card)
        resumeButton = panel.findViewById(R.id.pause_resume)
        applyButton = panel.findViewById(R.id.pause_apply)
        footerNote = panel.findViewById(R.id.pause_footer_note)

        resumeButton.setOnClickListener { host.panelResume() }
        panel.findViewById<Button>(R.id.pause_close).setOnClickListener { host.panelResume() }
        panel.findViewById<Button>(R.id.pause_quit).setOnClickListener { host.panelConfirmQuit() }
        applyButton.setOnClickListener { host.panelApplyRestart(values) }
        // A tap on the dimmed match outside the card is a way out; the card
        // itself is clickable, so taps on it stop there.
        panel.setOnClickListener { host.panelResume() }

        listOf(
            R.id.panel_tab_btn_graphics, R.id.panel_tab_btn_performance, R.id.panel_tab_btn_controls,
            R.id.panel_tab_btn_driver, R.id.panel_tab_btn_cheats, R.id.panel_tab_btn_testing,
        ).forEach { tabButtons.add(panel.findViewById(it)) }
        listOf(
            R.id.panel_page_graphics, R.id.panel_page_performance, R.id.panel_page_controls,
            R.id.panel_page_driver, R.id.panel_page_cheats, R.id.panel_page_testing,
        ).forEach { tabPages.add(panel.findViewById(it)) }
        tabButtons.forEachIndexed { index, button -> button.setOnClickListener { selectTab(index) } }

        bindStaged(panel)
        bindLive(panel)
        return panel
    }

    // ---- staged pages -----------------------------------------------------

    private fun bindStaged(panel: View) {
        presetGroup = panel.findViewById(R.id.panel_preset)
        presetCustom = panel.findViewById(R.id.panel_preset_custom)
        listOf(
            R.id.panel_preset_potato, R.id.panel_preset_low, R.id.panel_preset_medium,
            R.id.panel_preset_high, R.id.panel_preset_maxed,
        ).forEach { tierButtons.add(panel.findViewById(it)) }
        tierButtons.forEachIndexed { i, button ->
            button.setOnClickListener {
                if (quiet) return@setOnClickListener
                val mali = DeviceProfile.isMali(
                    try { DeviceProfile.detect(activity, prefs).specs.gpu } catch (_: Throwable) { "" },
                )
                val name = presetNames[i]
                val p = when (name) {
                    DeviceProfile.PRESET_POTATO, DeviceProfile.PRESET_MAXED ->
                        DeviceProfile.extremePreset(name)
                    else -> DeviceProfile.preset(DeviceProfile.Tier.valueOf(name), mali)
                }
                values.scene = p.sceneScalePercent; values.scale = p.renderScale
                values.crowd = p.crowd
                values.msaa = p.multisampling; values.fsr = p.fsr; values.fps = p.fpsLimit
                values.frameGeneration = p.frameGeneration; values.lowMemory = p.lowMemory
                values.heat = p.heatScale; values.loadScale = p.loadScale
                values.prewarm = p.prewarmAllShaders
                values.preset = name
                refreshStaged()
            }
        }

        // The saver preset stages its bundle like any other staged edit;
        // it is no tier, so the preset line goes Custom, exactly as a
        // hand change through touched() would leave it.
        saverButton = panel.findViewById(R.id.panel_saver)
        saverButton.setOnClickListener {
            if (quiet) return@setOnClickListener
            values.scene = SAVER_SCENE
            values.heat = true
            values.loadScale = true
            values.prewarm = true
            values.fps = SAVER_FPS
            values.frameGeneration = true
            values.preset = DeviceProfile.PRESET_CUSTOM
            refreshStaged()
        }

        scaleLabel = panel.findViewById(R.id.panel_scale_label)
        scaleBar = panel.findViewById(R.id.panel_scale)
        sceneLabel = panel.findViewById(R.id.panel_scene_label)
        sceneBar = panel.findViewById(R.id.panel_scene)
        sharpLabel = panel.findViewById(R.id.panel_sharp_label)
        sharpBar = panel.findViewById(R.id.panel_sharp)
        fpsLabel = panel.findViewById(R.id.panel_fps_label)
        fpsBar = panel.findViewById(R.id.panel_fps)
        textureLabel = panel.findViewById(R.id.panel_texture_label)
        textureBar = panel.findViewById(R.id.panel_texture)
        ballLabel = panel.findViewById(R.id.panel_ball_label)
        ballBar = panel.findViewById(R.id.panel_ball)

        bindBar(scaleBar) {
            values.scale = it + 1
            scaleLabel.text = scaleLabelText()
            sceneLabel.text = sceneLabelText()
            sceneBar.isEnabled = values.scale == 1
            touched()
        }
        bindBar(sceneBar) { values.scene = 50 + it * 5; sceneLabel.text = sceneLabelText(); touched() }
        bindBar(sharpBar) { values.fsrSharpness = it / 10f; sharpLabel.text = activity.getString(R.string.fsr_sharp, values.fsrSharpness); touched() }
        bindBar(fpsBar) { values.fps = 30 + it * 5; fpsLabel.text = activity.getString(R.string.qg_fps, values.fps); touched() }
        bindBar(textureBar) {
            values.textureBudgetMB = if (it == 0) 0 else it * 128
            textureLabel.text = textureText(it); touched()
        }
        bindBar(ballBar) { values.ballScale = 100 + it * 10; ballLabel.text = activity.getString(R.string.ball_scale, values.ballScale); touched() }

        stagedSwitches = mapOf(
            panel.findViewById<SwitchCompat>(R.id.panel_msaa) to { v: QuickGraphics.Values, on: Boolean -> v.msaa = on },
            panel.findViewById<SwitchCompat>(R.id.panel_fsr) to { v: QuickGraphics.Values, on: Boolean -> v.fsr = on },
            panel.findViewById<SwitchCompat>(R.id.panel_framegen) to { v: QuickGraphics.Values, on: Boolean -> v.frameGeneration = on },
            panel.findViewById<SwitchCompat>(R.id.panel_widescreen) to { v: QuickGraphics.Values, on: Boolean -> v.widescreen = on },
            panel.findViewById<SwitchCompat>(R.id.panel_fill) to { v: QuickGraphics.Values, on: Boolean -> v.fillScreen = on },
            panel.findViewById<SwitchCompat>(R.id.panel_heat) to { v: QuickGraphics.Values, on: Boolean -> v.heat = on },
            panel.findViewById<SwitchCompat>(R.id.panel_load) to { v: QuickGraphics.Values, on: Boolean -> v.loadScale = on },
            panel.findViewById<SwitchCompat>(R.id.panel_hint) to { v: QuickGraphics.Values, on: Boolean -> v.perfHint = on },
            panel.findViewById<SwitchCompat>(R.id.panel_lowmem) to { v: QuickGraphics.Values, on: Boolean -> v.lowMemory = on },
            panel.findViewById<SwitchCompat>(R.id.panel_prewarm) to { v: QuickGraphics.Values, on: Boolean -> v.prewarm = on },
        )
        stagedSwitches.forEach { (switch, set) ->
            switch.setOnCheckedChangeListener { _, on -> if (!quiet) { set(values, on); touched() } }
        }

        // The crowd's three levels, on the Graphics page. A preset sets it,
        // so moving it by hand touches the preset like any picture setting.
        crowdGroup = panel.findViewById(R.id.panel_crowd)
        crowdGroup.setOnCheckedChangeListener { _, id ->
            if (quiet) return@setOnCheckedChangeListener
            val index = crowdIds.indexOf(id)
            if (index >= 0) {
                values.crowd = CrowdMode.values()[index]
                touched()
            }
        }

        // The Testing tab: one master switch per smoothness feature, staged
        // behind Apply & restart like the picture settings but no preset's
        // business, so flipping one only refreshes the footer. Later
        // features add their switch beside this one the same way.
        testingCrowdReducedSwitch = panel.findViewById(R.id.panel_testing_crowd_reduced)
        testingCrowdReducedSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingCrowdReduced = on
                refreshFooter()
            }
        }
        testingGpuDynResSwitch = panel.findViewById(R.id.panel_testing_gpu_dynres)
        testingGpuDynResSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingGpuDynRes = on
                refreshFooter()
            }
        }
        testingCpuAffinitySwitch = panel.findViewById(R.id.panel_testing_cpu_affinity)
        testingCpuAffinitySwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingCpuAffinity = on
                refreshFooter()
            }
        }
        testingDisplayPacingSwitch = panel.findViewById(R.id.panel_testing_display_pacing)
        testingDisplayPacingSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingDisplayPacing = on
                refreshFooter()
            }
        }
        testingBindlessSwitch = panel.findViewById(R.id.panel_testing_bindless)
        testingBindlessSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingBindless = on
                refreshFooter()
            }
        }

        // The language is staged like the picture settings, not live like
        // the rest of its page -- and staging it is not a picture change,
        // so it refreshes the footer without touching the preset.
        languageGroup = panel.findViewById(R.id.panel_language)
        languageGroup.setOnCheckedChangeListener { _, id ->
            if (quiet) return@setOnCheckedChangeListener
            val index = languageIds.indexOf(id)
            if (index >= 0) {
                values.language = AppLanguage.values()[index].stored
                refreshFooter()
            }
        }
    }

    private fun bindBar(bar: SeekBar, onUser: (Int) -> Unit) {
        bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(seek: SeekBar, value: Int, fromUser: Boolean) {
                if (fromUser && !quiet) onUser(value)
            }

            override fun onStartTrackingTouch(seek: SeekBar) = Unit
            override fun onStopTrackingTouch(seek: SeekBar) = Unit
        })
    }

    private fun textureText(step: Int): String =
        if (step == 0) activity.getString(R.string.texture_budget_auto)
        else activity.getString(R.string.texture_budget, step * 128)

    private fun scaleLabelText(): String {
        val size = ResolutionLabels.internal(values.scale)
        return activity.getString(R.string.qg_scale, values.scale, size.width, size.height)
    }

    private fun sceneLabelText(): String {
        val size = ResolutionLabels.scene(values.scale, values.scene)
        val label = if (ResolutionLabels.sceneApplies(values.scale)) {
            R.string.qg_scene
        } else {
            R.string.qg_scene_unused
        }
        return activity.getString(label, values.scene, size.width, size.height)
    }

    /** A staged control moved by hand: the preset no longer describes the values. */
    private fun touched() {
        if (values.preset != DeviceProfile.PRESET_CUSTOM) {
            values.preset = DeviceProfile.PRESET_CUSTOM
            quiet = true
            presetGroup.clearCheck()
            quiet = false
            presetCustom.visibility = View.VISIBLE
        }
        refreshFooter()
    }

    /** Push the staged values into every staged widget, quietly. */
    private fun refreshStaged() {
        quiet = true
        presetNames.forEachIndexed { i, name -> tierButtons[i].isChecked = values.preset == name }
        presetCustom.visibility =
            if (values.preset == DeviceProfile.PRESET_CUSTOM) View.VISIBLE else View.GONE
        scaleBar.progress = values.scale - 1
        scaleLabel.text = scaleLabelText()
        sceneBar.progress = (values.scene - 50) / 5
        sceneBar.isEnabled = values.scale == 1
        sceneLabel.text = sceneLabelText()
        sharpBar.progress = (values.fsrSharpness * 10f).roundToInt()
        sharpLabel.text = activity.getString(R.string.fsr_sharp, values.fsrSharpness)
        fpsBar.progress = (values.fps - 30) / 5
        fpsLabel.text = activity.getString(R.string.qg_fps, values.fps)
        textureBar.progress = if (values.textureBudgetMB <= 0) 0 else (values.textureBudgetMB / 128).coerceIn(1, 15)
        textureLabel.text = textureText(textureBar.progress)
        ballBar.progress = (values.ballScale - 100) / 10
        ballLabel.text = activity.getString(R.string.ball_scale, values.ballScale)
        val byField = listOf(
            values.msaa, values.fsr, values.frameGeneration, values.widescreen, values.fillScreen,
            values.heat, values.loadScale, values.perfHint, values.lowMemory,
            values.prewarm,
        )
        stagedSwitches.keys.zip(byField).forEach { (switch, on) -> switch.isChecked = on }
        crowdGroup.check(crowdIds[values.crowd.ordinal])
        testingCrowdReducedSwitch.isChecked = values.testingCrowdReduced
        testingGpuDynResSwitch.isChecked = values.testingGpuDynRes
        testingCpuAffinitySwitch.isChecked = values.testingCpuAffinity
        testingDisplayPacingSwitch.isChecked = values.testingDisplayPacing
        testingBindlessSwitch.isChecked = values.testingBindless
        languageGroup.check(languageIds[AppLanguage.fromStored(values.language).ordinal])
        quiet = false
        refreshFooter()
    }

    private fun refreshFooter() {
        val dirty = !values.sameAs(prefs)
        applyButton.visibility = if (dirty) View.VISIBLE else View.GONE
        footerNote.text = if (dirty) activity.getString(R.string.panel_restart_pending) else ""
        refreshSaver()
    }

    /** True while the staged values are exactly the saver preset's bundle. */
    private fun saverMatches(): Boolean =
        values.scene == SAVER_SCENE && values.fps == SAVER_FPS && values.frameGeneration &&
            values.heat && values.loadScale && values.prewarm

    /**
     * The saver button wears the chosen tab's treatment — the cyan bar
     * with navy words — while the staged values are its bundle, and its
     * resting button face otherwise. Nothing is stored about the preset:
     * the match is read off the values every time the footer refreshes,
     * so any hand change unmatches it on its own.
     */
    private fun refreshSaver() {
        if (saverMatches()) {
            saverButton.setBackgroundResource(R.drawable.bg_pause_tab_selected)
            saverButton.setTextColor(ContextCompat.getColor(activity, R.color.pes_panel_deep))
        } else {
            saverButton.setBackgroundResource(R.drawable.bg_pause_button)
            saverButton.setTextColor(ContextCompat.getColorStateList(activity, R.color.pause_button_text))
        }
    }

    // ---- live pages ---------------------------------------------------------

    private fun bindLive(panel: View) {
        val touch = panel.findViewById<SwitchCompat>(R.id.panel_touch)
        val gamepad = panel.findViewById<SwitchCompat>(R.id.panel_gamepad)
        val vibration = panel.findViewById<SwitchCompat>(R.id.panel_vibration)
        touch.setOnCheckedChangeListener { _, on -> if (!quiet) host.panelSetTouchControls(on) }
        gamepad.setOnCheckedChangeListener { _, on -> if (!quiet) host.panelSetGamepad(on) }
        vibration.setOnCheckedChangeListener { _, on -> if (!quiet) prefs.vibration = on }

        val styleGroup = panel.findViewById<RadioGroup>(R.id.panel_button_style)
        styleGroup.setOnCheckedChangeListener { _, id ->
            if (quiet) return@setOnCheckedChangeListener
            prefs.playStationButtons = id == R.id.panel_style_playstation
            host.panelButtonStyleChanged()
        }

        val hudGroup = panel.findViewById<RadioGroup>(R.id.panel_hud)
        val hudIds = listOf(R.id.panel_hud_off, R.id.panel_hud_minimal, R.id.panel_hud_normal, R.id.panel_hud_complete)
        hudGroup.setOnCheckedChangeListener { _, id ->
            if (quiet) return@setOnCheckedChangeListener
            val level = hudIds.indexOf(id)
            if (level >= 0) {
                prefs.hudLevel = level
                host.panelHudLevelChanged()
            }
        }

        panel.findViewById<Button>(R.id.panel_edit_controls).setOnClickListener { host.panelEditControls() }

        val macro = panel.findViewById<Button>(R.id.panel_macro)
        macro.setOnClickListener { host.panelMacroPressed() }

        panel.findViewById<Button>(R.id.panel_driver_open).setOnClickListener { host.panelOpenDriver() }
        panel.findViewById<Button>(R.id.panel_gamepad_mapping).setOnClickListener { host.panelOpenGamepadMapping() }
    }

    /** Live widgets read the stored values again each time the panel opens. */
    private fun refreshLive(panel: View) {
        quiet = true
        panel.findViewById<SwitchCompat>(R.id.panel_touch).isChecked = prefs.touchControls
        panel.findViewById<SwitchCompat>(R.id.panel_gamepad).isChecked = prefs.gamepadEnabled
        panel.findViewById<SwitchCompat>(R.id.panel_vibration).isChecked = prefs.vibration
        panel.findViewById<RadioGroup>(R.id.panel_button_style)
            .check(if (prefs.playStationButtons) R.id.panel_style_playstation else R.id.panel_style_xbox)
        val hudIds = listOf(R.id.panel_hud_off, R.id.panel_hud_minimal, R.id.panel_hud_normal, R.id.panel_hud_complete)
        panel.findViewById<RadioGroup>(R.id.panel_hud).check(hudIds[prefs.hudLevel])
        val macro = panel.findViewById<Button>(R.id.panel_macro)
        macro.visibility =
            if (prefs.developerTools || Macro.recording || Macro.playing) View.VISIBLE else View.GONE
        macro.setText(if (Macro.playing) R.string.macro_stop_play else R.string.macro_play)
        quiet = false

        // The driver in use, named the way the driver screen names it.
        val current = panel.findViewById<TextView>(R.id.panel_driver_current)
        val directory = prefs.driverDirectory
        current.text = if (directory.isEmpty()) {
            val description = try {
                if (NativeBridge.isLoaded()) NativeBridge.nativeDriverDescription() else ""
            } catch (_: Throwable) {
                ""
            }
            if (description.isEmpty()) activity.getString(R.string.driver_system)
            else activity.getString(R.string.driver_in_use, description)
        } else {
            val installed = try {
                DriverStore(activity).list().firstOrNull { it.directory.absolutePath == File(directory).absolutePath }
            } catch (_: Throwable) {
                null
            }
            activity.getString(
                R.string.driver_in_use,
                installed?.name ?: File(directory).name.ifEmpty { prefs.driverLibrary },
            )
        }
        panel.findViewById<View>(R.id.panel_driver_mali).visibility =
            if (prefs.maliSx2InUse) View.VISIBLE else View.GONE
    }

    // ---- open and close -----------------------------------------------------

    fun open() {
        if (isOpen) return
        val panel = view
        values = QuickGraphics.Values.from(prefs)
        refreshStaged()
        refreshLive(panel)
        selectTab(tab)
        if (panel.parent == null) {
            root.addView(
                panel,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                ),
            )
        }
        panel.visibility = View.VISIBLE
        isOpen = true
        // The card takes most of the screen but leaves the match visible at
        // its edges, as the game's own menus do.
        panel.post {
            if (root.width > 0 && root.height > 0) {
                val params = card.layoutParams as FrameLayout.LayoutParams
                params.width = (root.width * 0.8f).roundToInt()
                params.height = (root.height * 0.92f).roundToInt()
                card.layoutParams = params
            }
            resumeButton.requestFocus()
        }
    }

    fun close() {
        if (!isOpen) return
        view.visibility = View.GONE
        isOpen = false
    }

    private fun selectTab(index: Int) {
        tab = index
        tabPages.forEachIndexed { i, page -> page.visibility = if (i == index) View.VISIBLE else View.GONE }
        tabButtons.forEachIndexed { i, button ->
            if (i == index) {
                button.setBackgroundResource(R.drawable.bg_pause_tab_selected)
                button.setTextColor(ContextCompat.getColor(activity, R.color.pes_panel_deep))
            } else {
                button.setBackgroundColor(android.graphics.Color.TRANSPARENT)
                button.setTextColor(ContextCompat.getColor(activity, R.color.pes_on_dark))
            }
        }
    }
}
