package com.pes2017.recomp

import android.content.Intent
import android.graphics.Rect
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.ContextThemeWrapper
import android.view.KeyEvent
import android.view.LayoutInflater
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.os.Build
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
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
 * Two kinds of setting live here, and the panel keeps them apart. Most
 * act at once: a change previews in the running match through the host,
 * and the footer's Save stores it — no restart is asked for. The few the
 * renderer reads once as a run starts (internal resolution, MSAA, the
 * bindless table, the deep queue, the camera aspect, affinity, the
 * sampler, prewarm, low memory, the perf hint, the language) stay staged
 * in a [QuickGraphics.Values] behind the footer's separate
 * "Apply & restart", which appears only while one of those differs.
 * The Performance page leads with a saver preset that applies the bundle
 * the Mali phones start from, in one tap: its live half at once, its
 * restart half staged like any other.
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

        /** A live setting moved; the running match follows at once. */
        fun panelLivePreview(values: QuickGraphics.Values)

        /** Store the live settings (the footer's Save); no restart. */
        fun panelSaveLive(values: QuickGraphics.Values)

        fun panelSetTouchControls(on: Boolean)
        fun panelSetGamepad(on: Boolean)

        /** The on-screen pad's button names changed under it. */
        fun panelButtonStyleChanged()

        /** The HUD level changed; its readout follows at once. */
        fun panelHudLevelChanged()

        /** A colour-grade slider moved; the picture follows at once. */
        fun panelColorGradeChanged()

        /** A volume slider moved; the sound follows at once. */
        fun panelVolumeChanged()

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
        const val TAB_REPORT = 5
        const val TAB_COUNT = 6

        private val NAV_KEYS = setOf(
            KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN,
            KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT,
            KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_R1,
            KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B,
            KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER,
            KeyEvent.KEYCODE_NUMPAD_ENTER, KeyEvent.KEYCODE_ESCAPE,
            KeyEvent.KEYCODE_BACK,
        )
    }

    private val view: View by lazy { inflate() }
    private lateinit var card: View
    private lateinit var resumeButton: Button
    private lateinit var quitButton: Button
    private lateinit var closeButton: Button
    private lateinit var applyButton: Button
    private lateinit var saveButton: Button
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
    private lateinit var testingHudFitSwitch: SwitchCompat
    private lateinit var testingGuestCpuSwitch: SwitchCompat
    private lateinit var testingLeanBarriersSwitch: SwitchCompat
    private lateinit var testingDynResQualitySwitch: SwitchCompat
    private lateinit var testingAdaptiveSharpenSwitch: SwitchCompat
    private lateinit var testingFramegenLiteSwitch: SwitchCompat
    private lateinit var testingDeepQueueSwitch: SwitchCompat
    private lateinit var testingAmbientCullSwitch: SwitchCompat
    private lateinit var testingConstTrimSwitch: SwitchCompat
    private lateinit var testingUploadTrimSwitch: SwitchCompat
    private lateinit var stagedSwitches: Map<SwitchCompat, (QuickGraphics.Values, Boolean) -> Unit>
    private lateinit var widescreenSwitch: SwitchCompat
    private lateinit var fillSwitch: SwitchCompat
    private lateinit var lockFpsSwitch: SwitchCompat
    private lateinit var cheatFoulBar: SeekBar
    private lateinit var cheatOffsideBar: SeekBar
    private lateinit var cheatShotBar: SeekBar
    private lateinit var cheatTurboBar: SeekBar
    private lateinit var cheatFoulLabel: TextView
    private lateinit var cheatOffsideLabel: TextView
    private lateinit var cheatShotLabel: TextView
    private lateinit var cheatTurboLabel: TextView
    private lateinit var cheatSwitches: List<Pair<SwitchCompat, (QuickGraphics.Values, Boolean) -> Unit>>

    // The Master League save overlay, over the panel: funds and squad.
    private lateinit var mlOverlay: View
    private lateinit var mlTitle: TextView
    private lateinit var mlNote: TextView
    private lateinit var mlStatus: TextView
    private lateinit var mlSlotsScroll: ScrollView
    private lateinit var mlSlots: LinearLayout
    private lateinit var mlEdit: View
    private lateinit var mlEditTitle: TextView
    private lateinit var mlTransfer: EditText
    private lateinit var mlSalary: EditText
    private lateinit var mlSquadActions: View
    private lateinit var mlSquadTitle: TextView
    private lateinit var mlSquadButtons: List<Button>
    private lateinit var mlPlayerScroll: View
    private lateinit var mlPlayerTitle: TextView
    private lateinit var mlPlayerFields: LinearLayout
    private var mlPlayerBars: List<SeekBar> = emptyList()
    private lateinit var mlBack: Button
    private lateinit var mlApply: Button
    private var mlChosen: MlFunds.Slot? = null
    private var mlTeam: MlSquad.Team? = null
    private var mlPlayer: MlSquad.Player? = null
    private var mlSquadMode = false
    // 0 saves, 1 teams or figures, 2 squad actions, 3 players, 4 one player
    private var mlStep = 0

    // Live colour-grade widgets (Graphics page): stored and pushed to
    // the presenter the moment a slider moves, never staged.
    private lateinit var gradeBars: List<SeekBar>
    private lateinit var gradeLabels: List<TextView>
    // The bug-report page: a description, the preview, and the send button.
    private lateinit var reportNote: EditText
    private lateinit var reportPreview: TextView
    private lateinit var reportSend: Button
    private lateinit var reportShare: Button
    private var reportZip: File? = null
    private var reportZipNote = ""
    private lateinit var reportForm: Button
    private lateinit var reportDiscord: Button
    private lateinit var reportStatus: TextView
    private lateinit var reportProgress: ProgressBar
    private var reportBusy = false

    private lateinit var volumeBars: List<SeekBar>
    private lateinit var volumeLabels: List<TextView>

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
        DeviceProfile.PRESET_MAXED, DeviceProfile.PRESET_540P,
    )

    private var values: QuickGraphics.Values = QuickGraphics.Values.from(prefs)
    private var quiet = false
    private var tab = TAB_GRAPHICS

    /** The staged handler behind each slider, so a pad can step it too. */
    private val barHandlers = mutableMapOf<SeekBar, (Int) -> Unit>()

    /** Where the pad last was on each page, so L1/R1 comes back to it. */
    private val lastFocus = arrayOfNulls<View>(TAB_COUNT)

    // Stick navigation repeats while held, at a pace a menu can follow.
    // A steady hold sends no new motion events, so a ticker steps the
    // held direction itself; the pad only says what is held now.
    private var stickDirection = 0
    private var stickSteppedAt = 0L
    private var sliderDirection = 0
    private var sliderSteppedAt = 0L
    private var scrollPush = 0f
    private var scrollTickedAt = 0L
    private var scrollDeadzone = PanelNav.SCROLL_DEADZONE

    // The pad's right-stick pair, settled the same way the match
    // settles it: some pads report Z/RZ as a steady zero and move
    // RX/RY, and presence alone left this panel's stick dead.
    private val rightPair = GamepadMapping.RightStickPair()
    private var rightPairDeviceId = -1

    // When the pad last sent a motion event. A steady hold repeats
    // from the ticker, but only while the pad is still speaking: a
    // pad that goes quiet (let go, disconnected, focus lost) must
    // not keep stepping or scrolling on its last word forever.
    private var lastMotionAt = 0L
    private var navTickerArmed = false
    private val navHandler = Handler(Looper.getMainLooper())
    private val previewRunnable = Runnable { host.panelLivePreview(values) }
    private val navTicker = object : Runnable {
        override fun run() {
            navTickerArmed = false
            if (!isOpen) return
            val now = SystemClock.uptimeMillis()
            if (PanelNav.motionStale(lastMotionAt, now)) {
                stickDirection = PanelNav.NONE
                sliderDirection = 0
                scrollPush = 0f
                return
            }
            tickSticks(now)
            armNavTicker()
        }
    }

    /**
     * Post the ticker if it is not already posted. A chatty pad sends
     * motion events faster than the tick; re-posting on every one
     * pushed the tick back forever and the right stick never
     * scrolled, because scrolling only happens in the tick.
     */
    private fun armNavTicker() {
        if (stickDirection == PanelNav.NONE && sliderDirection == 0 && scrollPush == 0f) {
            navHandler.removeCallbacks(navTicker)
            navTickerArmed = false
            return
        }
        if (navTickerArmed) return
        navTickerArmed = true
        navHandler.postDelayed(navTicker, PanelNav.SCROLL_TICK_MS)
    }

    var isOpen = false
        private set

    private fun inflate(): View {
        // Under the panel's own overlay, so the widgets' accents come out in
        // the game's cyan instead of the game theme's gold.
        val themed = ContextThemeWrapper(activity, R.style.ThemeOverlay_PES17_PausePanel)
        val panel = LayoutInflater.from(themed).inflate(R.layout.pause_panel, root, false)
        card = panel.findViewById(R.id.pause_card)
        resumeButton = panel.findViewById(R.id.pause_resume)
        quitButton = panel.findViewById(R.id.pause_quit)
        closeButton = panel.findViewById(R.id.pause_close)
        applyButton = panel.findViewById(R.id.pause_apply)
        saveButton = panel.findViewById(R.id.pause_save)
        footerNote = panel.findViewById(R.id.pause_footer_note)

        resumeButton.setOnClickListener { host.panelResume() }
        closeButton.setOnClickListener { host.panelResume() }
        quitButton.setOnClickListener { host.panelConfirmQuit() }
        applyButton.setOnClickListener { host.panelApplyRestart(values) }
        saveButton.setOnClickListener {
            host.panelSaveLive(values)
            refreshFooter()
        }
        // A tap on the dimmed match outside the card is a way out; the card
        // itself is clickable, so taps on it stop there.
        panel.setOnClickListener { host.panelResume() }

        listOf(
            R.id.panel_tab_btn_graphics, R.id.panel_tab_btn_performance, R.id.panel_tab_btn_controls,
            R.id.panel_tab_btn_driver, R.id.panel_tab_btn_cheats,
            R.id.panel_tab_btn_report,
        ).forEach { tabButtons.add(panel.findViewById(it)) }
        listOf(
            R.id.panel_page_graphics, R.id.panel_page_performance, R.id.panel_page_controls,
            R.id.panel_page_driver, R.id.panel_page_cheats,
            R.id.panel_page_report,
        ).forEach { tabPages.add(panel.findViewById(it)) }
        tabButtons.forEachIndexed { index, button -> button.setOnClickListener { selectTab(index) } }

        bindStaged(panel)
        bindLive(panel)
        bindReport(panel)
        bindMlFunds(panel)
        prepareFocus(panel)
        return panel
    }

    // ---- staged pages -----------------------------------------------------

    private fun bindStaged(panel: View) {
        presetGroup = panel.findViewById(R.id.panel_preset)
        presetCustom = panel.findViewById(R.id.panel_preset_custom)
        listOf(
            R.id.panel_preset_potato, R.id.panel_preset_low, R.id.panel_preset_medium,
            R.id.panel_preset_high, R.id.panel_preset_maxed, R.id.panel_preset_540p,
        ).forEach { tierButtons.add(panel.findViewById(it)) }
        tierButtons.forEachIndexed { i, button ->
            button.setOnClickListener {
                if (quiet) return@setOnClickListener
                val mali = DeviceProfile.isMali(
                    try { DeviceProfile.detect(activity, prefs).specs.gpu } catch (_: Throwable) { "" },
                )
                val name = presetNames[i]
                val p = when (name) {
                    DeviceProfile.PRESET_POTATO, DeviceProfile.PRESET_MAXED, DeviceProfile.PRESET_540P ->
                        DeviceProfile.extremePreset(name)
                    else -> DeviceProfile.preset(DeviceProfile.Tier.valueOf(name), mali)
                }
                stagePreset(p)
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
            // The saver bundle is Low's, whole: every performance and
            // graphics setting Low decides, staged in one tap.
            stagePreset(DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true))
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
        fpsBar.max = DeviceProfile.FPS_SLIDER_MAX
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
        bindBar(sceneBar) { values.scene = ResolutionLabels.scenePercentForStep(it); sceneLabel.text = sceneLabelText(); touched() }
        bindBar(sharpBar) { values.fsrSharpness = it / 10f; sharpLabel.text = activity.getString(R.string.fsr_sharp, values.fsrSharpness); touched() }
        bindBar(fpsBar) { values.fps = DeviceProfile.fpsForSlider(it); fpsLabel.text = fpsLabelText(); touched() }
        bindBar(textureBar) {
            values.textureBudgetMB = if (it == 0) 0 else it * 128
            textureLabel.text = textureText(it); touched()
        }
        bindBar(ballBar) { values.ballScale = 100 + it * 10; ballLabel.text = activity.getString(R.string.ball_scale, values.ballScale); refreshFooter() }

        stagedSwitches = mapOf(
            panel.findViewById<SwitchCompat>(R.id.panel_msaa) to { v: QuickGraphics.Values, on: Boolean -> v.msaa = on },
            panel.findViewById<SwitchCompat>(R.id.panel_fsr) to { v: QuickGraphics.Values, on: Boolean -> v.fsr = on },
            panel.findViewById<SwitchCompat>(R.id.panel_framegen) to { v: QuickGraphics.Values, on: Boolean -> v.frameGeneration = on },
            panel.findViewById<SwitchCompat>(R.id.panel_heat) to { v: QuickGraphics.Values, on: Boolean -> v.heat = on },
            panel.findViewById<SwitchCompat>(R.id.panel_load) to { v: QuickGraphics.Values, on: Boolean -> v.loadScale = on },
            panel.findViewById<SwitchCompat>(R.id.panel_hint) to { v: QuickGraphics.Values, on: Boolean -> v.perfHint = on },
            panel.findViewById<SwitchCompat>(R.id.panel_lowmem) to { v: QuickGraphics.Values, on: Boolean -> v.lowMemory = on },
            panel.findViewById<SwitchCompat>(R.id.panel_prewarm) to { v: QuickGraphics.Values, on: Boolean -> v.prewarm = on },
            panel.findViewById<SwitchCompat>(R.id.panel_shadows) to { v: QuickGraphics.Values, on: Boolean -> v.shadows = on },
            panel.findViewById<SwitchCompat>(R.id.panel_player_detail) to { v: QuickGraphics.Values, on: Boolean -> v.playerDetailLow = on },
        )
        stagedSwitches.forEach { (switch, set) ->
            switch.setOnCheckedChangeListener { _, on -> if (!quiet) { set(values, on); touched() } }
        }
        // Display shape and lock FPS are no preset's business: the first
        // is how the picture meets the screen, the second rides on every
        // preset. Staging either refreshes the footer only.
        widescreenSwitch = panel.findViewById(R.id.panel_widescreen)
        widescreenSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) { values.widescreen = on; refreshFooter() }
        }
        fillSwitch = panel.findViewById(R.id.panel_fill)
        fillSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) { values.fillScreen = on; refreshFooter() }
        }
        lockFpsSwitch = panel.findViewById(R.id.panel_lock_fps)
        lockFpsSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) { values.lockFps = on; refreshFooter() }
        }

        // The match cheats: live like lock FPS, no preset's business.
        cheatSwitches = listOf(
            panel.findViewById<SwitchCompat>(R.id.panel_cheat_no_foul) to
                { v: QuickGraphics.Values, on: Boolean -> v.cheatNoFoul = on },
            panel.findViewById<SwitchCompat>(R.id.panel_cheat_no_offside) to
                { v: QuickGraphics.Values, on: Boolean -> v.cheatNoOffside = on },
            panel.findViewById<SwitchCompat>(R.id.panel_cheat_super_shot) to
                { v: QuickGraphics.Values, on: Boolean -> v.cheatSuperShot = on },
            panel.findViewById<SwitchCompat>(R.id.panel_cheat_hide_referee) to
                { v: QuickGraphics.Values, on: Boolean -> v.cheatHideReferee = on },
            panel.findViewById<SwitchCompat>(R.id.panel_cheat_hide_linesmen) to
                { v: QuickGraphics.Values, on: Boolean -> v.cheatHideLinesmen = on },
            panel.findViewById<SwitchCompat>(R.id.panel_cheat_turbo) to
                { v: QuickGraphics.Values, on: Boolean -> v.cheatTurbo = on },
        )
        cheatSwitches.forEach { (switch, set) ->
            switch.setOnCheckedChangeListener { _, on ->
                if (!quiet) { set(values, on); refreshFooter() }
            }
        }
        cheatFoulBar = panel.findViewById(R.id.panel_cheat_foul_bar)
        cheatOffsideBar = panel.findViewById(R.id.panel_cheat_offside_bar)
        cheatShotBar = panel.findViewById(R.id.panel_cheat_shot_bar)
        cheatTurboBar = panel.findViewById(R.id.panel_cheat_turbo_bar)
        cheatFoulLabel = panel.findViewById(R.id.panel_cheat_foul_label)
        cheatOffsideLabel = panel.findViewById(R.id.panel_cheat_offside_label)
        cheatShotLabel = panel.findViewById(R.id.panel_cheat_shot_label)
        cheatTurboLabel = panel.findViewById(R.id.panel_cheat_turbo_label)
        bindBar(cheatFoulBar) {
            values.cheatFoulChance = it
            cheatFoulLabel.text = activity.getString(R.string.panel_cheat_chance, it)
            refreshFooter()
        }
        bindBar(cheatOffsideBar) {
            values.cheatOffsideChance = it
            cheatOffsideLabel.text = activity.getString(R.string.panel_cheat_chance, it)
            refreshFooter()
        }
        bindBar(cheatShotBar) {
            values.cheatShotPower = 100 + it * 10
            cheatShotLabel.text =
                activity.getString(R.string.panel_cheat_shot_power, values.cheatShotPower)
            refreshFooter()
        }
        bindBar(cheatTurboBar) {
            values.cheatTurboRate = 2 + it
            cheatTurboLabel.text =
                activity.getString(R.string.panel_cheat_turbo_rate, values.cheatTurboRate)
            refreshFooter()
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
        // behind Apply & restart like the picture settings. A preset sets
        // every one of them (DeviceProfile), so flipping one by hand moves
        // off the preset and the line reads Custom, like any other setting
        // a preset decides. Later features add their switch beside this
        // one the same way.
        testingCrowdReducedSwitch = panel.findViewById(R.id.panel_testing_crowd_reduced)
        testingCrowdReducedSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingCrowdReduced = on
                touched()
            }
        }
        testingGpuDynResSwitch = panel.findViewById(R.id.panel_testing_gpu_dynres)
        testingGpuDynResSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingGpuDynRes = on
                touched()
            }
        }
        testingCpuAffinitySwitch = panel.findViewById(R.id.panel_testing_cpu_affinity)
        testingCpuAffinitySwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingCpuAffinity = on
                touched()
            }
        }
        testingDisplayPacingSwitch = panel.findViewById(R.id.panel_testing_display_pacing)
        testingDisplayPacingSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingDisplayPacing = on
                touched()
            }
        }
        testingBindlessSwitch = panel.findViewById(R.id.panel_testing_bindless)
        testingBindlessSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingBindless = on
                touched()
            }
        }
        testingHudFitSwitch = panel.findViewById(R.id.panel_testing_hud_fit)
        testingHudFitSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingHudFit = on
                touched()
            }
        }
        testingGuestCpuSwitch = panel.findViewById(R.id.panel_testing_guest_cpu)
        testingGuestCpuSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingGuestCpu = on
                touched()
            }
        }
        testingLeanBarriersSwitch = panel.findViewById(R.id.panel_testing_lean_barriers)
        testingLeanBarriersSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingLeanBarriers = on
                touched()
            }
        }
        testingDynResQualitySwitch = panel.findViewById(R.id.panel_testing_dynres_quality)
        testingDynResQualitySwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingDynResQuality = on
                touched()
            }
        }
        testingAdaptiveSharpenSwitch = panel.findViewById(R.id.panel_testing_adaptive_sharpen)
        testingAdaptiveSharpenSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingAdaptiveSharpen = on
                touched()
            }
        }
        testingFramegenLiteSwitch = panel.findViewById(R.id.panel_testing_framegen_lite)
        testingFramegenLiteSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingFramegenLite = on
                touched()
            }
        }
        testingDeepQueueSwitch = panel.findViewById(R.id.panel_testing_deep_queue)
        testingDeepQueueSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingDeepQueue = on
                touched()
            }
        }
        testingAmbientCullSwitch = panel.findViewById(R.id.panel_testing_ambient_cull)
        testingAmbientCullSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingAmbientCull = on
                touched()
            }
        }
        testingConstTrimSwitch = panel.findViewById(R.id.panel_testing_const_trim)
        testingConstTrimSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingConstTrim = on
                touched()
            }
        }
        testingUploadTrimSwitch = panel.findViewById(R.id.panel_testing_upload_trim)
        testingUploadTrimSwitch.setOnCheckedChangeListener { _, on ->
            if (!quiet) {
                values.testingUploadTrim = on
                touched()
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

    /** Stage a preset whole: every setting it decides, Testing tab included. */
    private fun stagePreset(p: DeviceProfile.Preset) {
        values.scene = p.sceneScalePercent; values.scale = p.renderScale
        values.resolutionScale = p.resolutionScale; values.crowd = p.crowd
        values.msaa = p.multisampling; values.fsr = p.fsr
        values.fsrSharpness = p.fsrSharpness; values.fps = p.fpsLimit
        values.frameGeneration = p.frameGeneration; values.lockFps = p.lockFps
        values.lowMemory = p.lowMemory; values.heat = p.heatScale
        values.loadScale = p.loadScale; values.prewarm = p.prewarmAllShaders
        values.perfHint = p.perfHint; values.textureBudgetMB = p.textureBudgetMB
        values.testingCrowdReduced = p.testingCrowdReduced
        values.testingGpuDynRes = p.gpuDynRes
        values.testingCpuAffinity = p.cpuAffinity
        values.testingDisplayPacing = p.displayPacing
        values.testingBindless = p.bindless
        values.testingHudFit = p.hudFit
        values.testingGuestCpu = p.guestCpu
        values.testingLeanBarriers = p.leanBarriers
        values.testingDynResQuality = p.dynResQuality
        values.testingAdaptiveSharpen = p.adaptiveSharpen
        values.testingFramegenLite = p.framegenLite
        values.testingDeepQueue = p.deepQueue
        values.testingAmbientCull = p.ambientCull
        values.testingConstTrim = p.constTrim
        values.testingUploadTrim = p.uploadTrim
        values.shadows = p.shadows; values.playerDetailLow = p.playerDetailLow
        values.prefer60Hz = p.prefer60Hz
    }

    private fun bindBar(bar: SeekBar, onUser: (Int) -> Unit) {
        barHandlers[bar] = onUser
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
        return activity.getString(label, ResolutionLabels.sceneEffectivePercent(values.scene), size.width, size.height)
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

    private fun fpsLabelText(): String =
        if (values.fps == DeviceProfile.FPS_UNLIMITED) activity.getString(R.string.qg_fps_unlimited)
        else activity.getString(R.string.qg_fps, values.fps)

    /** Push the staged values into every staged widget, quietly. */
    private fun refreshStaged() {
        quiet = true
        presetNames.forEachIndexed { i, name -> tierButtons[i].isChecked = values.preset == name }
        presetCustom.visibility =
            if (values.preset == DeviceProfile.PRESET_CUSTOM) View.VISIBLE else View.GONE
        scaleBar.progress = values.scale - 1
        scaleLabel.text = scaleLabelText()
        sceneBar.progress = ResolutionLabels.sceneStep(values.scene)
        sceneBar.isEnabled = values.scale == 1
        sceneLabel.text = sceneLabelText()
        sharpBar.progress = (values.fsrSharpness * 10f).roundToInt()
        sharpLabel.text = activity.getString(R.string.fsr_sharp, values.fsrSharpness)
        fpsBar.progress = DeviceProfile.sliderForFps(values.fps)
        fpsLabel.text = fpsLabelText()
        textureBar.progress = if (values.textureBudgetMB <= 0) 0 else (values.textureBudgetMB / 128).coerceIn(1, 15)
        textureLabel.text = textureText(textureBar.progress)
        ballBar.progress = (values.ballScale - 100) / 10
        ballLabel.text = activity.getString(R.string.ball_scale, values.ballScale)
        val byField = listOf(
            values.msaa, values.fsr, values.frameGeneration,
            values.heat, values.loadScale, values.perfHint, values.lowMemory,
            values.prewarm, values.shadows, values.playerDetailLow,
        )
        stagedSwitches.keys.zip(byField).forEach { (switch, on) -> switch.isChecked = on }
        widescreenSwitch.isChecked = values.widescreen
        fillSwitch.isChecked = values.fillScreen
        lockFpsSwitch.isChecked = values.lockFps
        cheatSwitches.map { it.first }.zip(
            listOf(
                values.cheatNoFoul, values.cheatNoOffside, values.cheatSuperShot,
                values.cheatHideReferee, values.cheatHideLinesmen, values.cheatTurbo,
            ),
        ).forEach { (switch, on) -> switch.isChecked = on }
        cheatFoulBar.progress = values.cheatFoulChance
        cheatFoulLabel.text =
            activity.getString(R.string.panel_cheat_chance, values.cheatFoulChance)
        cheatOffsideBar.progress = values.cheatOffsideChance
        cheatOffsideLabel.text =
            activity.getString(R.string.panel_cheat_chance, values.cheatOffsideChance)
        cheatShotBar.progress = (values.cheatShotPower - 100) / 10
        cheatShotLabel.text =
            activity.getString(R.string.panel_cheat_shot_power, values.cheatShotPower)
        cheatTurboBar.progress = values.cheatTurboRate - 2
        cheatTurboLabel.text =
            activity.getString(R.string.panel_cheat_turbo_rate, values.cheatTurboRate)
        crowdGroup.check(crowdIds[values.crowd.ordinal])
        testingCrowdReducedSwitch.isChecked = values.testingCrowdReduced
        testingGpuDynResSwitch.isChecked = values.testingGpuDynRes
        testingCpuAffinitySwitch.isChecked = values.testingCpuAffinity
        testingDisplayPacingSwitch.isChecked = values.testingDisplayPacing
        testingBindlessSwitch.isChecked = values.testingBindless
        testingHudFitSwitch.isChecked = values.testingHudFit
        testingGuestCpuSwitch.isChecked = values.testingGuestCpu
        testingLeanBarriersSwitch.isChecked = values.testingLeanBarriers
        testingDynResQualitySwitch.isChecked = values.testingDynResQuality
        testingAdaptiveSharpenSwitch.isChecked = values.testingAdaptiveSharpen
        testingFramegenLiteSwitch.isChecked = values.testingFramegenLite
        testingDeepQueueSwitch.isChecked = values.testingDeepQueue
        testingAmbientCullSwitch.isChecked = values.testingAmbientCull
        testingConstTrimSwitch.isChecked = values.testingConstTrim
        testingUploadTrimSwitch.isChecked = values.testingUploadTrim
        languageGroup.check(languageIds[AppLanguage.fromStored(values.language).ordinal])
        quiet = false
        refreshFooter()
    }

    private fun refreshFooter() {
        // Every value change funnels through here. Preview is debounced:
        // a slider drag otherwise sends every option and asks the display
        // for a new refresh rate at every step. Save only stores, and
        // Apply & restart appears for the restart-only few.
        navHandler.removeCallbacks(previewRunnable)
        navHandler.postDelayed(previewRunnable, 120)
        val liveDirty = !values.liveSameAs(prefs)
        val restartDirty = !values.restartSameAs(prefs)
        saveButton.visibility = if (liveDirty) View.VISIBLE else View.GONE
        applyButton.visibility = if (restartDirty) View.VISIBLE else View.GONE
        footerNote.text = when {
            liveDirty && restartDirty -> activity.getString(R.string.panel_both_pending)
            liveDirty -> activity.getString(R.string.panel_live_pending)
            restartDirty -> activity.getString(R.string.panel_restart_pending)
            else -> ""
        }
        refreshSaver()
        ensureFocusValid()
    }

    /** True while the staged values are exactly the saver preset's bundle. */
    private fun saverMatches(): Boolean {
        val p = DeviceProfile.preset(DeviceProfile.Tier.LOW, mali = true)
        return values.scene == p.sceneScalePercent && values.scale == p.renderScale &&
            values.resolutionScale == p.resolutionScale && values.crowd == p.crowd &&
            values.msaa == p.multisampling && values.fsr == p.fsr &&
            values.fsrSharpness == p.fsrSharpness && values.fps == p.fpsLimit &&
            values.frameGeneration == p.frameGeneration && values.lockFps == p.lockFps &&
            values.lowMemory == p.lowMemory && values.heat == p.heatScale &&
            values.loadScale == p.loadScale && values.prewarm == p.prewarmAllShaders &&
            values.perfHint == p.perfHint && values.textureBudgetMB == p.textureBudgetMB &&
            values.testingCrowdReduced == p.testingCrowdReduced &&
            values.testingGpuDynRes == p.gpuDynRes &&
            values.testingCpuAffinity == p.cpuAffinity &&
            values.testingDisplayPacing == p.displayPacing &&
            values.testingBindless == p.bindless && values.testingHudFit == p.hudFit &&
            values.testingGuestCpu == p.guestCpu &&
            values.testingLeanBarriers == p.leanBarriers &&
            values.testingDynResQuality == p.dynResQuality &&
            values.testingAdaptiveSharpen == p.adaptiveSharpen &&
            values.testingFramegenLite == p.framegenLite &&
            values.testingDeepQueue == p.deepQueue &&
            values.testingAmbientCull == p.ambientCull &&
            values.testingConstTrim == p.constTrim &&
            values.testingUploadTrim == p.uploadTrim &&
            values.shadows == p.shadows && values.playerDetailLow == p.playerDetailLow &&
            values.prefer60Hz == p.prefer60Hz
    }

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

        bindGrade(panel)
        bindVolume(panel)
    }

    // ---- colour grade (live, Graphics page) --------------------------------
    //
    // Seven sliders, stored and pushed to the presenter as they move:
    // the next presented frame carries the grade, and a repaint shows
    // it behind the panel while the match is paused. No preset decides
    // it and moving one is not a preset change, like the screen shape.
    // The bars register through bindBar, so the pad steps them with
    // left/right and the right stick like every other slider.

    private fun signed(value: Int): String = if (value > 0) "+$value" else "$value"

    private fun gradeLabelText(index: Int): String = when (index) {
        0 -> activity.getString(R.string.grade_brightness, signed(prefs.gradeBrightness))
        1 -> activity.getString(R.string.grade_contrast, prefs.gradeContrast)
        2 -> activity.getString(R.string.grade_saturation, prefs.gradeSaturation)
        3 -> activity.getString(R.string.grade_temperature, signed(prefs.gradeTemperature))
        4 -> activity.getString(R.string.grade_tint, signed(prefs.gradeTint))
        5 -> activity.getString(R.string.grade_gamma, prefs.gradeGamma)
        else -> activity.getString(R.string.grade_sharpness, prefs.gradeSharpness)
    }

    private fun gradeProgress(index: Int): Int = when (index) {
        0 -> prefs.gradeBrightness + 50
        1 -> prefs.gradeContrast - 50
        2 -> prefs.gradeSaturation
        3 -> prefs.gradeTemperature + 50
        4 -> prefs.gradeTint + 50
        5 -> prefs.gradeGamma - 50
        else -> prefs.gradeSharpness
    }

    private fun bindGrade(panel: View) {
        gradeBars = listOf(
            panel.findViewById(R.id.panel_grade_brightness),
            panel.findViewById(R.id.panel_grade_contrast),
            panel.findViewById(R.id.panel_grade_saturation),
            panel.findViewById(R.id.panel_grade_temperature),
            panel.findViewById(R.id.panel_grade_tint),
            panel.findViewById(R.id.panel_grade_gamma),
            panel.findViewById(R.id.panel_grade_sharpness),
        )
        gradeLabels = listOf(
            panel.findViewById(R.id.panel_grade_brightness_label),
            panel.findViewById(R.id.panel_grade_contrast_label),
            panel.findViewById(R.id.panel_grade_saturation_label),
            panel.findViewById(R.id.panel_grade_temperature_label),
            panel.findViewById(R.id.panel_grade_tint_label),
            panel.findViewById(R.id.panel_grade_gamma_label),
            panel.findViewById(R.id.panel_grade_sharpness_label),
        )
        gradeBars.forEachIndexed { index, bar ->
            bindBar(bar) { progress ->
                when (index) {
                    0 -> prefs.gradeBrightness = progress - 50
                    1 -> prefs.gradeContrast = progress + 50
                    2 -> prefs.gradeSaturation = progress
                    3 -> prefs.gradeTemperature = progress - 50
                    4 -> prefs.gradeTint = progress - 50
                    5 -> prefs.gradeGamma = progress + 50
                    else -> prefs.gradeSharpness = progress
                }
                gradeLabels[index].text = gradeLabelText(index)
                host.panelColorGradeChanged()
            }
        }
        panel.findViewById<Button>(R.id.panel_grade_reset).setOnClickListener {
            prefs.resetColorGrade()
            refreshGrade()
            host.panelColorGradeChanged()
        }
    }

    /** The grade widgets read the stored values again, quietly. */
    private fun refreshGrade() {
        val wasQuiet = quiet
        quiet = true
        gradeBars.forEachIndexed { index, bar ->
            bar.progress = gradeProgress(index)
            gradeLabels[index].text = gradeLabelText(index)
        }
        quiet = wasQuiet
    }

    // ---- volume (live, Graphics page) --------------------------------------
    //
    // Master only, stored and pushed as it moves. Separate music and
    // effects sliders were dropped: on device they did not change what
    // the player hears, so all game sound follows the master.

    private fun bindVolume(panel: View) {
        volumeBars = listOf(panel.findViewById(R.id.panel_volume_master))
        volumeLabels = listOf(panel.findViewById(R.id.panel_volume_master_label))
        bindBar(volumeBars[0]) { progress ->
            prefs.volumeMaster = progress
            volumeLabels[0].text =
                activity.getString(R.string.volume_master, prefs.volumeMaster)
            host.panelVolumeChanged()
        }
        panel.findViewById<Button>(R.id.panel_volume_reset).setOnClickListener {
            prefs.resetVolume()
            refreshVolume()
            host.panelVolumeChanged()
        }
        refreshVolume()
    }

    private fun refreshVolume() {
        val wasQuiet = quiet
        quiet = true
        volumeBars[0].progress = prefs.volumeMaster
        volumeLabels[0].text =
            activity.getString(R.string.volume_master, prefs.volumeMaster)
        quiet = wasQuiet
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
        refreshGrade()
        refreshVolume()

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

    fun open(fromPad: Boolean = false) {
        if (isOpen) return
        val panel = view
        // An unsaved live preview (or a staged restart change) survives
        // closing the panel to look at the match: only a clean panel
        // re-reads the stored values.
        if (values.sameAs(prefs)) values = QuickGraphics.Values.from(prefs)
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
            // A pad opening lands on the page's first control; a finger
            // opening lands on Resume, and the pad takes it from there.
            if (fromPad) focusPageStart() else resumeButton.requestFocus()
        }
    }

    fun close() {
        if (!isOpen) return
        if (::mlOverlay.isInitialized) mlOverlay.visibility = View.GONE
        view.clearFocus()
        stickDirection = 0
        sliderDirection = 0
        scrollPush = 0f
        lastMotionAt = 0L
        navHandler.removeCallbacks(navTicker)
        navTickerArmed = false
        view.visibility = View.GONE
        isOpen = false
    }


    // ---- Master League funds ------------------------------------------------
    //
    // The save cheat behind its row on the Cheats page: an overlay in
    // the panel's own colours listing the Master League saves newest
    // first (slot, when it was saved, the budgets it holds), then the
    // two figures to type. The write lands in the save file through
    // the same path the launcher's Settings page uses, backup first;
    // it cannot reach a career already in memory, so the overlay says
    // to load the save again -- and not to save the running session
    // over it first, which would undo the edit.

    private fun bindMlFunds(panel: View) {
        mlOverlay = panel.findViewById(R.id.panel_ml_overlay)
        mlTitle = panel.findViewById(R.id.panel_ml_title)
        mlNote = panel.findViewById(R.id.panel_ml_note)
        mlStatus = panel.findViewById(R.id.panel_ml_status)
        mlSlotsScroll = panel.findViewById(R.id.panel_ml_slots_scroll)
        mlSlots = panel.findViewById(R.id.panel_ml_slots)
        mlEdit = panel.findViewById(R.id.panel_ml_edit)
        mlEditTitle = panel.findViewById(R.id.panel_ml_edit_title)
        mlTransfer = panel.findViewById(R.id.panel_ml_transfer)
        mlSalary = panel.findViewById(R.id.panel_ml_salary)
        mlSquadActions = panel.findViewById(R.id.panel_ml_squad_actions)
        mlSquadTitle = panel.findViewById(R.id.panel_ml_squad_title)
        mlSquadButtons = listOf(
            panel.findViewById(R.id.panel_ml_squad_max),
            panel.findViewById(R.id.panel_ml_squad_young),
            panel.findViewById(R.id.panel_ml_squad_form),
            panel.findViewById(R.id.panel_ml_squad_players),
        )
        mlPlayerScroll = panel.findViewById(R.id.panel_ml_player_scroll)
        mlPlayerTitle = panel.findViewById(R.id.panel_ml_player_title)
        mlPlayerFields = panel.findViewById(R.id.panel_ml_player_fields)
        mlBack = panel.findViewById(R.id.panel_ml_back)
        mlApply = panel.findViewById(R.id.panel_ml_apply)
        panel.findViewById<View>(R.id.panel_cheat_ml_funds_row)
            .setOnClickListener { openMlFunds(squad = false) }
        panel.findViewById<View>(R.id.panel_cheat_ml_squad_row)
            .setOnClickListener { openMlFunds(squad = true) }
        mlOverlay.setOnClickListener { mlBackStep() }
        mlBack.setOnClickListener { mlBackStep() }
        mlApply.setOnClickListener {
            if (mlStep == 4) applyMlPlayer() else applyMlFunds()
        }
        mlSquadButtons[0].setOnClickListener { applyMlSquad(MlSquad.Action.MAX) }
        mlSquadButtons[1].setOnClickListener { applyMlSquad(MlSquad.Action.YOUNG) }
        mlSquadButtons[2].setOnClickListener { applyMlSquad(MlSquad.Action.FORM) }
        mlSquadButtons[3].setOnClickListener { showMlPlayers() }
    }

    private fun openMlFunds(squad: Boolean) {
        mlSquadMode = squad
        mlStep = 0
        mlChosen = null
        mlTeam = null
        mlPlayer = null
        mlTitle.setText(
            if (squad) R.string.panel_cheat_ml_squad else R.string.panel_cheat_ml_funds,
        )
        mlNote.setText(if (squad) R.string.panel_ml_squad_note else R.string.panel_ml_note)
        mlEdit.visibility = View.GONE
        mlSquadActions.visibility = View.GONE
        mlPlayerScroll.visibility = View.GONE
        mlApply.visibility = View.GONE
        mlSlotsScroll.visibility = View.VISIBLE
        mlBack.setText(R.string.cancel)
        mlStatus.visibility = View.GONE
        mlSlots.removeAllViews()
        mlOverlay.visibility = View.VISIBLE
        Thread {
            val slots = MlFunds.slots(SaveBackup.savesDir(activity, prefs))
            activity.runOnUiThread {
                if (!isOpen || mlOverlay.visibility != View.VISIBLE) return@runOnUiThread
                if (slots.isEmpty()) {
                    mlStatus.text = activity.getString(R.string.ml_funds_none)
                    mlStatus.visibility = View.VISIBLE
                    mlBack.requestFocus()
                    return@runOnUiThread
                }
                val whenSaved = java.text.DateFormat.getDateTimeInstance(
                    java.text.DateFormat.MEDIUM, java.text.DateFormat.SHORT,
                )
                slots.forEach { slot ->
                    val row = TextView(activity).apply {
                        text = activity.getString(
                            R.string.ml_funds_slot, slot.name,
                            "%,d".format(slot.budgets.transferDollars),
                            "%,d".format(slot.budgets.salaryCapDollars),
                            whenSaved.format(java.util.Date(slot.lastModified)),
                        )
                        setTextColor(ContextCompat.getColor(activity, R.color.pes_on_dark))
                        textSize = 14f
                        setPadding(dp(10), dp(10), dp(10), dp(10))
                        setBackgroundResource(R.drawable.bg_pause_row)
                        isClickable = true
                        isFocusable = true
                        isFocusableInTouchMode = true
                        foreground = ContextCompat.getDrawable(
                            activity, R.drawable.bg_pause_focus,
                        )?.constantState?.newDrawable()?.mutate()
                        setOnClickListener { chooseMlSlot(slot) }
                    }
                    mlSlots.addView(row)
                }
                mlSlots.getChildAt(0)?.requestFocus()
            }
        }.start()
    }

    private fun chooseMlSlot(slot: MlFunds.Slot) {
        mlChosen = slot
        mlStep = 1
        mlBack.setText(R.string.back)
        mlStatus.visibility = View.GONE
        if (mlSquadMode) {
            showMlTeams(slot)
            return
        }
        mlEditTitle.text = slot.name
        mlTransfer.setText(slot.budgets.transferDollars.toString())
        mlSalary.setText(slot.budgets.salaryCapDollars.toString())
        mlSlotsScroll.visibility = View.GONE
        mlEdit.visibility = View.VISIBLE
        mlApply.visibility = View.VISIBLE
        mlTransfer.requestFocus()
        mlTransfer.setSelection(mlTransfer.text.length)
    }

    /** The save's teams, by the names the save itself carries. */
    private fun showMlTeams(slot: MlFunds.Slot) {
        mlSlots.removeAllViews()
        mlSlotsScroll.visibility = View.VISIBLE
        mlSquadActions.visibility = View.GONE
        mlPlayerScroll.visibility = View.GONE
        mlApply.visibility = View.GONE
        Thread {
            val teams = try {
                MlSquad.teams(slot.dataBin.readBytes())
            } catch (_: Throwable) {
                null
            }
            activity.runOnUiThread {
                if (!isOpen || mlOverlay.visibility != View.VISIBLE || mlChosen != slot) {
                    return@runOnUiThread
                }
                if (teams.isNullOrEmpty()) {
                    mlStatus.text = activity.getString(R.string.ml_squad_none)
                    mlStatus.visibility = View.VISIBLE
                    mlBack.requestFocus()
                    return@runOnUiThread
                }
                teams.forEach { team ->
                    val row = TextView(activity).apply {
                        text = activity.getString(
                            R.string.ml_squad_team, team.name, team.resolved,
                        )
                        setTextColor(ContextCompat.getColor(activity, R.color.pes_on_dark))
                        textSize = 14f
                        setPadding(dp(10), dp(10), dp(10), dp(10))
                        setBackgroundResource(R.drawable.bg_pause_row)
                        isClickable = true
                        isFocusable = true
                        isFocusableInTouchMode = true
                        foreground = ContextCompat.getDrawable(
                            activity, R.drawable.bg_pause_focus,
                        )?.constantState?.newDrawable()?.mutate()
                        setOnClickListener { chooseMlTeam(team) }
                    }
                    mlSlots.addView(row)
                }
                mlSlots.getChildAt(0)?.requestFocus()
            }
        }.start()
    }

    private fun chooseMlTeam(team: MlSquad.Team) {
        mlTeam = team
        mlStep = 2
        mlSquadTitle.text = activity.getString(
            R.string.ml_squad_team, team.name, team.resolved,
        )
        mlSlotsScroll.visibility = View.GONE
        mlSquadActions.visibility = View.VISIBLE
        mlStatus.visibility = View.GONE
        mlSquadButtons[0].requestFocus()
    }

    /** The chosen team's players, by the names the save carries. */
    private fun showMlPlayers() {
        val slot = mlChosen ?: return
        val team = mlTeam ?: return
        mlStep = 3
        mlSquadActions.visibility = View.GONE
        mlPlayerScroll.visibility = View.GONE
        mlApply.visibility = View.GONE
        mlSlots.removeAllViews()
        mlSlotsScroll.visibility = View.VISIBLE
        mlStatus.visibility = View.GONE
        Thread {
            val players = try {
                MlSquad.players(slot.dataBin.readBytes(), team.index)
            } catch (_: Throwable) {
                null
            }
            activity.runOnUiThread {
                if (!isOpen || mlOverlay.visibility != View.VISIBLE ||
                    mlChosen != slot || mlTeam != team || mlStep != 3
                ) {
                    return@runOnUiThread
                }
                if (players.isNullOrEmpty()) {
                    mlStatus.text = activity.getString(R.string.ml_squad_none)
                    mlStatus.visibility = View.VISIBLE
                    mlBack.requestFocus()
                    return@runOnUiThread
                }
                players.forEach { player ->
                    val row = TextView(activity).apply {
                        text = activity.getString(
                            R.string.ml_player_row, player.name, player.values[25],
                        )
                        tag = player.id
                        setTextColor(ContextCompat.getColor(activity, R.color.pes_on_dark))
                        textSize = 14f
                        setPadding(dp(10), dp(10), dp(10), dp(10))
                        setBackgroundResource(R.drawable.bg_pause_row)
                        isClickable = true
                        isFocusable = true
                        isFocusableInTouchMode = true
                        foreground = ContextCompat.getDrawable(
                            activity, R.drawable.bg_pause_focus,
                        )?.constantState?.newDrawable()?.mutate()
                        setOnClickListener { chooseMlPlayer(player) }
                    }
                    mlSlots.addView(row)
                }
                mlSlots.getChildAt(0)?.requestFocus()
            }
        }.start()
    }

    /**
     * Every figure of one player on its own slider: the twenty-three
     * abilities, form, injury tolerance and age, so speed alone can
     * go to 99 while the rest stay as the save holds them.
     */
    private fun chooseMlPlayer(player: MlSquad.Player) {
        mlPlayer = player
        mlStep = 4
        mlPlayerTitle.text = player.name
        mlPlayerFields.removeAllViews()
        val labels = listOf(
            R.string.ml_ability_0, R.string.ml_ability_1, R.string.ml_ability_2,
            R.string.ml_ability_3, R.string.ml_ability_4, R.string.ml_ability_5,
            R.string.ml_ability_6, R.string.ml_ability_7, R.string.ml_ability_8,
            R.string.ml_ability_9, R.string.ml_ability_10, R.string.ml_ability_11,
            R.string.ml_ability_12, R.string.ml_ability_13, R.string.ml_ability_14,
            R.string.ml_ability_15, R.string.ml_ability_16, R.string.ml_ability_17,
            R.string.ml_ability_18, R.string.ml_ability_19, R.string.ml_ability_20,
            R.string.ml_ability_21, R.string.ml_ability_22, R.string.ml_ability_23,
            R.string.ml_ability_24, R.string.ml_ability_25,
        )
        val wash = ContextCompat.getDrawable(activity, R.drawable.bg_pause_focus)
        mlPlayerBars = labels.mapIndexed { field, label ->
            val range = MlSquad.RANGES[field]
            val value = TextView(activity).apply {
                text = player.values[field].coerceIn(range).toString()
                setTextColor(ContextCompat.getColor(activity, R.color.pes_gold))
                textSize = 14f
                gravity = android.view.Gravity.END
            }
            val bar = SeekBar(activity).apply {
                min = range.first
                max = range.last
                progress = player.values[field].coerceIn(range)
                isFocusable = true
                isFocusableInTouchMode = true
                foreground = wash?.constantState?.newDrawable()?.mutate()
                setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                    override fun onProgressChanged(
                        seekBar: SeekBar?, progress: Int, fromUser: Boolean,
                    ) {
                        value.text = progress.toString()
                    }

                    override fun onStartTrackingTouch(seekBar: SeekBar?) = Unit
                    override fun onStopTrackingTouch(seekBar: SeekBar?) = Unit
                })
            }
            val row = LinearLayout(activity).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = android.view.Gravity.CENTER_VERTICAL
                setPadding(dp(4), dp(2), dp(4), dp(2))
                addView(TextView(activity).apply {
                    setText(label)
                    setTextColor(ContextCompat.getColor(activity, R.color.pes_on_dark))
                    textSize = 13f
                }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
                addView(bar, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.2f))
                addView(value, LinearLayout.LayoutParams(dp(36), LinearLayout.LayoutParams.WRAP_CONTENT))
            }
            mlPlayerFields.addView(row)
            bar
        }
        mlSlotsScroll.visibility = View.GONE
        mlPlayerScroll.visibility = View.VISIBLE
        mlApply.visibility = View.VISIBLE
        mlStatus.visibility = View.GONE
        mlPlayerBars.firstOrNull()?.requestFocus()
    }

    private fun applyMlPlayer() {
        val slot = mlChosen ?: return
        val player = mlPlayer ?: return
        val values = mlPlayerBars.map { it.progress }
        mlApply.isEnabled = false
        mlPlayerBars.forEach { it.isEnabled = false }
        Thread {
            val message = try {
                val result = MlSquad.applyPlayer(
                    slot.dataBin.readBytes(), player.id, values,
                ) ?: throw IllegalStateException(
                    activity.getString(R.string.ml_squad_none),
                )
                MlFundsApply.applyBytes(activity, prefs, slot, result.data, "data.bin.ml-player")
                activity.getString(R.string.ml_player_done, player.name, slot.name)
            } catch (t: Throwable) {
                activity.getString(
                    R.string.ml_squad_failed, t.message ?: t.javaClass.simpleName,
                )
            }
            activity.runOnUiThread {
                mlApply.isEnabled = true
                mlPlayerBars.forEach { it.isEnabled = true }
                mlStatus.text = message
                mlStatus.visibility = View.VISIBLE
            }
        }.start()
    }

    private fun applyMlSquad(action: MlSquad.Action) {
        val slot = mlChosen ?: return
        val team = mlTeam ?: return
        mlSquadButtons.forEach { it.isEnabled = false }
        Thread {
            val message = try {
                val result = MlSquad.apply(slot.dataBin.readBytes(), team.index, action)
                    ?: throw IllegalStateException(
                        activity.getString(R.string.ml_squad_none),
                    )
                MlFundsApply.applyBytes(activity, prefs, slot, result.data, "data.bin.ml-squad")
                activity.getString(R.string.ml_squad_done, slot.name, result.edited)
            } catch (t: Throwable) {
                activity.getString(
                    R.string.ml_squad_failed, t.message ?: t.javaClass.simpleName,
                )
            }
            activity.runOnUiThread {
                mlSquadButtons.forEach { it.isEnabled = true }
                mlStatus.text = message
                mlStatus.visibility = View.VISIBLE
            }
        }.start()
    }

    /**
     * Back one step: one player to the players, players to the squad
     * actions, actions to the teams (read again, since the list above
     * held players), teams or figures to the saves, saves out.
     */
    private fun mlBackStep() {
        when {
            mlStep == 4 -> {
                mlPlayer = null
                mlStep = 3
                mlPlayerScroll.visibility = View.GONE
                mlApply.visibility = View.GONE
                mlSlotsScroll.visibility = View.VISIBLE
                mlStatus.visibility = View.GONE
                mlSlots.getChildAt(0)?.requestFocus()
            }
            mlStep == 3 -> {
                mlStep = 2
                mlSlotsScroll.visibility = View.GONE
                mlSquadActions.visibility = View.VISIBLE
                mlStatus.visibility = View.GONE
                mlSquadButtons[3].requestFocus()
            }
            mlStep == 2 -> {
                val slot = mlChosen
                mlTeam = null
                mlStep = 1
                mlSquadActions.visibility = View.GONE
                mlStatus.visibility = View.GONE
                if (slot != null) showMlTeams(slot) else mlBackStep()
            }
            mlStep == 1 -> {
                mlChosen = null
                mlStep = 0
                mlEdit.visibility = View.GONE
                mlApply.visibility = View.GONE
                mlBack.setText(R.string.cancel)
                mlStatus.visibility = View.GONE
                openMlFunds(mlSquadMode)
            }
            else -> mlOverlay.visibility = View.GONE
        }
    }

    private fun applyMlFunds() {
        val slot = mlChosen ?: return
        val transfer = mlTransfer.text.toString().toLongOrNull()
        val salary = mlSalary.text.toString().toLongOrNull()
        if (transfer == null || salary == null ||
            transfer !in 0..MlFunds.MAX_DOLLARS || salary !in 0..MlFunds.MAX_DOLLARS
        ) {
            mlStatus.text = activity.getString(R.string.ml_funds_bad_amount)
            mlStatus.visibility = View.VISIBLE
            return
        }
        mlApply.isEnabled = false
        Thread {
            val message = try {
                MlFundsApply.apply(activity, prefs, slot, transfer, salary)
                activity.getString(R.string.ml_funds_done, slot.name)
            } catch (t: Throwable) {
                activity.getString(
                    R.string.ml_funds_failed, t.message ?: t.javaClass.simpleName,
                )
            }
            activity.runOnUiThread {
                mlApply.isEnabled = true
                mlStatus.text = message
                mlStatus.visibility = View.VISIBLE
            }
        }.start()
    }

    private fun dp(value: Int): Int =
        (value * activity.resources.displayMetrics.density).roundToInt()

    // ---- report a bug -------------------------------------------------------
    //
    // The zip is the launcher's diagnostics export, made here so a bug
    // seen in a match is reported from the match, logs still warm. It
    // leaves through the system share sheet -- the chat, mail or drive
    // app the player already has -- through the report form, for a
    // player with none of those: the form's file upload asks for the
    // Google account the phone already carries -- or in the Discord
    // bug channel, for a player already there.

    private fun bindReport(panel: View) {
        reportNote = panel.findViewById(R.id.panel_report_note)
        reportPreview = panel.findViewById(R.id.panel_report_preview_text)
        reportSend = panel.findViewById(R.id.panel_report_send)
        reportShare = panel.findViewById(R.id.panel_report_share)
        reportForm = panel.findViewById(R.id.panel_report_form)
        reportDiscord = panel.findViewById(R.id.panel_report_discord)
        reportStatus = panel.findViewById(R.id.panel_report_status)
        reportProgress = panel.findViewById(R.id.panel_report_progress)
        reportSend.setOnClickListener { makeReport() }
        reportShare.setOnClickListener { shareReport() }
        reportForm.setOnClickListener { openReportLink(BugReport.FORM_URL) }
        reportDiscord.setOnClickListener { openReportLink(BugReport.DISCORD_URL) }
    }

    /** A report door in its app or the browser; the zip attaches there. */
    private fun openReportLink(url: String) {
        try {
            activity.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
        } catch (_: Throwable) {
            // A phone with nothing to open it: the share sheet above
            // still sends the zip.
            reportStatus.text = url
        }
    }

    /** A friendly local summary; the raw diagnostics stay inside the zip. */
    private fun refreshReportPreview() {
        val game = prefs.gameDirectory.takeIf { it.isNotBlank() }?.let { File(it) }
        val source = when {
            game == null -> activity.getString(R.string.panel_report_game_none)
            game.isFile && game.name.endsWith(".iso", ignoreCase = true) ->
                activity.getString(R.string.panel_report_game_iso, game.name)
            game.isDirectory -> activity.getString(R.string.panel_report_game_folder, game.name)
            else -> activity.getString(R.string.panel_report_game_missing, game.name)
        }
        reportPreview.text = activity.getString(
            R.string.panel_report_preview_text,
            "${BuildConfig.VERSION_NAME} (${BuildConfig.VERSION_CODE})",
            "${Build.MANUFACTURER} ${Build.MODEL}, Android ${Build.VERSION.RELEASE}",
            source,
            Diagnostics.destination(activity).absolutePath,
        )
    }

    private fun makeReport() {
        if (reportBusy) return
        reportBusy = true
        reportSend.isEnabled = false
        reportShare.isEnabled = false
        reportProgress.visibility = View.VISIBLE
        reportProgress.progress = 0
        val destination = Diagnostics.destination(activity).absolutePath
        reportStatus.text = activity.getString(R.string.panel_report_making, destination)
        val note = BugReport.cleanNote(reportNote.text.toString())
        Diagnostics.export(activity, note, onProgress = { stage ->
            reportProgress.progress = stage.percent
            reportStatus.text = activity.getString(
                R.string.panel_report_progress,
                Diagnostics.stageLabel(activity, stage),
                stage.percent,
                destination,
            )
        }) { done ->
            reportBusy = false
            reportSend.isEnabled = true
            val zip = done.zip
            if (zip == null) {
                reportProgress.visibility = View.GONE
                reportStatus.text = activity.getString(
                    R.string.diagnostics_export_failed,
                    done.error ?: activity.getString(R.string.unknown_reason),
                )
                return@export
            }
            reportProgress.visibility = View.GONE
            reportZip = zip
            reportZipNote = note
            reportShare.isEnabled = true
            val size = android.text.format.Formatter.formatFileSize(activity, done.bytes)
            reportStatus.text = activity.getString(
                R.string.panel_report_ready,
                zip.name,
                size,
                zip.absolutePath,
            )
            refreshReportPreview()
        }
    }

    private fun shareReport() {
        val zip = reportZip?.takeIf { it.isFile } ?: return
        val version = "${BuildConfig.VERSION_NAME} (${BuildConfig.VERSION_CODE})"
        val device = "${Build.MANUFACTURER} ${Build.MODEL}, Android ${Build.VERSION.RELEASE}"
        Diagnostics.share(activity, zip, BugReport.shareText(reportZipNote, version, device))
    }

    private fun selectTab(index: Int, focusPage: Boolean = false) {
        tab = index
        if (index == TAB_REPORT) refreshReportPreview()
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
        if (focusPage) focusPageStart()
    }

    // ---- pad navigation -----------------------------------------------------
    //
    // The host routes only the player 1 pad (and a keyboard) here while
    // the panel is open; every other pad is consumed before it arrives,
    // so nothing below can leak into the match. L1/R1 walk the tabs --
    // L1 to the tab on the left, R1 to the tab on the right, wrapping at
    // the ends -- the d-pad and left stick walk the controls, A presses
    // the focused one, B closes. The right stick scrolls the page;
    // sliders step with left/right or the right stick sideways,
    // through the same handlers a finger uses, so their
    // labels (the dynamic resolution sizes included) follow at once.

    /** Every control the pad can land on, header, page, then footer. */
    private fun focusables(): List<View> {
        if (::mlOverlay.isInitialized && mlOverlay.visibility == View.VISIBLE) {
            val overlay = mutableListOf<View>()
            collectFocusable(mlOverlay, overlay, overlay = true)
            return overlay.filter { it.isShown && it.isEnabled }
        }
        val out = mutableListOf<View>(resumeButton, quitButton)
        collectFocusable(tabPages[tab], out)
        out.add(closeButton)
        if (saveButton.visibility == View.VISIBLE) out.add(saveButton)
        if (applyButton.visibility == View.VISIBLE) out.add(applyButton)
        return out.filter { it.isShown && it.isEnabled }
    }

    private fun collectFocusable(view: View, out: MutableList<View>, overlay: Boolean = false) {
        if (view.visibility != View.VISIBLE) return
        if (view is Button || view is SwitchCompat || view is RadioButton || view is SeekBar ||
            view.id == R.id.panel_cheat_ml_funds_row ||
            view.id == R.id.panel_cheat_ml_squad_row ||
            (overlay && view.isClickable && view is TextView) ||
            (overlay && view is EditText)
        ) {
            if (view.isEnabled) out.add(view)
            return
        }
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) collectFocusable(view.getChildAt(i), out, overlay)
        }
    }

    /** Focusable faces, the cyan focus wash, and no scroll-view traps. */
    private fun prepareFocus(panel: View) {
        val wash = ContextCompat.getDrawable(activity, R.drawable.bg_pause_focus)
        fun walk(view: View) {
            if (view.id == R.id.panel_cheat_ml_funds_row ||
                view.id == R.id.panel_cheat_ml_squad_row) {
                view.isFocusable = true
                view.isFocusableInTouchMode = true
                view.foreground = wash?.constantState?.newDrawable()?.mutate()
            }
            when (view) {
                is ScrollView -> view.isFocusable = false
                is Button, is SwitchCompat, is RadioButton, is SeekBar -> {
                    view.isFocusable = true
                    // Focusable in touch mode too: the phone is in touch
                    // mode whenever a finger opened the panel (or touched
                    // the match last), and a control that cannot take
                    // focus there leaves the d-pad and sticks stepping a
                    // focus that never landed -- L1/R1 still switched
                    // tabs, nothing else moved. A tap focusing the row
                    // it pressed is the same selection, shown.
                    view.isFocusableInTouchMode = true
                    view.foreground = wash?.constantState?.newDrawable()?.mutate()
                    view.setOnFocusChangeListener { focused, hasFocus ->
                        // A radio's wash alone was easy to miss -- the
                        // walk from Getaran through Label Tombol looked
                        // dead for two steps. Tint the row itself too.
                        if (focused is RadioButton) {
                            focused.setBackgroundColor(
                                if (hasFocus) {
                                    ContextCompat.getColor(activity, R.color.pes_cyan)
                                } else {
                                    android.graphics.Color.TRANSPARENT
                                },
                            )
                            focused.setTextColor(
                                ContextCompat.getColor(
                                    activity,
                                    if (hasFocus) R.color.pes_panel_deep else R.color.pes_on_dark,
                                ),
                            )
                        }
                        if (hasFocus) {
                            if (tabPages.getOrNull(tab)?.let { isDescendant(it, focused) } == true) {
                                lastFocus[tab] = focused
                            }
                            focused.post {
                                focused.requestRectangleOnScreen(
                                    Rect(0, 0, focused.width, focused.height), false,
                                )
                            }
                        }
                    }
                }
            }
            if (view is ViewGroup) {
                for (i in 0 until view.childCount) walk(view.getChildAt(i))
            }
        }
        panel.isFocusable = false
        card.isFocusable = false
        walk(panel)
    }

    private fun isDescendant(parent: View, view: View): Boolean {
        var current: View? = view
        while (current != null) {
            if (current === parent) return true
            current = current.parent as? View
        }
        return false
    }

    private fun focusView(target: View) {
        target.requestFocus()
        target.post {
            target.requestRectangleOnScreen(Rect(0, 0, target.width, target.height), false)
        }
    }

    /** The page's remembered control, else its first, else Resume. */
    private fun focusPageStart() {
        val page = mutableListOf<View>()
        collectFocusable(tabPages[tab], page)
        val usable = page.filter { it.isShown && it.isEnabled }
        val remembered = lastFocus[tab]?.takeIf { it in usable }
        focusView(remembered ?: usable.firstOrNull() ?: resumeButton)
    }

    /** Keep focus on something real when Apply or a slider goes away. */
    private fun ensureFocusValid() {
        if (!isOpen) return
        val current = view.findFocus() ?: return
        if (current in focusables()) return
        focusView(if (current === applyButton || current === saveButton) closeButton else resumeButton)
    }

    /**
     * One step of pad movement. [delta] is -1 or +1; [horizontal] says
     * which axis asked, because a slider and a horizontal radio row
     * answer left/right themselves while up/down leaves the row.
     */
    private fun moveFocus(delta: Int, horizontal: Boolean) {
        val list = focusables()
        if (list.isEmpty()) return
        val current = view.findFocus()
        val index = list.indexOf(current)
        if (index < 0) {
            focusPageStart()
            return
        }
        val focused = list[index]

        if (focused is SeekBar && horizontal) {
            adjustBar(focused, delta)
            return
        }
        if (focused is SwitchCompat && horizontal) {
            focused.isChecked = delta > 0
            return
        }

        val header = listOf(resumeButton, quitButton)
        val footer = listOfNotNull(closeButton, saveButton.takeIf { it in list }, applyButton.takeIf { it in list })
        when {
            focused in header -> {
                if (horizontal) {
                    header.getOrNull(header.indexOf(focused) + delta)?.let { focusView(it) }
                } else if (delta > 0) {
                    focusPageStart()
                }
                return
            }
            focused in footer -> {
                if (horizontal) {
                    footer.getOrNull(footer.indexOf(focused) + delta)?.let { focusView(it) }
                } else if (delta < 0) {
                    val page = list.filter { it !in header && it !in footer }
                    focusView(page.lastOrNull() ?: resumeButton)
                }
                return
            }
        }

        val group = focused.parent as? RadioGroup
        if (group != null) {
            val items = list.filter { it.parent === group }
            PanelNav.radioStep(
                groupHorizontal = group.orientation == LinearLayout.HORIZONTAL,
                horizontal = horizontal,
                delta = delta,
                itemIndex = items.indexOf(focused),
                itemCount = items.size,
                groupFirst = list.indexOf(items.first()),
                groupLast = list.indexOf(items.last()),
                listSize = list.size,
            )?.let { list.getOrNull(it)?.let { target -> focusView(target) } }
            return
        }

        list.getOrNull(index + delta)?.let { focusView(it) }
    }

    private fun adjustBar(bar: SeekBar, delta: Int) {
        val handler = barHandlers[bar] ?: return
        val next = (bar.progress + delta).coerceIn(0, bar.max)
        if (next == bar.progress) return
        bar.progress = next
        handler(next)
    }

    private fun activateFocused() {
        when (val focused = view.findFocus()) {
            is Button, is SwitchCompat, is RadioButton -> focused.performClick()
            is TextView -> if (focused.isClickable) focused.performClick()
            is ViewGroup -> if (focused.isClickable) focused.performClick()
            else -> Unit
        }
    }

    /** L1 the tab on the left, R1 the tab on the right, wrapping round. */
    private fun stepTab(delta: Int) {
        val count = tabButtons.size
        selectTab((tab + delta + count) % count, focusPage = true)
    }

    /**
     * A key for the open panel. True when the panel dealt with it; the
     * host consumes pad keys either way, and lets a keyboard's other
     * keys (volume and the like) fall through.
     */
    fun handleKeyEvent(event: KeyEvent): Boolean {
        if (!isOpen) return false
        if (event.action == KeyEvent.ACTION_UP) {
            return event.keyCode in NAV_KEYS
        }
        if (event.action != KeyEvent.ACTION_DOWN) return false
        val repeat = event.repeatCount > 0
        when (event.keyCode) {
            KeyEvent.KEYCODE_DPAD_UP -> moveFocus(-1, horizontal = false)
            KeyEvent.KEYCODE_DPAD_DOWN -> moveFocus(1, horizontal = false)
            KeyEvent.KEYCODE_DPAD_LEFT -> moveFocus(-1, horizontal = true)
            KeyEvent.KEYCODE_DPAD_RIGHT -> moveFocus(1, horizontal = true)
            KeyEvent.KEYCODE_BUTTON_L1 -> if (!repeat) stepTab(-1)
            KeyEvent.KEYCODE_BUTTON_R1 -> if (!repeat) stepTab(1)
            KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER,
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER ->
                if (!repeat) activateFocused()
            KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_ESCAPE, KeyEvent.KEYCODE_BACK ->
                if (!repeat) {
                    if (::mlOverlay.isInitialized && mlOverlay.visibility == View.VISIBLE) {
                        mlBackStep()
                    } else {
                        host.panelResume()
                    }
                }
            else -> return false
        }
        return true
    }

    /**
     * Sticks for the open panel: the d-pad hat and the left stick walk
     * the controls, the right stick scrolls the page and steps a
     * focused slider or switch sideways. Steps repeat while held --
     * the ticker, not the pad, because a steady hold sends no new
     * motion events. These are the pad's physical axes, read straight
     * off the event -- never the remapped guest axes -- so a bad axis
     * remap cannot lock the player out of the panel that would undo it.
     */
    fun handleMotionEvent(event: MotionEvent): Boolean {
        if (!isOpen || event.action != MotionEvent.ACTION_MOVE) return false
        lastMotionAt = event.eventTime
        val direction = PanelNav.direction(
            event.getAxisValue(MotionEvent.AXIS_HAT_X),
            event.getAxisValue(MotionEvent.AXIS_HAT_Y),
            event.getAxisValue(MotionEvent.AXIS_X),
            event.getAxisValue(MotionEvent.AXIS_Y),
        )
        if (direction == PanelNav.NONE) {
            stickDirection = PanelNav.NONE
        } else if (PanelNav.stepDue(
                direction, stickDirection, event.eventTime, stickSteppedAt,
                PanelNav.FOCUS_REPEAT_MS,
            )
        ) {
            // A fresh ask steps at once; the ticker repeats the hold.
            stickDirection = direction
            stickSteppedAt = event.eventTime
            stepDirection(direction)
        } else {
            stickDirection = direction
        }

        // The moving pair picks the axes -- the same test the match
        // uses. A pad reporting both pairs with the right stick on
        // RX/RY reads Z/RZ as a steady zero, and keying on presence
        // alone left the panel's right stick dead.
        fun hasAxis(axis: Int): Boolean =
            event.device?.getMotionRange(axis, event.source) != null
        if (event.deviceId != rightPairDeviceId) {
            rightPairDeviceId = event.deviceId
            rightPair.reset()
        }
        val useRxRy = rightPair.update(
            event.getAxisValue(MotionEvent.AXIS_Z),
            event.getAxisValue(MotionEvent.AXIS_RZ),
            event.getAxisValue(MotionEvent.AXIS_RX),
            event.getAxisValue(MotionEvent.AXIS_RY),
            hasZPair = hasAxis(MotionEvent.AXIS_Z) || hasAxis(MotionEvent.AXIS_RZ),
            hasRxPair = hasAxis(MotionEvent.AXIS_RX) || hasAxis(MotionEvent.AXIS_RY),
        )
        val rx = event.getAxisValue(
            if (useRxRy) MotionEvent.AXIS_RX else MotionEvent.AXIS_Z,
        )
        val slider = PanelNav.sliderStep(rx)
        if (slider == 0) {
            sliderDirection = 0
        } else if (PanelNav.stepDue(
                slider, sliderDirection, event.eventTime, sliderSteppedAt,
                PanelNav.SLIDER_REPEAT_MS,
            )
        ) {
            sliderDirection = slider
            sliderSteppedAt = event.eventTime
            stepSlider(slider)
        } else {
            sliderDirection = slider
        }

        val ryAxis = if (useRxRy) MotionEvent.AXIS_RY else MotionEvent.AXIS_RZ
        val ry = event.getAxisValue(ryAxis)
        // The device's own flat zone widens the scroll deadzone, so a
        // stick resting past the plain threshold does not scroll the
        // page by itself.
        val flat = event.device?.getMotionRange(ryAxis, event.source)?.flat ?: 0f
        scrollDeadzone = PanelNav.scrollDeadzone(flat)
        scrollPush = if (PanelNav.scrollPixels(ry, scrollDeadzone) == 0) 0f else ry
        armNavTicker()
        return true
    }

    /** One ticker beat: repeat whatever the sticks are still holding. */
    private fun tickSticks(nowMs: Long) {
        if (stickDirection != PanelNav.NONE &&
            nowMs - stickSteppedAt >= PanelNav.FOCUS_REPEAT_MS
        ) {
            stickSteppedAt = nowMs
            stepDirection(stickDirection)
        }
        if (sliderDirection != 0 &&
            nowMs - sliderSteppedAt >= PanelNav.SLIDER_REPEAT_MS
        ) {
            sliderSteppedAt = nowMs
            stepSlider(sliderDirection)
        }
        if (scrollPush != 0f && nowMs - scrollTickedAt >= PanelNav.SCROLL_TICK_MS) {
            scrollTickedAt = nowMs
            (tabPages.getOrNull(tab) as? ScrollView)?.scrollBy(
                0, PanelNav.scrollPixels(scrollPush, scrollDeadzone),
            )
        }
    }

    private fun stepDirection(direction: Int) {
        when (direction) {
            PanelNav.LEFT -> moveFocus(-1, horizontal = true)
            PanelNav.RIGHT -> moveFocus(1, horizontal = true)
            PanelNav.UP -> moveFocus(-1, horizontal = false)
            PanelNav.DOWN -> moveFocus(1, horizontal = false)
        }
    }

    private fun stepSlider(step: Int) {
        when (val focused = view.findFocus()) {
            is SeekBar -> adjustBar(focused, step)
            is SwitchCompat -> focused.isChecked = step > 0
            else -> Unit
        }
    }
}
