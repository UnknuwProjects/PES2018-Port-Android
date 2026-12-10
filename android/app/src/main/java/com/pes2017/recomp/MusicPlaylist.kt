package com.pes2017.recomp

import java.io.File
import kotlin.random.Random

/** Playlist order and equalizer curves, kept free of Android for host tests. */
object MusicPlaylist {
    enum class Repeat { OFF, ALL, ONE }
    enum class EqPreset {
        FLAT, BASS, TREBLE, VOCAL, POP, ROCK, JAZZ, CLASSICAL,
        DANCE, HIPHOP, ACOUSTIC, ELECTRONIC, RNB, METAL, PIANO, CUSTOM,
    }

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
        EqPreset.POP -> listOf(300, 200, -100, 300, 400)
        EqPreset.ROCK -> listOf(500, 300, -100, 300, 600)
        EqPreset.JAZZ -> listOf(400, 200, 100, 300, 400)
        EqPreset.CLASSICAL -> listOf(400, 300, 0, 300, 500)
        EqPreset.DANCE -> listOf(700, 400, 0, 300, 500)
        EqPreset.HIPHOP -> listOf(800, 500, 0, 200, 300)
        EqPreset.ACOUSTIC -> listOf(300, 400, 300, 300, 200)
        EqPreset.ELECTRONIC -> listOf(700, 300, -200, 400, 700)
        EqPreset.RNB -> listOf(600, 400, 100, 300, 400)
        EqPreset.METAL -> listOf(600, 200, -300, 400, 700)
        EqPreset.PIANO -> listOf(200, 300, 400, 300, 200)
        EqPreset.CUSTOM -> List(5) { custom.getOrElse(it) { 0 }.coerceIn(-1200, 1200) }
    }
}

/**
 * Cross-process own-music sync. The launcher and the game run in
 * separate processes, each with its own player object: a track started
 * in the launcher is invisible to the pause panel, whose buttons then
 * drove a second, silent player (and its pause even deleted the duck
 * stamp). The process that owns the MediaPlayer therefore publishes
 * its state to a file and polls a command file; the other process
 * renders that state and sends its controls as commands.
 */
object OwnMusicSync {
    data class Remote(
        val pid: Int, val active: Boolean, val playing: Boolean,
        val volume: Int, val shuffle: Boolean, val repeat: MusicPlaylist.Repeat,
        val duck: Boolean, val preset: MusicPlaylist.EqPreset,
        val bands: List<Int>, val updatedMs: Long, val path: String,
    ) {
        fun fresh(nowMs: Long, ownPid: Int): Boolean =
            active && pid != ownPid && nowMs - updatedMs in 0..6_000
    }

    data class Command(val seq: Long, val action: String, val arg: String)

    fun encodeState(remote: Remote): String = listOf(
        "pid=${remote.pid}", "active=${if (remote.active) 1 else 0}",
        "playing=${if (remote.playing) 1 else 0}", "volume=${remote.volume}",
        "shuffle=${if (remote.shuffle) 1 else 0}", "repeat=${remote.repeat.name}",
        "duck=${if (remote.duck) 1 else 0}", "preset=${remote.preset.name}",
        "bands=${remote.bands.joinToString(",")}", "updated=${remote.updatedMs}",
        "path=${remote.path}",
    ).joinToString("\n")

    fun decodeState(text: String): Remote? {
        val fields = text.lineSequence().mapNotNull { line ->
            val at = line.indexOf('=')
            if (at <= 0) null else line.substring(0, at) to line.substring(at + 1)
        }.toMap()
        val pid = fields["pid"]?.toIntOrNull() ?: return null
        val updated = fields["updated"]?.toLongOrNull() ?: return null
        return Remote(
            pid, fields["active"] == "1", fields["playing"] == "1",
            (fields["volume"]?.toIntOrNull() ?: 80).coerceIn(0, 100),
            fields["shuffle"] == "1",
            runCatching { MusicPlaylist.Repeat.valueOf(fields["repeat"] ?: "ALL") }
                .getOrDefault(MusicPlaylist.Repeat.ALL),
            fields["duck"] != "0",
            runCatching { MusicPlaylist.EqPreset.valueOf(fields["preset"] ?: "FLAT") }
                .getOrDefault(MusicPlaylist.EqPreset.FLAT),
            fields["bands"]?.split(",")?.mapNotNull { it.toIntOrNull() }
                ?.takeIf { it.size == 5 } ?: List(5) { 0 },
            updated, fields["path"] ?: "",
        )
    }

    fun encodeCommand(command: Command): String =
        "seq=${command.seq}\naction=${command.action}\narg=${command.arg}"

    fun decodeCommand(text: String): Command? {
        val fields = text.lineSequence().mapNotNull { line ->
            val at = line.indexOf('=')
            if (at <= 0) null else line.substring(0, at) to line.substring(at + 1)
        }.toMap()
        val seq = fields["seq"]?.toLongOrNull() ?: return null
        val action = fields["action"]?.takeIf { it.isNotEmpty() } ?: return null
        return Command(seq, action, fields["arg"] ?: "")
    }
}
