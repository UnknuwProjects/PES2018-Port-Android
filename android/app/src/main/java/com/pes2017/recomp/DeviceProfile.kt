package com.pes2017.recomp

import android.app.ActivityManager
import android.content.Context
import android.opengl.EGL14
import android.opengl.GLES20
import android.os.Build
import java.io.File

/**
 * What this phone can carry, as one of three tiers, and the settings each tier
 * starts from. The match is GPU-bound first (docs/performance.md), so the GPU
 * decides the tier; the CPU and the memory can only pull it down.
 *
 *   High    the Snapdragon 865's Adreno 650 and better: the defaults the port was tuned on.
 *   Medium  a step below (Adreno 640/642L/7xx entry, Mali-G68/G78/G610):
 *           a smaller scene with FSR to sharpen it back.
 *   Low     Helio G99 / Snapdragon 680-class (Mali-G57 MC2, Adreno 610-619):
 *           the smallest scene, no multisampling, and 30 frames a second.
 *           Medium is held to 45: steady frame times on a 60 Hz screen, and a lighter
 *           load than 60 (measured on a Snapdragon 865, which is High: 45 and 30 had the
 *           steadiest frames, 40 and 35 hitched).
 *
 * A Mali GPU starts with multisampling off whatever its tier: on the Mali
 * phones measured it bought little picture and cost real frame time, and
 * MaliSX2, the downloadable Mali driver, does not implement it at all.
 * Mali Medium also starts at 30 frames a second with frame generation on,
 * the pairing that halves the work per shown frame on a 60 Hz screen.
 * Every Mali tier starts from the saver bundle besides: the scene lowered
 * (60% in Medium, 70% in High), both adaptive scales on and every shader
 * compiled at boot — the settings that held a match steadiest on the Mali
 * phones measured, and the same bundle the pause panel's saver preset
 * stages in one tap. Low carries
 * that bundle on every GPU now, one step above Potato: the same helpers,
 * the scene a notch up from the slider's floor.
 *
 * The weakest presets — Potato, Low, and Mali Medium, the three bundles
 * that pair a 50-60% scene with FSR and frame generation — also turn on
 * the Testing tab's quality-first scaling and adaptive sharpening, and
 * put GPU dynamic resolution back on, since the quality timing acts
 * through its rule. Neither can blur the picture further: at these
 * ceilings (8/16 and 10/16) the quality floor is the ordinary 8/16
 * floor unchanged, so only the patience changes — longer over budget
 * before stepping down, sooner back up — and adaptive sharpening only
 * moves RCAS's stop count, a quarter stop stronger at a 50% scene,
 * clamped to the slider's own range, in passes FSR already runs. The
 * scene itself is not cut below Potato's 50% floor; the work is cut
 * instead (crowd off, multisampling off, 30 frames with generation).
 * Lean pass barriers stay a Testing switch for now: the ordering
 * argument holds on paper, but no phone has run it yet, and the weakest
 * phones should not be its first test.
 *
 * Nothing here is measured on a Low or Medium phone yet; the table is the
 * GPUs' relative throughput, not a benchmark.
 */
object DeviceProfile {

    enum class Tier { LOW, MEDIUM, HIGH }

    /** What the classifier saw, for the Settings line and the capture summary. */
    data class Specs(
        val gpu: String,
        val soc: String,
        val totalMemoryMB: Long,
        val fastCores: Int,
        val fastestMHz: Int,
    )

    data class Result(val tier: Tier, val specs: Specs, val reason: String)

    /**
     * Every performance and graphics setting a preset decides, in one
     * place: a preset is complete or it does not compile, because no
     * field is nullable and none has a default. The driver choice,
     * language, controls, ball size, HUD level and the display-shape
     * choices (screen-shape camera, fill screen) are not performance
     * or graphics quality, so no preset touches them. The unproven
     * Testing switches (lean barriers, frame generation lite,
     * undistorted HUD, guest CPU sampler) are set off by every
     * preset: tapping a preset is asking for a known bundle, and an
     * experiment is turned back on by hand afterwards. Bindless and
     * upload trim are the exceptions, on in every preset but Maxed:
     * both only remove per-draw allocation work, bindless falls back
     * to pooled descriptor sets where the driver offers no indexing,
     * and neither changes a pixel. Const trim joins them in Potato,
     * Low and the 540p bundle, where the constant copies it cuts are
     * the largest share of the frame.
     */
    data class Preset(
        val sceneScalePercent: Int,
        val renderScale: Int,
        val resolutionScale: Float,
        val crowd: CrowdMode,
        val multisampling: Boolean,
        val fsr: Boolean,
        val fsrSharpness: Float,
        val fpsLimit: Int,
        val frameGeneration: Boolean,
        val lockFps: Boolean,
        val lowMemory: Boolean,
        val heatScale: Boolean,
        val loadScale: Boolean,
        val prewarmAllShaders: Boolean,
        val perfHint: Boolean,
        val prefer60Hz: Boolean,
        val textureBudgetMB: Int,
        val testingCrowdReduced: Boolean,
        val gpuDynRes: Boolean,
        val cpuAffinity: Boolean,
        val displayPacing: Boolean,
        val bindless: Boolean,
        val hudFit: Boolean,
        val guestCpu: Boolean,
        val leanBarriers: Boolean,
        val dynResQuality: Boolean,
        val adaptiveSharpen: Boolean,
        val framegenLite: Boolean,
        val deepQueue: Boolean,
        val ambientCull: Boolean,
        val constTrim: Boolean,
        val uploadTrim: Boolean,
        val shadows: Boolean,
        val playerDetailLow: Boolean,
    )

    /** The setting names [Preset] decides, for the completeness test. */
    val PRESET_KEYS = listOf(
        "sceneScalePercent", "renderScale", "resolutionScale", "crowd",
        "multisampling", "fsr", "fsrSharpness", "fpsLimit",
        "frameGeneration", "lockFps", "lowMemory", "heatScale",
        "loadScale", "prewarmAllShaders", "perfHint", "prefer60Hz",
        "textureBudgetMB", "testingCrowdReduced", "gpuDynRes",
        "cpuAffinity", "displayPacing", "bindless", "hudFit",
        "guestCpu", "leanBarriers", "dynResQuality", "adaptiveSharpen",
        "framegenLite",
        "deepQueue",
        "ambientCull",
        "constTrim",
        "uploadTrim", "shadows", "playerDetailLow",
    )

    /** The FPS slider: 30..300 in steps of 1, then unlimited (0). */
    const val FPS_MIN = 30
    const val FPS_MAX = 300
    const val FPS_UNLIMITED = 0
    const val FPS_SLIDER_MAX = FPS_MAX - FPS_MIN + 1

    fun fpsForSlider(progress: Int): Int =
        if (progress >= FPS_SLIDER_MAX) FPS_UNLIMITED else FPS_MIN + progress.coerceAtLeast(0)

    fun sliderForFps(fpsLimit: Int): Int =
        if (fpsLimit == FPS_UNLIMITED) FPS_SLIDER_MAX
        else (fpsLimit.coerceIn(FPS_MIN, FPS_MAX) - FPS_MIN)

    fun validFpsLimit(fpsLimit: Int): Int =
        if (fpsLimit == FPS_UNLIMITED) FPS_UNLIMITED else fpsLimit.coerceIn(FPS_MIN, FPS_MAX)

    /**
     * What the frame-rate settings mean at a run's start. Lock FPS
     * does not move the limit: it tells dynamic resolution to aim
     * its budget at the limit the player picked (30 to 300, or unlimited) and to
     * give the picture's scale whatever range holding it takes.
     * Frame generation makes one frame between two real ones at 30,
     * so it only pairs with a 30 limit: a player who picks anything else
     * asked for that many real frames, and the stored
     * frame-generation choice must not quietly hand them 30 instead.
     */
    fun effectiveFrameRate(fpsLimit: Int, frameGeneration: Boolean): Pair<Int, Boolean> =
        fpsLimit to (frameGeneration && fpsLimit == 30)

    /** Whether a GL renderer string names a Mali GPU. */
    fun isMali(renderer: String): Boolean = renderer.lowercase().contains("mali")

    // With the heat rule on, the scene scale is the most the match will be drawn at and the
    // runtime lowers it (to 50%) as the phone heats, so Medium and Low start higher than they
    // would be fixed. The heat rule is on everywhere: on a Snapdragon 865 it dropped the picture and
    // held 57-60 fps in a match at thermal status 4. The load rule was left out of every preset
    // because on that phone the GPU pass time never went over budget in a slow match, so it never
    // acted; a Mali-G52 in Low has no such headroom, and the rule is the quickest way to keep the
    // frame time steady when it does not.
    //
    // The crowd steps with the scene: off in Potato and Low, reduced (sprite atlas
    // every other frame) in Medium, full in High and Maxed.
    // The scene ladder runs 50 (Potato), 60, 75, 85, 100 (Maxed), so each
    // preset is a clear step from its neighbours. Low sits one step above
    // Potato: the same load-reducing helpers, the scene at 60% instead of
    // the slider's 50% floor. lowMemory stays off
    // in Medium and High — the runtime already turns the vertex shadow off
    // by itself when MemTotal is 6 GB or less (perf.cpp), and forcing it
    // higher up cost CPU on 8 GB phones that have the RAM to spare — but
    // Low and Potato take it, where the phones are weakest.
    fun preset(tier: Tier, mali: Boolean = false): Preset {
        val base = when (tier) {
            Tier.HIGH -> bundle(85, crowd = CrowdMode.FULL, multisampling = true, fsr = false,
                fsrSharpness = 0.2f, fpsLimit = 60, frameGeneration = false, lowMemory = false,
                heatScale = true, loadScale = false, prewarmAllShaders = false,
                gpuDynRes = true, dynResQuality = false, adaptiveSharpen = false, textureBudgetMB = 1024, bindless = true, uploadTrim = true, lockFps = true)
            Tier.MEDIUM -> bundle(75, crowd = CrowdMode.REDUCED, multisampling = true, fsr = true,
                fsrSharpness = 0.2f, fpsLimit = 60, frameGeneration = false, lowMemory = false,
                heatScale = true, loadScale = false, prewarmAllShaders = false,
                gpuDynRes = true, dynResQuality = true, adaptiveSharpen = true, textureBudgetMB = 768, bindless = true, uploadTrim = true, lockFps = true)
            Tier.LOW -> bundle(60, crowd = CrowdMode.OFF, multisampling = false, fsr = true,
                fsrSharpness = 0.0f, fpsLimit = 30, frameGeneration = true, lowMemory = true,
                heatScale = true, loadScale = true, prewarmAllShaders = true,
                gpuDynRes = true, dynResQuality = true, adaptiveSharpen = true, textureBudgetMB = 512, bindless = true, uploadTrim = true, lockFps = true, shadows = false, playerDetailLow = true, constTrim = true)
        }
        if (!mali) return base
        // Mali starts without multisampling (see the note at the top), and
        // Mali Medium trades its 60 fps target for 30 with frame generation,
        // which is the load its GPUs held steady at on the phones measured.
        // Mali Medium and High also take the saver bundle (see the note at
        // the top): the scene down to 60% and 70%, the load rule on — a Mali GPU
        // has none of the headroom that made the rule idle on the
        // Snapdragon — and every shader compiled at boot. Low already
        // carries all of that on every GPU, so Mali changes nothing there.
        return when (tier) {
            Tier.MEDIUM -> base.copy(multisampling = false, fpsLimit = 30, frameGeneration = true, sceneScalePercent = 60, loadScale = true, prewarmAllShaders = true, lockFps = true)
            Tier.HIGH -> base.copy(multisampling = false, sceneScalePercent = 70, loadScale = true, prewarmAllShaders = true)
            Tier.LOW -> base
        }
    }

    /**
     * One preset, with the settings every preset shares stated once:
     * full-size surface, a texture budget sized to the tier, the performance
     * hint and 60 Hz screen on, affinity and display pacing on, the
     * reduced-crowd master on, and every unproven
     * Testing experiment off. What differs per preset is a parameter,
     * so no preset can quietly leave a setting undecided.
     */
    private fun bundle(
        sceneScalePercent: Int,
        renderScale: Int = 1,
        crowd: CrowdMode,
        multisampling: Boolean,
        fsr: Boolean,
        fsrSharpness: Float,
        fpsLimit: Int,
        frameGeneration: Boolean,
        lowMemory: Boolean,
        heatScale: Boolean,
        loadScale: Boolean,
        prewarmAllShaders: Boolean,
        gpuDynRes: Boolean,
        dynResQuality: Boolean,
        adaptiveSharpen: Boolean,
        textureBudgetMB: Int,
        bindless: Boolean = false,
        uploadTrim: Boolean = false,
        lockFps: Boolean = false,
        shadows: Boolean = true,
        playerDetailLow: Boolean = false,
        prefer60Hz: Boolean = true,
        constTrim: Boolean = false,
    ) = Preset(
        sceneScalePercent = sceneScalePercent,
        renderScale = renderScale,
        resolutionScale = 1.0f,
        crowd = crowd,
        multisampling = multisampling,
        fsr = fsr,
        fsrSharpness = fsrSharpness,
        fpsLimit = fpsLimit,
        frameGeneration = frameGeneration,
        lockFps = lockFps,
        lowMemory = lowMemory,
        heatScale = heatScale,
        loadScale = loadScale,
        prewarmAllShaders = prewarmAllShaders,
        perfHint = true,
        prefer60Hz = prefer60Hz,
        textureBudgetMB = textureBudgetMB,
        testingCrowdReduced = true,
        gpuDynRes = gpuDynRes,
        cpuAffinity = true,
        displayPacing = true,
        bindless = bindless,
        hudFit = false,
        guestCpu = false,
        leanBarriers = false,
        dynResQuality = dynResQuality,
        adaptiveSharpen = adaptiveSharpen,
        framegenLite = false,
        deepQueue = false,
        ambientCull = false,
        constTrim = constTrim,
        uploadTrim = uploadTrim,
        shadows = shadows,
        playerDetailLow = playerDetailLow,
    )

    fun apply(prefs: Prefs, tier: Tier, mali: Boolean = false) {
        write(prefs, preset(tier, mali), tier.name)
    }

    /**
     * The two ends of the preset row, beyond the detected tiers. Potato
     * is everything at its smallest: the scene at the slider's 50% floor
     * with FSR sharpening it back, crowd, the vertex shadow buffer and
     * multisampling cut, frame generation and both adaptive scales on,
     * and the weakest presets' quality switches (at the 50% ceiling the
     * quality floor is the ceiling itself, so they only sharpen and
     * keep the scaling patient if the scene is raised afterwards).
     * Maxed is the other end: the highest internal resolution the
     * renderer allows, every effect on, no adaptive lowering.
     */
    fun extremePreset(name: String): Preset = when (name) {
        PRESET_540P -> bundle(75, crowd = CrowdMode.OFF, multisampling = false, fsr = true,
            fsrSharpness = 0.2f, fpsLimit = 120, frameGeneration = false, lowMemory = false,
            heatScale = false, loadScale = false, prewarmAllShaders = true,
            gpuDynRes = false, dynResQuality = false, adaptiveSharpen = true, textureBudgetMB = 768, bindless = true, uploadTrim = true, lockFps = false, shadows = false, playerDetailLow = true, prefer60Hz = false, constTrim = true)
        PRESET_POTATO -> bundle(50, crowd = CrowdMode.OFF, multisampling = false, fsr = true,
            fsrSharpness = 0.0f, fpsLimit = 30, frameGeneration = true, lowMemory = true,
            heatScale = true, loadScale = true, prewarmAllShaders = true,
            gpuDynRes = true, dynResQuality = true, adaptiveSharpen = true, textureBudgetMB = 384, bindless = true, uploadTrim = true, lockFps = true, shadows = false, playerDetailLow = true, constTrim = true)
        else -> bundle(100, renderScale = MAX_RENDER_SCALE, crowd = CrowdMode.FULL,
            multisampling = true, fsr = false, fsrSharpness = 0.2f, fpsLimit = 60,
            frameGeneration = false, lowMemory = false, heatScale = false, loadScale = false,
            prewarmAllShaders = true, gpuDynRes = false, dynResQuality = false,
            adaptiveSharpen = false, textureBudgetMB = 1920, lockFps = true)
    }

    fun applyExtreme(prefs: Prefs, name: String) = write(prefs, extremePreset(name), name)

    private fun write(prefs: Prefs, p: Preset, name: String) {
        prefs.sceneScalePercent = p.sceneScalePercent
        prefs.renderScale = p.renderScale
        prefs.resolutionScale = p.resolutionScale
        prefs.crowd = p.crowd
        prefs.multisampling = p.multisampling
        prefs.fsr = p.fsr
        prefs.fsrSharpness = p.fsrSharpness
        prefs.fpsLimit = p.fpsLimit
        prefs.frameGeneration = p.frameGeneration
        prefs.lockFps = p.lockFps
        prefs.lowMemory = p.lowMemory
        prefs.heatScale = p.heatScale
        prefs.loadScale = p.loadScale
        prefs.prewarmAllShaders = p.prewarmAllShaders
        prefs.perfHint = p.perfHint
        prefs.prefer60Hz = p.prefer60Hz
        prefs.textureBudgetMB = p.textureBudgetMB
        prefs.testingCrowdReduced = p.testingCrowdReduced
        prefs.testingGpuDynRes = p.gpuDynRes
        prefs.testingCpuAffinity = p.cpuAffinity
        prefs.testingDisplayPacing = p.displayPacing
        prefs.testingBindless = p.bindless
        prefs.testingHudFit = p.hudFit
        prefs.testingGuestCpu = p.guestCpu
        prefs.testingLeanBarriers = p.leanBarriers
        prefs.testingDynResQuality = p.dynResQuality
        prefs.testingAdaptiveSharpen = p.adaptiveSharpen
        prefs.testingFramegenLite = p.framegenLite
        prefs.testingDeepQueue = p.deepQueue
        prefs.testingAmbientCull = p.ambientCull
        prefs.testingConstTrim = p.constTrim
        prefs.testingUploadTrim = p.uploadTrim
        prefs.shadows = p.shadows
        prefs.playerDetailLow = p.playerDetailLow
        prefs.preset = name
    }

    /**
     * The first time a version with presets runs: a player who never touched the
     * performance settings gets the detected tier; one who did is left as they
     * are, marked custom.
     */
    fun ensurePreset(context: Context, prefs: Prefs) {
        if (prefs.preset.isNotEmpty()) return
        if (prefs.hasTunedPerformance()) {
            prefs.preset = PRESET_CUSTOM
            return
        }
        val detected = detect(context, prefs)
        apply(prefs, detected.tier, isMali(detected.specs.gpu))
    }

    fun detect(context: Context, prefs: Prefs): Result {
        val specs = Specs(
            gpu = gpuName(prefs),
            soc = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) Build.SOC_MODEL else Build.HARDWARE,
            totalMemoryMB = totalMemoryMB(context),
            fastCores = fastCores(),
            fastestMHz = fastestMHz(),
        )
        return classify(specs)
    }

    /** Pure, so the table can be read and checked without a phone. */
    fun classify(specs: Specs): Result {
        val gpuTier = gpuTier(specs.gpu)
        // Two fast cores is a Helio G99's 2xA76: the guest's main thread and its
        // three spinning workers share them (docs/performance.md, the yield loops).
        val cpuCap = when {
            specs.fastestMHz in 1 until 2000 -> Tier.LOW
            specs.fastCores in 1..2 -> Tier.MEDIUM
            else -> Tier.HIGH
        }
        // The guest's 512 MB bank and the texture cache need room. totalMem is what
        // the kernel has after its own carve-outs: a 4 GB phone reports about
        // 3.6 GB, a 3 GB one about 2.8 GB, a 6 GB one about 5.5 GB.
        val memoryCap = when {
            specs.totalMemoryMB in 1 until 3200 -> Tier.LOW
            specs.totalMemoryMB in 1 until 4600 -> Tier.MEDIUM
            else -> Tier.HIGH
        }
        val gpuOrGuess = gpuTier ?: Tier.MEDIUM
        val tier = minOf(gpuOrGuess, cpuCap, memoryCap)
        val reason = when {
            tier == gpuOrGuess && gpuTier == null -> "GPU not in the table"
            tier == gpuOrGuess -> "GPU"
            tier == cpuCap -> "CPU, ${specs.fastCores} fast cores"
            else -> "memory"
        }
        return Result(tier, specs, reason)
    }

    /** The GPU's tier from its GL renderer string, or null for one not in the table. */
    fun gpuTier(renderer: String): Tier? {
        val name = renderer.lowercase()
        Regex("adreno[^0-9]*(\\d{3})").find(name)?.let {
            val model = it.groupValues[1].toInt()
            return when {
                model >= 730 -> Tier.HIGH              // 8 Gen 1 (730), 8 Gen 2 (740), 8s Gen 3 (735), 8 Gen 3 (750)
                model >= 710 -> Tier.MEDIUM            // 6 Gen 1 / 7s Gen 2 (710), 7 Gen 3 (720), 7+ Gen 2 (725), 7+ Gen 3 (732)
                model >= 650 -> Tier.HIGH              // 865 (650), 888 (660)
                model >= 640 -> Tier.MEDIUM            // 855 (640), 778G (642L), 7 Gen 1 (644)
                else -> Tier.LOW                       // 680 (610), 695 (619), 750G (619) and older
            }
        }
        if (name.contains("immortalis") || name.contains("xclipse")) return Tier.HIGH
        Regex("mali-g(\\d{2,3})").find(name)?.let {
            val model = it.groupValues[1].toInt()
            // Mali-G57/G52 come in two to six cores; the Helio and Dimensity 6xxx parts are MC2/MC3.
            val cores = Regex("mc(\\d+)|mp(\\d+)").find(name)?.groupValues?.drop(1)?.firstOrNull { c -> c.isNotEmpty() }?.toInt() ?: 0
            return when {
                model >= 710 -> Tier.HIGH              // G710, G715, G720, G925 (Dimensity 8100-9400, Tensor G2+)
                model in 610..699 -> Tier.MEDIUM       // G610, G615 (Dimensity 7xxx/8xxx)
                model >= 77 && model < 100 -> Tier.MEDIUM  // G77, G78 (Exynos 990/2100, Tensor G1)
                model == 68 -> Tier.MEDIUM             // Dimensity 1080, 7050 (MC4)
                model == 76 && cores >= 5 -> Tier.MEDIUM   // Kirin 980/990, Exynos 9820 (MP10-MP16)
                else -> Tier.LOW                       // G57 MC2 (Helio G99), G52, G51, G31, G76 MC4
            }
        }
        if (name.contains("powervr")) return Tier.LOW
        return null
    }

    // ---- reading the phone ------------------------------------------------

    /**
     * The GL renderer string ("Adreno (TM) 650", "Mali-G57 MC2"): the same GPU the
     * Vulkan device is, and a pbuffer context is the cheapest way to ask. Read
     * once and kept, keyed by the build, so a driver update reads it again.
     */
    private fun gpuName(prefs: Prefs): String {
        val key = Build.FINGERPRINT
        prefs.cachedGpu(key)?.let { return it }
        val name = try { readGlRenderer() } catch (_: Throwable) { "" }
        if (name.isNotEmpty()) prefs.cacheGpu(key, name)
        return name
    }

    private fun readGlRenderer(): String {
        val display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        if (display == EGL14.EGL_NO_DISPLAY) return ""
        val version = IntArray(2)
        if (!EGL14.eglInitialize(display, version, 0, version, 1)) return ""
        try {
            val configs = arrayOfNulls<android.opengl.EGLConfig>(1)
            val count = IntArray(1)
            val attributes = intArrayOf(
                EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                EGL14.EGL_NONE,
            )
            if (!EGL14.eglChooseConfig(display, attributes, 0, configs, 0, 1, count, 0) || count[0] == 0) return ""
            val context = EGL14.eglCreateContext(
                display, configs[0], EGL14.EGL_NO_CONTEXT,
                intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0,
            )
            if (context == EGL14.EGL_NO_CONTEXT) return ""
            val surface = EGL14.eglCreatePbufferSurface(
                display, configs[0], intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE), 0,
            )
            try {
                if (!EGL14.eglMakeCurrent(display, surface, surface, context)) return ""
                return GLES20.glGetString(GLES20.GL_RENDERER) ?: ""
            } finally {
                EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
                if (surface != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, surface)
                EGL14.eglDestroyContext(display, context)
            }
        } finally {
            EGL14.eglTerminate(display)
        }
    }

    private fun totalMemoryMB(context: Context): Long {
        val manager = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return 0
        val info = ActivityManager.MemoryInfo()
        manager.getMemoryInfo(info)
        return info.totalMem / (1024 * 1024)
    }

    private fun cpuNumber(cpu: Int, file: String): Long =
        try { File("/sys/devices/system/cpu/cpu$cpu/$file").readText().trim().toLong() } catch (_: Throwable) { 0 }

    /**
     * The cores that count as fast. cpu_capacity is the scheduler's own measure of
     * a core (1024 for the best) and it sees what a clock cannot: a Helio G99's
     * A55s clock at 2.0 GHz, within 10% of its A76s, at about half their speed.
     * Without it, the clock within 15% of the fastest.
     */
    private fun fastCores(): Int {
        val cores = Runtime.getRuntime().availableProcessors().coerceAtLeast(1)
        val capacity = (0 until cores).map { cpuNumber(it, "cpu_capacity") }
        if (capacity.any { it > 0 }) {
            val best = capacity.max()
            return capacity.count { it >= best * 6 / 10 }
        }
        val clock = (0 until cores).map { cpuNumber(it, "cpufreq/cpuinfo_max_freq") }
        val best = clock.max()
        return if (best > 0) clock.count { it >= best * 85 / 100 } else cores
    }

    private fun fastestMHz(): Int {
        val cores = Runtime.getRuntime().availableProcessors().coerceAtLeast(1)
        return ((0 until cores).maxOf { cpuNumber(it, "cpufreq/cpuinfo_max_freq") } / 1000).toInt()
    }

    const val PRESET_CUSTOM = "CUSTOM"
    const val PRESET_POTATO = "POTATO"
    const val PRESET_MAXED = "MAXED"
    const val PRESET_540P = "P540"

    /** The renderer's own cap (PES17_SCALE); it lowers itself to the device's image limit. */
    const val MAX_RENDER_SCALE = 4
}
