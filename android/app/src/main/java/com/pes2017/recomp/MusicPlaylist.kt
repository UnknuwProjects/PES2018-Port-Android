package com.pes2017.recomp

import java.io.File
import kotlin.random.Random

/** Playlist order and equalizer curves, kept free of Android for host tests. */
object MusicPlaylist {
    enum class Repeat { OFF, ALL, ONE }
    enum class EqPreset { FLAT, BASS, TREBLE, VOCAL, CUSTOM }

    val extensions = setOf("mp3", "m4a", "aac", "ogg", "opus", "wav", "flac")
    val bandLabels = listOf("60 Hz", "230 Hz", "910 Hz", "3.6 kHz", "14 kHz")

    fun isTrack(file: File): Boolean =
        file.isFile && file.length() > 0 && file.extension.lowercase() in extensions

    fun scan(roots: List<File>, limit: Int = 500): List<File> {
        val found = LinkedHashMap<String, File>()
        for (root in roots) {
            if (!root.exists()) continue
            val files = if (root.isFile) sequenceOf(root) else
                root.walkTopDown().maxDepth(4).filter { it.isFile }
            for (file in files) {
                if (isTrack(file)) found.putIfAbsent(file.absolutePath, file)
                if (found.size >= limit) break
            }
            if (found.size >= limit) break
        }
        return found.values.sortedWith(compareBy({ it.name.lowercase() }, { it.absolutePath }))
    }

    fun nextIndex(
        current: Int, size: Int, shuffle: Boolean, repeat: Repeat,
        automatic: Boolean, random: Random = Random.Default,
    ): Int? {
        if (size <= 0) return null
        if (automatic && repeat == Repeat.ONE) return current.coerceIn(0, size - 1)
        if (size == 1) return if (!automatic || repeat == Repeat.ALL) 0 else null
        if (shuffle) {
            var next = random.nextInt(size - 1)
            if (next >= current) next++
            return next
        }
        val next = current + 1
        return when {
            next < size -> next
            repeat == Repeat.ALL || !automatic -> 0
            else -> null
        }
    }

    fun previousIndex(current: Int, size: Int): Int? =
        if (size <= 0) null else if (current <= 0) size - 1 else current - 1

    /** Five logical bands in millibels; the player maps them to device bands. */
    fun eqBands(preset: EqPreset, custom: List<Int>): List<Int> = when (preset) {
        EqPreset.FLAT -> listOf(0, 0, 0, 0, 0)
        EqPreset.BASS -> listOf(700, 500, 200, 0, -100)
        EqPreset.TREBLE -> listOf(-100, 0, 200, 500, 700)
        EqPreset.VOCAL -> listOf(-200, 100, 500, 400, 100)
        EqPreset.CUSTOM -> List(5) { custom.getOrElse(it) { 0 }.coerceIn(-1200, 1200) }
    }
}
