package com.pes2017.recomp

import android.content.Context
import android.media.AudioAttributes
import android.media.MediaPlayer
import android.media.audiofx.Equalizer
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.Process
import java.io.File
import kotlin.math.abs
import kotlin.math.ln

/**
 * The player's own music, independent of the title soundtrack.
 *
 * Tracks are read from the shared `music` folder beside the game and the
 * public Music folder. While a track plays and ducking is on, the runtime
 * reports an active Xbox system-music player through XMP and zeroes the
 * title's music voice category, so PES leaves its menu/stadium
 * soundtrack out while effects and commentary keep playing.
 */
object OwnMusicPlayer {
    data class State(
        val tracks: List<File>, val index: Int, val playing: Boolean,
        val shuffle: Boolean, val repeat: MusicPlaylist.Repeat,
        val volume: Int, val duckGameMusic: Boolean,
        val eqPreset: MusicPlaylist.EqPreset, val eqBands: List<Int>,
        val folder: File, val error: String?,
    ) {
        val current: File? get() = tracks.getOrNull(index)
    }

    private var player: MediaPlayer? = null
    private var equalizer: Equalizer? = null
    private var tracks: List<File> = emptyList()
    private var index = -1
    private var playing = false
    private var error: String? = null
    private var folder: File? = null
    private var duckHeartbeat: Thread? = null
    private var syncThread: Thread? = null
    private var lastCommandSeq = 0L
    private val mainHandler = Handler(Looper.getMainLooper())
    private val listeners = mutableSetOf<() -> Unit>()

    private fun prefs(context: Context) =
        context.applicationContext.getSharedPreferences("own_music", Context.MODE_PRIVATE)

    fun addListener(listener: () -> Unit) { listeners += listener }
    fun removeListener(listener: () -> Unit) { listeners -= listener }
    private fun changed() {
        listeners.toList().forEach { it() }
    }

    private fun stateFile(context: Context) =
        File(context.applicationContext.filesDir, "own_music_state")

    private fun commandFile(context: Context) =
        File(context.applicationContext.filesDir, "own_music_cmd")

    /** The other process's player, when it is alive and we own none. */
    private fun remoteState(context: Context): OwnMusicSync.Remote? {
        if (player != null) return null
        val remote = runCatching {
            OwnMusicSync.decodeState(stateFile(context).readText())
        }.getOrNull() ?: return null
        return remote.takeIf { it.fresh(System.currentTimeMillis(), Process.myPid()) }
    }

    private fun publishState(context: Context, active: Boolean = player != null) {
        val p = prefs(context)
        val preset = runCatching {
            MusicPlaylist.EqPreset.valueOf(p.getString("eq_preset", "FLAT")!!)
        }.getOrDefault(MusicPlaylist.EqPreset.FLAT)
        runCatching {
            stateFile(context).writeText(OwnMusicSync.encodeState(OwnMusicSync.Remote(
                Process.myPid(), active, playing,
                p.getInt("volume", 80).coerceIn(0, 100),
                p.getBoolean("shuffle", false),
                runCatching { MusicPlaylist.Repeat.valueOf(p.getString("repeat", "ALL")!!) }
                    .getOrDefault(MusicPlaylist.Repeat.ALL),
                p.getBoolean("duck", true), preset,
                (0 until 5).map { p.getInt("eq_band_$it", 0) },
                System.currentTimeMillis(),
                tracks.getOrNull(index)?.absolutePath ?: "",
            )))
        }
    }

    /** Send a control to the process that owns the player. True if sent. */
    private fun sendCommand(context: Context, action: String, arg: String = ""): Boolean {
        if (remoteState(context) == null) return false
        val seq = System.currentTimeMillis()
        runCatching {
            commandFile(context).writeText(
                OwnMusicSync.encodeCommand(OwnMusicSync.Command(seq, action, arg)))
        }
        return true
    }

    /**
     * While this process owns the player: republish state so the other
     * process renders the truth, and run its commands here, where the
     * MediaPlayer actually is.
     */
    private fun ensureSyncThread(context: Context) {
        if (syncThread?.isAlive == true) return
        val app = context.applicationContext
        lastCommandSeq = runCatching {
            OwnMusicSync.decodeCommand(commandFile(app).readText())?.seq ?: 0L
        }.getOrDefault(0L)
        syncThread = Thread {
            var lastPublish = 0L
            while (player != null) {
                val now = System.currentTimeMillis()
                if (now - lastPublish >= 2_000) {
                    publishState(app)
                    lastPublish = now
                }
                val command = runCatching {
                    OwnMusicSync.decodeCommand(commandFile(app).readText())
                }.getOrNull()
                if (command != null && command.seq > lastCommandSeq) {
                    lastCommandSeq = command.seq
                    mainHandler.post { runCommand(app, command) }
                }
                try { Thread.sleep(250) } catch (_: InterruptedException) { break }
            }
            publishState(app, active = false)
        }.apply { isDaemon = true; start() }
    }

    private fun runCommand(context: Context, command: OwnMusicSync.Command) {
        when (command.action) {
            "toggle" -> toggle(context)
            "pause" -> pause(context)
            "next" -> next(context)
            "previous" -> previous(context)
            "play" -> {
                if (tracks.none { it.absolutePath == command.arg }) refresh(context)
                val at = tracks.indexOfFirst { it.absolutePath == command.arg }
                if (at >= 0) play(context, at)
            }
            "volume" -> command.arg.toIntOrNull()?.let { setVolume(context, it) }
            "shuffle" -> setShuffle(context, command.arg == "1")
            "repeat" -> cycleRepeat(context)
            "duck" -> setDuck(context, command.arg == "1")
            "eq_preset" -> runCatching {
                MusicPlaylist.EqPreset.valueOf(command.arg)
            }.getOrNull()?.let { setEqPreset(context, it) }
            "eq_band" -> {
                val parts = command.arg.split(":")
                if (parts.size == 2) {
                    val band = parts[0].toIntOrNull()
                    val millibels = parts[1].toIntOrNull()
                    if (band != null && millibels != null) setEqBand(context, band, millibels)
                }
            }
        }
        publishState(context)
    }

    fun refresh(context: Context): State {
        val app = context.applicationContext
        val own = SharedStorage.dir(app, "music")
        folder = own
        val publicMusic = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MUSIC)
        val currentPath = tracks.getOrNull(index)?.absolutePath
        tracks = MusicPlaylist.scan(listOf(own, publicMusic))
        index = tracks.indexOfFirst { it.absolutePath == currentPath }
            .takeIf { it >= 0 } ?: if (tracks.isEmpty()) -1 else 0
        return state(app)
    }

    fun state(context: Context): State {
        val p = prefs(context)
        val preset = runCatching {
            MusicPlaylist.EqPreset.valueOf(p.getString("eq_preset", "FLAT")!!)
        }.getOrDefault(MusicPlaylist.EqPreset.FLAT)
        val custom = (0 until 5).map { p.getInt("eq_band_$it", 0) }
        val remote = remoteState(context)
        if (remote != null) {
            val remoteIndex = tracks.indexOfFirst { it.absolutePath == remote.path }
            return State(
                tracks, if (remoteIndex >= 0) remoteIndex else index,
                remote.playing, remote.shuffle, remote.repeat, remote.volume,
                remote.duck, remote.preset,
                MusicPlaylist.eqBands(remote.preset, remote.bands),
                folder ?: SharedStorage.dir(context, "music"), error,
            )
        }
        return State(
            tracks, index, playing,
            p.getBoolean("shuffle", false),
            runCatching {
                MusicPlaylist.Repeat.valueOf(p.getString("repeat", "ALL")!!)
            }.getOrDefault(MusicPlaylist.Repeat.ALL),
            p.getInt("volume", 80).coerceIn(0, 100),
            p.getBoolean("duck", true), preset,
            MusicPlaylist.eqBands(preset, custom),
            folder ?: SharedStorage.dir(context, "music"), error,
        )
    }

    fun toggle(context: Context) {
        if (sendCommand(context, "toggle")) return
        if (playing) pause(context)
        else if (player != null && index >= 0) resume(context)
        else play(context, index.coerceAtLeast(0))
    }

    fun play(context: Context, at: Int) {
        if (tracks.isEmpty()) refresh(context)
        tracks.getOrNull(at)?.let {
            if (sendCommand(context, "play", it.absolutePath)) return
        }
        val track = tracks.getOrNull(at) ?: return
        stopPlayer()
        index = at
        error = null
        try {
            player = MediaPlayer().apply {
                setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build(),
                )
                setDataSource(track.absolutePath)
                setOnCompletionListener { advance(context, automatic = true) }
                setOnErrorListener { _, what, extra ->
                    error = "$what/$extra"
                    playing = false
                    pushDuck(context)
                    changed()
                    true
                }
                prepare()
                start()
            }
            playing = true
            applyVolume(context)
            applyEqualizer(context)
        } catch (failure: Throwable) {
            error = failure.message ?: failure.javaClass.simpleName
            playing = false
            stopPlayer()
        }
        pushDuck(context)
        changed()
    }

    private fun resume(context: Context) {
        runCatching { player?.start() }
            .onSuccess { playing = true }
            .onFailure { play(context, index.coerceAtLeast(0)); return }
        pushDuck(context)
        changed()
    }

    fun pause(context: Context) {
        // Pausing from the panel must reach the launcher's player too,
        // or its track keeps playing while the duck stamp is deleted
        // here and the game soundtrack comes back over it.
        if (sendCommand(context, "pause")) return
        runCatching { player?.pause() }
        playing = false
        pushDuck(context)
        changed()
    }

    fun next(context: Context) {
        if (sendCommand(context, "next")) return
        advance(context, automatic = false)
    }

    fun previous(context: Context) {
        if (sendCommand(context, "previous")) return
        // Like most players: restart a track that has only just begun past
        // the opening seconds, otherwise step back.
        val position = runCatching { player?.currentPosition ?: 0 }.getOrDefault(0)
        if (playing && position > 3000) {
            runCatching { player?.seekTo(0) }
            changed()
            return
        }
        MusicPlaylist.previousIndex(index, tracks.size)?.let { play(context, it) }
    }

    private fun advance(context: Context, automatic: Boolean) {
        val state = state(context)
        val next = MusicPlaylist.nextIndex(
            index, tracks.size, state.shuffle, state.repeat, automatic,
        )
        if (next == null) {
            playing = false
            stopPlayer()
            pushDuck(context)
            changed()
        } else play(context, next)
    }

    fun setShuffle(context: Context, on: Boolean) {
        if (sendCommand(context, "shuffle", if (on) "1" else "0")) return
        prefs(context).edit().putBoolean("shuffle", on).apply(); changed()
    }

    fun cycleRepeat(context: Context) {
        if (sendCommand(context, "repeat")) return
        val next = when (state(context).repeat) {
            MusicPlaylist.Repeat.OFF -> MusicPlaylist.Repeat.ALL
            MusicPlaylist.Repeat.ALL -> MusicPlaylist.Repeat.ONE
            MusicPlaylist.Repeat.ONE -> MusicPlaylist.Repeat.OFF
        }
        prefs(context).edit().putString("repeat", next.name).apply(); changed()
    }

    fun setVolume(context: Context, volume: Int) {
        if (sendCommand(context, "volume", volume.coerceIn(0, 100).toString())) return
        prefs(context).edit().putInt("volume", volume.coerceIn(0, 100)).apply()
        applyVolume(context); publishState(context); changed()
    }

    fun setDuck(context: Context, on: Boolean) {
        if (sendCommand(context, "duck", if (on) "1" else "0")) return
        prefs(context).edit().putBoolean("duck", on).apply()
        pushDuck(context); changed()
    }

    fun setEqPreset(context: Context, preset: MusicPlaylist.EqPreset) {
        if (sendCommand(context, "eq_preset", preset.name)) return
        prefs(context).edit().putString("eq_preset", preset.name).apply()
        applyEqualizer(context); changed()
    }

    fun setEqBand(context: Context, band: Int, millibels: Int) {
        if (band !in 0 until 5) return
        if (sendCommand(context, "eq_band", "$band:${millibels.coerceIn(-1200, 1200)}")) return
        prefs(context).edit()
            .putString("eq_preset", MusicPlaylist.EqPreset.CUSTOM.name)
            .putInt("eq_band_$band", millibels.coerceIn(-1200, 1200))
            .apply()
        applyEqualizer(context); changed()
    }

    private fun applyVolume(context: Context) {
        val level = state(context).volume / 100f
        runCatching { player?.setVolume(level, level) }
    }

    private fun applyEqualizer(context: Context) {
        val session = runCatching { player?.audioSessionId ?: 0 }.getOrDefault(0)
        if (session == 0) return
        runCatching {
            if (equalizer == null) equalizer = Equalizer(0, session)
            val eq = equalizer ?: return
            val gains = state(context).eqBands
            val wantedHz = listOf(60, 230, 910, 3600, 14000)
            val range = eq.bandLevelRange
            for (band in 0 until eq.numberOfBands.toInt()) {
                val centerHz = eq.getCenterFreq(band.toShort()) / 1000.0
                val nearest = wantedHz.indices.minByOrNull {
                    abs(ln(centerHz.coerceAtLeast(1.0)) - ln(wantedHz[it].toDouble()))
                } ?: 0
                eq.setBandLevel(
                    band.toShort(),
                    gains[nearest].coerceIn(range[0].toInt(), range[1].toInt()).toShort(),
                )
            }
            eq.enabled = true
        }.onFailure { error = it.message }
    }

    /**
     * Ducking crosses processes: a track started in the launcher keeps
     * playing while the game runs in its own process, where this
     * object's state is a fresh copy that knows nothing about it. The
     * playing process therefore leaves an expiry stamp in the app's
     * files and refreshes it while the track plays; the game reads it
     * at boot and while running. A killed player stops refreshing, so
     * a stale stamp unducks on its own instead of silencing the title
     * soundtrack for good.
     */
    private fun duckFile(context: Context) =
        File(context.applicationContext.filesDir, "own_music_duck")

    fun duckActive(context: Context): Boolean = runCatching {
        duckFile(context).readText().trim().toLong() > System.currentTimeMillis()
    }.getOrDefault(false)

    private fun stampDuck(context: Context) {
        runCatching {
            duckFile(context).writeText(
                (System.currentTimeMillis() + DUCK_STAMP_MS).toString(),
            )
        }
    }

    private fun pushDuck(context: Context) {
        val active = playing && state(context).duckGameMusic
        if (active) {
            stampDuck(context)
            if (duckHeartbeat?.isAlive != true) {
                val app = context.applicationContext
                duckHeartbeat = Thread {
                    while (playing && state(app).duckGameMusic) {
                        try {
                            Thread.sleep(DUCK_STAMP_MS / 3)
                        } catch (_: InterruptedException) {
                            break
                        }
                        if (playing && state(app).duckGameMusic) stampDuck(app)
                    }
                }.apply { isDaemon = true; start() }
            }
        } else {
            duckHeartbeat?.interrupt()
            duckHeartbeat = null
            runCatching { duckFile(context).delete() }
        }
        if (player != null) {
            ensureSyncThread(context)
            publishState(context)
        }
        if (!NativeBridge.isLoaded()) return
        runCatching {
            NativeBridge.nativeSetOption("PES17_OWN_MUSIC", if (active) "1" else "0")
        }
    }

    private const val DUCK_STAMP_MS = 90_000L

    private fun stopPlayer() {
        runCatching { equalizer?.release() }
        equalizer = null
        runCatching { player?.release() }
        player = null
    }
}
