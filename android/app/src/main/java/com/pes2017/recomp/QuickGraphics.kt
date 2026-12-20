package com.pes2017.recomp

import android.app.Activity
import android.content.Intent

/**
 * The picture and performance values, and the two roads they travel.
 *
 * Most settings act at once: the panel previews them in the running match
 * (GameActivity sends them through the runtime's live switches) and the
 * footer's Save stores them. The rest are read once as a run starts —
 * internal resolution, MSAA, the bindless table, the deep queue, the
 * camera aspect, affinity, the sampler, prewarm, low memory, the perf
 * hint, the surface scale and the language — so they stay staged behind
 * "Apply & restart", which hands the whole [Values] to the launcher in an
 * intent; the launcher stores it ([takeRelaunch]) and starts the match
 * again. [Values.liveSameAs] and [Values.restartSameAs] keep the two
 * apart, so a live change never asks for a restart and a restart change
 * is never silently saved as if it had applied.
 */
object QuickGraphics {

    const val EXTRA_RELAUNCH = "pes17.relaunch"
    private const val X_SCENE = "gfx_scene"
    private const val X_SCALE = "gfx_scale"
    private const val X_MSAA = "gfx_msaa"
    private const val X_FSR = "gfx_fsr"
    private const val X_FPS = "gfx_fps"
    private const val X_HEAT = "gfx_heat"
    private const val X_LOADSCALE = "gfx_loadscale"
    private const val X_CROWD = "gfx_crowd"
    private const val X_TESTING_CROWD_REDUCED = "gfx_testing_crowd_reduced"
    private const val X_TESTING_GPU_DYNRES = "gfx_testing_gpu_dynres"
    private const val X_TESTING_CPU_AFFINITY = "gfx_testing_cpu_affinity"
    private const val X_TESTING_DISPLAY_PACING = "gfx_testing_display_pacing"
    private const val X_TESTING_BINDLESS = "gfx_testing_bindless"
    private const val X_TESTING_HUD_FIT = "gfx_testing_hud_fit"
    private const val X_TESTING_GUEST_CPU = "gfx_testing_guest_cpu"
    private const val X_TESTING_LEAN_BARRIERS = "gfx_testing_lean_barriers"
    private const val X_TESTING_DYNRES_QUALITY = "gfx_testing_dynres_quality"
    private const val X_TESTING_ADAPTIVE_SHARPEN = "gfx_testing_adaptive_sharpen"
    private const val X_TESTING_FRAMEGEN_LITE = "gfx_testing_framegen_lite"
    private const val X_TESTING_DEEP_QUEUE = "gfx_testing_deep_queue"
    private const val X_TESTING_AMBIENT_CULL = "gfx_testing_ambient_cull"
    private const val X_TESTING_CONST_TRIM = "gfx_testing_const_trim"
    private const val X_TESTING_UPLOAD_TRIM = "gfx_testing_upload_trim"
    private const val X_CHEAT_NO_FOUL = "gfx_cheat_no_foul"
    private const val X_CHEAT_NO_OFFSIDE = "gfx_cheat_no_offside"
    private const val X_CHEAT_SUPER_SHOT = "gfx_cheat_super_shot"
    private const val X_CHEAT_HIDE_REFEREE = "gfx_cheat_hide_referee"
    private const val X_CHEAT_HIDE_LINESMEN = "gfx_cheat_hide_linesmen"
    private const val X_CHEAT_TURBO = "gfx_cheat_turbo"
    private const val X_CHEAT_FOUL_CHANCE = "gfx_cheat_foul_chance"
    private const val X_CHEAT_OFFSIDE_CHANCE = "gfx_cheat_offside_chance"
    private const val X_CHEAT_SHOT_POWER = "gfx_cheat_shot_power"
    private const val X_CHEAT_TURBO_RATE = "gfx_cheat_turbo_rate"
    private const val X_LOWMEM = "gfx_lowmem"
    private const val X_PRESET = "gfx_preset"
    private const val X_SHARP = "gfx_sharp"
    private const val X_FRAMEGEN = "gfx_framegen"
    private const val X_WIDESCREEN = "gfx_widescreen"
    private const val X_FILL = "gfx_fill"
    private const val X_PERFHINT = "gfx_perfhint"
    private const val X_TEXTURE = "gfx_texture"
    private const val X_BALL = "gfx_ball"
    private const val X_PREWARM = "gfx_prewarm"
    private const val X_LOCK_FPS = "gfx_lock_fps"
    private const val X_RESOLUTION = "gfx_resolution"
    private const val X_LANGUAGE = "gfx_language"
    private const val X_PREFER_60HZ = "gfx_prefer_60hz"
    private const val X_SHADOWS = "gfx_shadows"
    private const val X_PLAYER_DETAIL_LOW = "gfx_player_detail_low"

    /** Every restart-only setting the pause panel can stage, in one place. */
    class Values(
        var scene: Int,
        var scale: Int,
        var msaa: Boolean,
        var fsr: Boolean,
        var fsrSharpness: Float,
        var fps: Int,
        var heat: Boolean,
        var loadScale: Boolean,
        var crowd: CrowdMode,
        var lowMemory: Boolean,
        var preset: String,
        var frameGeneration: Boolean,
        var widescreen: Boolean,
        var fillScreen: Boolean,
        var perfHint: Boolean,
        var textureBudgetMB: Int,
        var ballScale: Int,
        /** Compile every shader at boot (PES17_SHADER_PREWARM_ALL): read as a run starts, like the rest. */
        var prewarm: Boolean,
        /** AppLanguage's stored value: the panel stages the one language choice here too. */
        var language: String,
        /** The Testing tab's reduced-crowd master switch, staged like the rest. */
        var testingCrowdReduced: Boolean,
        /** The Testing tab's GPU dynamic resolution switch, staged like the rest. */
        var testingGpuDynRes: Boolean,
        /** The Testing tab's CPU affinity switch, staged like the rest. */
        var testingCpuAffinity: Boolean,
        /** The Testing tab's display pacing switch, staged like the rest. */
        var testingDisplayPacing: Boolean,
        /** The Testing tab's bindless descriptors switch, staged like the rest. */
        var testingBindless: Boolean,
        /** The Testing tab's undistorted-HUD switch, staged like the rest. */
        var testingHudFit: Boolean,
        /** The Testing tab's guest CPU sampler switch, staged like the rest. */
        var testingGuestCpu: Boolean,
        /** The Testing tab's lean pass barriers switch, staged like the rest. */
        var testingLeanBarriers: Boolean,
        /** The Testing tab's quality-first dynamic resolution switch, staged like the rest. */
        var testingDynResQuality: Boolean,
        /** The Testing tab's adaptive FSR sharpening switch, staged like the rest. */
        var testingAdaptiveSharpen: Boolean,
        /** Lock FPS (Prefs.lockFps), staged like the rest. */
        var lockFps: Boolean,
        /** The surface resolution scale, staged so a preset can set it whole. */
        var resolutionScale: Float,
        /** The Testing tab's frame generation lite switch, staged like the rest. */
        var testingFramegenLite: Boolean,
        var testingDeepQueue: Boolean,
        var testingAmbientCull: Boolean,
        var testingConstTrim: Boolean,
        var testingUploadTrim: Boolean,
        /** Match cheats (pause panel > Cheats), staged and live like the rest. */
        var cheatNoFoul: Boolean = false,
        var cheatNoOffside: Boolean = false,
        var cheatSuperShot: Boolean = false,
        var cheatHideReferee: Boolean = false,
        var cheatHideLinesmen: Boolean = false,
        var cheatTurbo: Boolean = false,
        var cheatFoulChance: Int = 100,
        var cheatOffsideChance: Int = 100,
        var cheatShotPower: Int = 250,
        var cheatTurboRate: Int = 5,
        var shadows: Boolean = true,
        var playerDetailLow: Boolean = false,
        /** Ask the display for 60 Hz at limits up to 60 (Prefs.prefer60Hz), live like the rest. */
        var prefer60Hz: Boolean = true,
    ) {
        /** True while the staged values are exactly what is already stored. */
        fun sameAs(prefs: Prefs): Boolean =
            scene == prefs.sceneScalePercent && scale == prefs.renderScale &&
                msaa == prefs.multisampling && fsr == prefs.fsr &&
                fsrSharpness == prefs.fsrSharpness && fps == prefs.fpsLimit &&
                heat == prefs.heatScale && loadScale == prefs.loadScale &&
                crowd == prefs.crowd && lowMemory == prefs.lowMemory &&
                preset == prefs.preset && frameGeneration == prefs.frameGeneration &&
                widescreen == prefs.widescreen && fillScreen == prefs.fillScreen &&
                perfHint == prefs.perfHint && textureBudgetMB == prefs.textureBudgetMB &&
                ballScale == prefs.ballScalePercent && prewarm == prefs.prewarmAllShaders &&
                language == prefs.appLanguage.stored &&
                testingCrowdReduced == prefs.testingCrowdReduced &&
                testingGpuDynRes == prefs.testingGpuDynRes &&
                testingCpuAffinity == prefs.testingCpuAffinity &&
                testingDisplayPacing == prefs.testingDisplayPacing &&
                testingBindless == prefs.testingBindless &&
                testingHudFit == prefs.testingHudFit &&
                testingGuestCpu == prefs.testingGuestCpu &&
                testingLeanBarriers == prefs.testingLeanBarriers &&
                testingDynResQuality == prefs.testingDynResQuality &&
                testingAdaptiveSharpen == prefs.testingAdaptiveSharpen &&
                lockFps == prefs.lockFps && resolutionScale == prefs.resolutionScale &&
                testingFramegenLite == prefs.testingFramegenLite &&
                testingDeepQueue == prefs.testingDeepQueue &&
                testingAmbientCull == prefs.testingAmbientCull &&
                testingConstTrim == prefs.testingConstTrim &&
                testingUploadTrim == prefs.testingUploadTrim &&
                cheatNoFoul == prefs.cheatNoFoul && cheatNoOffside == prefs.cheatNoOffside &&
                cheatSuperShot == prefs.cheatSuperShot &&
                cheatHideReferee == prefs.cheatHideReferee &&
                cheatHideLinesmen == prefs.cheatHideLinesmen &&
                cheatTurbo == prefs.cheatTurbo && cheatFoulChance == prefs.cheatFoulChance &&
                cheatOffsideChance == prefs.cheatOffsideChance && cheatShotPower == prefs.cheatShotPower &&
                cheatTurboRate == prefs.cheatTurboRate && shadows == prefs.shadows &&
                playerDetailLow == prefs.playerDetailLow &&
                prefer60Hz == prefs.prefer60Hz

        /** True while every live setting is exactly what is already stored. */
        fun liveSameAs(prefs: Prefs): Boolean =
            scene == prefs.sceneScalePercent && fsr == prefs.fsr &&
                fsrSharpness == prefs.fsrSharpness && fps == prefs.fpsLimit &&
                heat == prefs.heatScale && loadScale == prefs.loadScale &&
                crowd == prefs.crowd && frameGeneration == prefs.frameGeneration &&
                fillScreen == prefs.fillScreen && textureBudgetMB == prefs.textureBudgetMB &&
                ballScale == prefs.ballScalePercent && lockFps == prefs.lockFps &&
                testingCrowdReduced == prefs.testingCrowdReduced &&
                testingGpuDynRes == prefs.testingGpuDynRes &&
                testingDisplayPacing == prefs.testingDisplayPacing &&
                testingHudFit == prefs.testingHudFit &&
                testingLeanBarriers == prefs.testingLeanBarriers &&
                testingDynResQuality == prefs.testingDynResQuality &&
                testingAdaptiveSharpen == prefs.testingAdaptiveSharpen &&
                testingFramegenLite == prefs.testingFramegenLite &&
                testingAmbientCull == prefs.testingAmbientCull &&
                testingConstTrim == prefs.testingConstTrim &&
                testingUploadTrim == prefs.testingUploadTrim &&
                cheatNoFoul == prefs.cheatNoFoul && cheatNoOffside == prefs.cheatNoOffside &&
                cheatSuperShot == prefs.cheatSuperShot &&
                cheatHideReferee == prefs.cheatHideReferee &&
                cheatHideLinesmen == prefs.cheatHideLinesmen &&
                cheatTurbo == prefs.cheatTurbo && cheatFoulChance == prefs.cheatFoulChance &&
                cheatOffsideChance == prefs.cheatOffsideChance && cheatShotPower == prefs.cheatShotPower &&
                cheatTurboRate == prefs.cheatTurboRate && shadows == prefs.shadows &&
                playerDetailLow == prefs.playerDetailLow &&
                prefer60Hz == prefs.prefer60Hz

        /** True while every restart-only setting is exactly what is stored. */
        fun restartSameAs(prefs: Prefs): Boolean =
            scale == prefs.renderScale && msaa == prefs.multisampling &&
                lowMemory == prefs.lowMemory && widescreen == prefs.widescreen &&
                perfHint == prefs.perfHint && prewarm == prefs.prewarmAllShaders &&
                language == prefs.appLanguage.stored &&
                testingCpuAffinity == prefs.testingCpuAffinity &&
                testingBindless == prefs.testingBindless &&
                testingGuestCpu == prefs.testingGuestCpu &&
                testingDeepQueue == prefs.testingDeepQueue &&
                resolutionScale == prefs.resolutionScale

        /**
         * Store the live settings (the panel's Save). The preset name is
         * stored only when nothing restart-only is waiting: until then the
         * stored name still describes the stored restart settings, and the
         * panel's staged name takes over through the restart road.
         */
        fun storeLive(prefs: Prefs) {
            prefs.sceneScalePercent = scene
            prefs.fsr = fsr
            prefs.fsrSharpness = fsrSharpness
            prefs.fpsLimit = fps
            prefs.heatScale = heat
            prefs.loadScale = loadScale
            prefs.crowd = crowd
            prefs.frameGeneration = frameGeneration
            prefs.fillScreen = fillScreen
            prefs.textureBudgetMB = textureBudgetMB
            prefs.ballScalePercent = ballScale
            prefs.lockFps = lockFps
            prefs.testingCrowdReduced = testingCrowdReduced
            prefs.testingGpuDynRes = testingGpuDynRes
            prefs.testingDisplayPacing = testingDisplayPacing
            prefs.testingHudFit = testingHudFit
            prefs.testingLeanBarriers = testingLeanBarriers
            prefs.testingDynResQuality = testingDynResQuality
            prefs.testingAdaptiveSharpen = testingAdaptiveSharpen
            prefs.testingFramegenLite = testingFramegenLite
            prefs.testingAmbientCull = testingAmbientCull
            prefs.testingConstTrim = testingConstTrim
            prefs.testingUploadTrim = testingUploadTrim
            prefs.cheatNoFoul = cheatNoFoul
            prefs.cheatNoOffside = cheatNoOffside
            prefs.cheatSuperShot = cheatSuperShot
            prefs.cheatHideReferee = cheatHideReferee
            prefs.cheatHideLinesmen = cheatHideLinesmen
            prefs.cheatTurbo = cheatTurbo
            prefs.cheatFoulChance = cheatFoulChance
            prefs.cheatOffsideChance = cheatOffsideChance
            prefs.cheatShotPower = cheatShotPower
            prefs.cheatTurboRate = cheatTurboRate
            prefs.shadows = shadows
            prefs.playerDetailLow = playerDetailLow
            prefs.prefer60Hz = prefer60Hz
            if (restartSameAs(prefs)) prefs.preset = preset
        }

        companion object {
            fun from(prefs: Prefs) = Values(
                prefs.sceneScalePercent, prefs.renderScale, prefs.multisampling, prefs.fsr,
                prefs.fsrSharpness, prefs.fpsLimit, prefs.heatScale, prefs.loadScale,
                prefs.crowd, prefs.lowMemory, prefs.preset, prefs.frameGeneration,
                prefs.widescreen, prefs.fillScreen, prefs.perfHint, prefs.textureBudgetMB,
                prefs.ballScalePercent, prefs.prewarmAllShaders, prefs.appLanguage.stored,
                prefs.testingCrowdReduced, prefs.testingGpuDynRes, prefs.testingCpuAffinity,
                prefs.testingDisplayPacing, prefs.testingBindless, prefs.testingHudFit,
                prefs.testingGuestCpu, prefs.testingLeanBarriers, prefs.testingDynResQuality,
                prefs.testingAdaptiveSharpen, prefs.lockFps, prefs.resolutionScale,
                prefs.testingFramegenLite,
                prefs.testingDeepQueue,
                prefs.testingAmbientCull,
                prefs.testingConstTrim,
                prefs.testingUploadTrim,
                prefs.cheatNoFoul, prefs.cheatNoOffside, prefs.cheatSuperShot,
                prefs.cheatHideReferee, prefs.cheatHideLinesmen, prefs.cheatTurbo,
                prefs.cheatFoulChance, prefs.cheatOffsideChance, prefs.cheatShotPower,
                prefs.cheatTurboRate, prefs.shadows, prefs.playerDetailLow, prefs.prefer60Hz,
            )
        }
    }

    /** The intent that carries staged values to the launcher for storing. */
    fun relaunchIntent(activity: Activity, v: Values): Intent =
        Intent(activity, MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            .putExtra(EXTRA_RELAUNCH, true)
            .putExtra(X_SCENE, v.scene).putExtra(X_SCALE, v.scale).putExtra(X_MSAA, v.msaa)
            .putExtra(X_FSR, v.fsr).putExtra(X_FPS, v.fps).putExtra(X_HEAT, v.heat)
            .putExtra(X_LOADSCALE, v.loadScale).putExtra(X_CROWD, v.crowd.name)
            .putExtra(X_LOWMEM, v.lowMemory).putExtra(X_PRESET, v.preset)
            .putExtra(X_SHARP, v.fsrSharpness).putExtra(X_FRAMEGEN, v.frameGeneration)
            .putExtra(X_WIDESCREEN, v.widescreen).putExtra(X_FILL, v.fillScreen)
            .putExtra(X_PERFHINT, v.perfHint).putExtra(X_TEXTURE, v.textureBudgetMB)
            .putExtra(X_BALL, v.ballScale).putExtra(X_PREWARM, v.prewarm)
            .putExtra(X_LANGUAGE, v.language)
            .putExtra(X_TESTING_CROWD_REDUCED, v.testingCrowdReduced)
            .putExtra(X_TESTING_GPU_DYNRES, v.testingGpuDynRes)
            .putExtra(X_TESTING_CPU_AFFINITY, v.testingCpuAffinity)
            .putExtra(X_TESTING_DISPLAY_PACING, v.testingDisplayPacing)
            .putExtra(X_TESTING_BINDLESS, v.testingBindless)
            .putExtra(X_TESTING_HUD_FIT, v.testingHudFit)
            .putExtra(X_TESTING_GUEST_CPU, v.testingGuestCpu)
            .putExtra(X_TESTING_LEAN_BARRIERS, v.testingLeanBarriers)
            .putExtra(X_TESTING_DYNRES_QUALITY, v.testingDynResQuality)
            .putExtra(X_TESTING_ADAPTIVE_SHARPEN, v.testingAdaptiveSharpen)
            .putExtra(X_LOCK_FPS, v.lockFps).putExtra(X_RESOLUTION, v.resolutionScale)
            .putExtra(X_TESTING_FRAMEGEN_LITE, v.testingFramegenLite)
            .putExtra(X_TESTING_DEEP_QUEUE, v.testingDeepQueue)
            .putExtra(X_TESTING_AMBIENT_CULL, v.testingAmbientCull)
            .putExtra(X_TESTING_CONST_TRIM, v.testingConstTrim)
            .putExtra(X_TESTING_UPLOAD_TRIM, v.testingUploadTrim)
            .putExtra(X_CHEAT_NO_FOUL, v.cheatNoFoul)
            .putExtra(X_CHEAT_NO_OFFSIDE, v.cheatNoOffside)
            .putExtra(X_CHEAT_SUPER_SHOT, v.cheatSuperShot)
            .putExtra(X_CHEAT_HIDE_REFEREE, v.cheatHideReferee)
            .putExtra(X_CHEAT_HIDE_LINESMEN, v.cheatHideLinesmen)
            .putExtra(X_CHEAT_TURBO, v.cheatTurbo)
            .putExtra(X_CHEAT_FOUL_CHANCE, v.cheatFoulChance)
            .putExtra(X_CHEAT_OFFSIDE_CHANCE, v.cheatOffsideChance)
            .putExtra(X_CHEAT_SHOT_POWER, v.cheatShotPower)
            .putExtra(X_CHEAT_TURBO_RATE, v.cheatTurboRate)
            .putExtra(X_PREFER_60HZ, v.prefer60Hz)
            .putExtra(X_SHADOWS, v.shadows)
            .putExtra(X_PLAYER_DETAIL_LOW, v.playerDetailLow)

    /** In the launcher: store what the match sent. True when this intent asked for a relaunch. */
    fun takeRelaunch(intent: Intent?, prefs: Prefs): Boolean {
        if (intent == null || !intent.getBooleanExtra(EXTRA_RELAUNCH, false)) return false
        intent.removeExtra(EXTRA_RELAUNCH)
        if (intent.hasExtra(X_SCENE)) {
            prefs.sceneScalePercent = intent.getIntExtra(X_SCENE, prefs.sceneScalePercent)
            prefs.renderScale = intent.getIntExtra(X_SCALE, prefs.renderScale)
            prefs.multisampling = intent.getBooleanExtra(X_MSAA, prefs.multisampling)
            prefs.fsr = intent.getBooleanExtra(X_FSR, prefs.fsr)
            prefs.fpsLimit = intent.getIntExtra(X_FPS, prefs.fpsLimit)
            prefs.heatScale = intent.getBooleanExtra(X_HEAT, prefs.heatScale)
            prefs.loadScale = intent.getBooleanExtra(X_LOADSCALE, prefs.loadScale)
            prefs.crowd = CrowdMode.values()
                .firstOrNull { it.name == intent.getStringExtra(X_CROWD) } ?: prefs.crowd
            prefs.lowMemory = intent.getBooleanExtra(X_LOWMEM, prefs.lowMemory)
            prefs.preset = intent.getStringExtra(X_PRESET) ?: prefs.preset
        }
        if (intent.hasExtra(X_SHARP)) {
            prefs.fsrSharpness = intent.getFloatExtra(X_SHARP, prefs.fsrSharpness)
            prefs.frameGeneration = intent.getBooleanExtra(X_FRAMEGEN, prefs.frameGeneration)
            prefs.widescreen = intent.getBooleanExtra(X_WIDESCREEN, prefs.widescreen)
            prefs.fillScreen = intent.getBooleanExtra(X_FILL, prefs.fillScreen)
            prefs.perfHint = intent.getBooleanExtra(X_PERFHINT, prefs.perfHint)
            prefs.textureBudgetMB = intent.getIntExtra(X_TEXTURE, prefs.textureBudgetMB)
            prefs.ballScalePercent = intent.getIntExtra(X_BALL, prefs.ballScalePercent)
        }
        // Prewarm stands on its own too, like the language below: the
        // panel's saver preset stages it, and storing it must not wait on
        // one of the picture blocks above having been sent.
        if (intent.hasExtra(X_PREWARM)) {
            prefs.prewarmAllShaders = intent.getBooleanExtra(X_PREWARM, prefs.prewarmAllShaders)
        }
        // The Testing switches stand on their own too: a preset sets
        // them, but storing them must not wait on a picture block.
        if (intent.hasExtra(X_TESTING_CROWD_REDUCED)) {
            prefs.testingCrowdReduced =
                intent.getBooleanExtra(X_TESTING_CROWD_REDUCED, prefs.testingCrowdReduced)
        }
        if (intent.hasExtra(X_TESTING_GPU_DYNRES)) {
            prefs.testingGpuDynRes =
                intent.getBooleanExtra(X_TESTING_GPU_DYNRES, prefs.testingGpuDynRes)
        }
        if (intent.hasExtra(X_TESTING_CPU_AFFINITY)) {
            prefs.testingCpuAffinity =
                intent.getBooleanExtra(X_TESTING_CPU_AFFINITY, prefs.testingCpuAffinity)
        }
        if (intent.hasExtra(X_TESTING_DISPLAY_PACING)) {
            prefs.testingDisplayPacing =
                intent.getBooleanExtra(X_TESTING_DISPLAY_PACING, prefs.testingDisplayPacing)
        }
        if (intent.hasExtra(X_TESTING_BINDLESS)) {
            prefs.testingBindless =
                intent.getBooleanExtra(X_TESTING_BINDLESS, prefs.testingBindless)
        }
        if (intent.hasExtra(X_TESTING_HUD_FIT)) {
            prefs.testingHudFit =
                intent.getBooleanExtra(X_TESTING_HUD_FIT, prefs.testingHudFit)
        }
        if (intent.hasExtra(X_TESTING_GUEST_CPU)) {
            prefs.testingGuestCpu =
                intent.getBooleanExtra(X_TESTING_GUEST_CPU, prefs.testingGuestCpu)
        }
        if (intent.hasExtra(X_TESTING_LEAN_BARRIERS)) {
            prefs.testingLeanBarriers =
                intent.getBooleanExtra(X_TESTING_LEAN_BARRIERS, prefs.testingLeanBarriers)
        }
        if (intent.hasExtra(X_TESTING_DYNRES_QUALITY)) {
            prefs.testingDynResQuality =
                intent.getBooleanExtra(X_TESTING_DYNRES_QUALITY, prefs.testingDynResQuality)
        }
        if (intent.hasExtra(X_TESTING_ADAPTIVE_SHARPEN)) {
            prefs.testingAdaptiveSharpen =
                intent.getBooleanExtra(X_TESTING_ADAPTIVE_SHARPEN, prefs.testingAdaptiveSharpen)
        }
        if (intent.hasExtra(X_LOCK_FPS)) {
            prefs.lockFps = intent.getBooleanExtra(X_LOCK_FPS, prefs.lockFps)
        }
        if (intent.hasExtra(X_RESOLUTION)) {
            prefs.resolutionScale = intent.getFloatExtra(X_RESOLUTION, prefs.resolutionScale)
        }
        if (intent.hasExtra(X_TESTING_FRAMEGEN_LITE)) {
            prefs.testingFramegenLite =
                intent.getBooleanExtra(X_TESTING_FRAMEGEN_LITE, prefs.testingFramegenLite)
        }
        if (intent.hasExtra(X_TESTING_DEEP_QUEUE)) {
            prefs.testingDeepQueue =
                intent.getBooleanExtra(X_TESTING_DEEP_QUEUE, prefs.testingDeepQueue)
        }
        if (intent.hasExtra(X_TESTING_AMBIENT_CULL)) {
            prefs.testingAmbientCull =
                intent.getBooleanExtra(X_TESTING_AMBIENT_CULL, prefs.testingAmbientCull)
        }
        if (intent.hasExtra(X_TESTING_CONST_TRIM)) {
            prefs.testingConstTrim =
                intent.getBooleanExtra(X_TESTING_CONST_TRIM, prefs.testingConstTrim)
        }
        if (intent.hasExtra(X_TESTING_UPLOAD_TRIM)) {
            prefs.testingUploadTrim =
                intent.getBooleanExtra(X_TESTING_UPLOAD_TRIM, prefs.testingUploadTrim)
        }
        if (intent.hasExtra(X_CHEAT_NO_FOUL)) {
            prefs.cheatNoFoul = intent.getBooleanExtra(X_CHEAT_NO_FOUL, prefs.cheatNoFoul)
            prefs.cheatNoOffside =
                intent.getBooleanExtra(X_CHEAT_NO_OFFSIDE, prefs.cheatNoOffside)
            prefs.cheatSuperShot =
                intent.getBooleanExtra(X_CHEAT_SUPER_SHOT, prefs.cheatSuperShot)
            prefs.cheatHideReferee =
                intent.getBooleanExtra(X_CHEAT_HIDE_REFEREE, prefs.cheatHideReferee)
            prefs.cheatHideLinesmen =
                intent.getBooleanExtra(X_CHEAT_HIDE_LINESMEN, prefs.cheatHideLinesmen)
            prefs.cheatTurbo = intent.getBooleanExtra(X_CHEAT_TURBO, prefs.cheatTurbo)
            prefs.cheatFoulChance = intent.getIntExtra(X_CHEAT_FOUL_CHANCE, prefs.cheatFoulChance)
            prefs.cheatOffsideChance = intent.getIntExtra(X_CHEAT_OFFSIDE_CHANCE, prefs.cheatOffsideChance)
            prefs.cheatShotPower = intent.getIntExtra(X_CHEAT_SHOT_POWER, prefs.cheatShotPower)
            prefs.cheatTurboRate = intent.getIntExtra(X_CHEAT_TURBO_RATE, prefs.cheatTurboRate)
        }
        // The live picture switches stand on their own too: a preset
        // stages them, and the restart road must not drop them while
        // keeping the preset's name.
        if (intent.hasExtra(X_PREFER_60HZ)) {
            prefs.prefer60Hz = intent.getBooleanExtra(X_PREFER_60HZ, prefs.prefer60Hz)
        }
        if (intent.hasExtra(X_SHADOWS)) {
            prefs.shadows = intent.getBooleanExtra(X_SHADOWS, prefs.shadows)
        }
        if (intent.hasExtra(X_PLAYER_DETAIL_LOW)) {
            prefs.playerDetailLow =
                intent.getBooleanExtra(X_PLAYER_DETAIL_LOW, prefs.playerDetailLow)
        }
        // The language stands on its own: storing it is what makes the
        // launcher come back in the new language and the next run settle
        // the game text pack to match (GameActivity syncs it at start).
        if (intent.hasExtra(X_LANGUAGE)) {
            prefs.appLanguage = AppLanguage.fromStored(intent.getStringExtra(X_LANGUAGE))
        }
        return true
    }
}
