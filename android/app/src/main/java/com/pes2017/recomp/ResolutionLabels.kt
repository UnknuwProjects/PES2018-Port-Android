package com.pes2017.recomp

/**
 * The pixel sizes behind the resolution sliders, for their labels.
 *
 * The console frame is 1280x720. The internal multiplier draws it that many
 * times wider and taller. The scene percentage only applies at 1x, where the
 * runtime rounds it to the nearest sixteenth before sizing the full-frame
 * surfaces; above 1x the scene keeps the internal size and the percentage is
 * left stored for when the multiplier comes back down.
 */
object ResolutionLabels {

    data class Size(val width: Int, val height: Int)

    private const val BASE_WIDTH = 1280
    private const val BASE_HEIGHT = 720

    fun internal(scale: Int): Size {
        val multiplier = scale.coerceIn(1, DeviceProfile.MAX_RENDER_SCALE)
        return Size(BASE_WIDTH * multiplier, BASE_HEIGHT * multiplier)
    }

    fun sceneApplies(scale: Int): Boolean = scale <= 1

    fun scene(scale: Int, percent: Int): Size {
        if (!sceneApplies(scale)) return internal(scale)
        val sixteenths = sceneSixteenths(percent)
        return Size(BASE_WIDTH * sixteenths / 16, BASE_HEIGHT * sixteenths / 16)
    }

    /**
     * The scene slider's steps, one per sixteenth the runtime can draw:
     * positions 0..8 are 8/16..16/16. The slider used to step 5% at a
     * time, and two of those steps (65% and 90%) rounded to the same
     * sixteenth as their neighbour, so they moved the label and not the
     * picture. A stored percentage from a preset (60, 70, 85) lands on
     * its nearest step, and the label shows that step's percentage --
     * what is drawn, not what was asked for.
     */
    const val SCENE_STEPS = 8

    fun sceneSixteenths(percent: Int): Int =
        ((percent.coerceIn(50, 100) * 16 + 50) / 100).coerceIn(8, 16)

    fun sceneStep(percent: Int): Int = sceneSixteenths(percent) - 8

    fun scenePercentForStep(step: Int): Int =
        ((8 + step.coerceIn(0, SCENE_STEPS)) * 100 + 8) / 16

    fun sceneEffectivePercent(percent: Int): Int =
        scenePercentForStep(sceneStep(percent))
}
