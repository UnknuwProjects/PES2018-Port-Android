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
        val sixteenths = (percent.coerceIn(50, 100) * 16 + 50) / 100
        return Size(BASE_WIDTH * sixteenths / 16, BASE_HEIGHT * sixteenths / 16)
    }
}
