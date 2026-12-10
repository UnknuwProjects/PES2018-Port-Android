package com.pes2017.recomp

import android.content.Context
import android.content.Intent
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import androidx.appcompat.widget.SwitchCompat
import androidx.core.content.ContextCompat

/** Shared own-music controls for the pause panel and the launcher. */
class MusicPlayerView(context: Context) : LinearLayout(context) {
    private val status = TextView(context)
    private val playlist = LinearLayout(context)
    private val playButton = Button(context)
    private val shuffleSwitch = SwitchCompat(context)
    private val repeatButton = Button(context)
    private val duckSwitch = SwitchCompat(context)
    private val volumeLabel = TextView(context)
    private val volumeBar = SeekBar(context)
    private val eqButtons = mutableListOf<Button>()
    private val eqLabels = mutableListOf<TextView>()
    private val eqBars = mutableListOf<SeekBar>()
    private var quiet = false
    private val listener: () -> Unit = { post { render() } }

    init {
        orientation = VERTICAL
        setPadding(dp(2), 0, dp(2), dp(16))
        addView(section(R.string.music_title))
        addView(hint(R.string.music_hint))
        status.apply {
            setBackgroundResource(R.drawable.bg_pause_row)
            setPadding(dp(10), dp(10), dp(10), dp(10))
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            textSize = 14f
        }
        addView(status, matchWrap(top = 8))
        addView(button(R.string.music_import) {
            context.startActivity(Intent(context, MusicImportActivity::class.java))
        }, matchWrap(top = 8))

        val transport = LinearLayout(context).apply { orientation = HORIZONTAL }
        transport.addView(button(R.string.music_previous) { OwnMusicPlayer.previous(context) }, weighted())
        playButton.setOnClickListener { OwnMusicPlayer.toggle(context) }
        styleButton(playButton)
        transport.addView(playButton, weighted(start = 8))
        transport.addView(button(R.string.music_next) { OwnMusicPlayer.next(context) }, weighted(start = 8))
        addView(transport, matchWrap(top = 8))

        val modes = LinearLayout(context).apply { orientation = HORIZONTAL }
        shuffleSwitch.apply {
            text = context.getString(R.string.music_shuffle)
            setBackgroundResource(R.drawable.bg_pause_row)
            setPadding(dp(10), dp(8), dp(6), dp(6))
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            setOnCheckedChangeListener { _, on ->
                if (!quiet) OwnMusicPlayer.setShuffle(context, on)
            }
        }
        modes.addView(shuffleSwitch, weighted())
        repeatButton.setOnClickListener { OwnMusicPlayer.cycleRepeat(context) }
        styleButton(repeatButton)
        modes.addView(repeatButton, weighted(start = 8))
        modes.addView(button(R.string.music_refresh) {
            OwnMusicPlayer.refresh(context); render()
        }, weighted(start = 8))
        addView(modes, matchWrap(top = 8))

        duckSwitch.apply {
            text = context.getString(R.string.music_duck)
            setBackgroundResource(R.drawable.bg_pause_row)
            setPadding(dp(10), dp(8), dp(6), dp(6))
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            setOnCheckedChangeListener { _, on ->
                if (!quiet) OwnMusicPlayer.setDuck(context, on)
            }
        }
        addView(duckSwitch, matchWrap(top = 8))
        addView(hint(R.string.music_duck_hint))

        addView(section(R.string.music_volume))
        volumeLabel.setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
        addView(volumeLabel, matchWrap(top = 4))
        volumeBar.max = 100
        volumeBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser && !quiet) OwnMusicPlayer.setVolume(context, progress)
            }
            override fun onStartTrackingTouch(bar: SeekBar?) = Unit
            override fun onStopTrackingTouch(bar: SeekBar?) = Unit
        })
        addView(volumeBar, matchWrap())

        addView(section(R.string.music_equalizer))
        val presets = LinearLayout(context).apply { orientation = HORIZONTAL }
        listOf(
            MusicPlaylist.EqPreset.FLAT to R.string.music_eq_flat,
            MusicPlaylist.EqPreset.BASS to R.string.music_eq_bass,
            MusicPlaylist.EqPreset.TREBLE to R.string.music_eq_treble,
            MusicPlaylist.EqPreset.VOCAL to R.string.music_eq_vocal,
            MusicPlaylist.EqPreset.CUSTOM to R.string.music_eq_custom,
        ).forEachIndexed { i, (preset, label) ->
            val button = button(label) { OwnMusicPlayer.setEqPreset(context, preset) }
            eqButtons += button
            presets.addView(button, weighted(start = if (i == 0) 0 else 6))
        }
        addView(presets, matchWrap(top = 8))
        MusicPlaylist.bandLabels.forEachIndexed { band, label ->
            val text = TextView(context).apply {
                setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
                textSize = 13f
            }
            eqLabels += text
            addView(text, matchWrap(top = 4))
            val bar = SeekBar(context).apply {
                max = 24 // -12 dB .. +12 dB in whole steps
                setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                    override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                        if (fromUser && !quiet) {
                            OwnMusicPlayer.setEqBand(context, band, (progress - 12) * 100)
                        }
                    }
                    override fun onStartTrackingTouch(bar: SeekBar?) = Unit
                    override fun onStopTrackingTouch(bar: SeekBar?) = Unit
                })
            }
            eqBars += bar
            addView(bar, matchWrap())
        }
        addView(hint(R.string.music_eq_hint))

        addView(section(R.string.music_playlist))
        playlist.orientation = VERTICAL
        addView(playlist, matchWrap(top = 8))
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        OwnMusicPlayer.addListener(listener)
        OwnMusicPlayer.refresh(context)
        render()
    }

    override fun onDetachedFromWindow() {
        OwnMusicPlayer.removeListener(listener)
        super.onDetachedFromWindow()
    }

    override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
        super.onWindowFocusChanged(hasWindowFocus)
        // Back from the import screen: songs may have just landed in the
        // folder, in this process or the launcher's.
        if (hasWindowFocus) {
            OwnMusicPlayer.refresh(context)
            render()
        }
    }

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        if (visibility == View.VISIBLE && isAttachedToWindow) {
            OwnMusicPlayer.refresh(context)
            render()
        }
    }

    private fun render() {
        val state = OwnMusicPlayer.state(context)
        quiet = true
        val current = state.current
        status.text = when {
            state.error != null -> context.getString(R.string.music_error, state.error)
            current == null -> context.getString(R.string.music_empty, state.folder.absolutePath)
            state.playing -> context.getString(R.string.music_now_playing, current.name)
            else -> context.getString(R.string.music_paused, current.name)
        }
        playButton.text = context.getString(
            if (state.playing) R.string.music_pause else R.string.music_play,
        )
        shuffleSwitch.isChecked = state.shuffle
        repeatButton.text = context.getString(
            when (state.repeat) {
                MusicPlaylist.Repeat.OFF -> R.string.music_repeat_off
                MusicPlaylist.Repeat.ALL -> R.string.music_repeat_all
                MusicPlaylist.Repeat.ONE -> R.string.music_repeat_one
            },
        )
        duckSwitch.isChecked = state.duckGameMusic
        volumeLabel.text = context.getString(R.string.music_volume_value, state.volume)
        volumeBar.progress = state.volume
        eqButtons.forEachIndexed { i, button ->
            button.alpha = if (MusicPlaylist.EqPreset.entries[i] == state.eqPreset) 1f else 0.55f
        }
        eqBars.forEachIndexed { band, bar ->
            val db = state.eqBands[band] / 100
            bar.progress = db + 12
            eqLabels[band].text = context.getString(
                R.string.music_eq_band, MusicPlaylist.bandLabels[band],
                if (db > 0) "+$db" else "$db",
            )
        }
        playlist.removeAllViews()
        if (state.tracks.isEmpty()) {
            playlist.addView(hint(R.string.music_empty_short))
        } else {
            state.tracks.forEachIndexed { i, track ->
                val button = Button(context).apply {
                    text = (if (i == state.index) "▶ " else "") + track.nameWithoutExtension
                    gravity = Gravity.START or Gravity.CENTER_VERTICAL
                    isAllCaps = false
                    setOnClickListener { OwnMusicPlayer.play(context, i) }
                }
                styleButton(button)
                playlist.addView(button, matchWrap(top = if (i == 0) 0 else 4))
            }
        }
        quiet = false
    }

    private fun section(label: Int) = TextView(context).apply {
        text = context.getString(label)
        setBackgroundColor(ContextCompat.getColor(context, R.color.pes_cyan))
        setPadding(dp(10), dp(3), dp(10), dp(3))
        setTextColor(ContextCompat.getColor(context, R.color.pes_panel_deep))
        textSize = 12f
        setTypeface(typeface, android.graphics.Typeface.BOLD_ITALIC)
        layoutParams = matchWrap(top = 12)
    }

    private fun hint(label: Int) = TextView(context).apply {
        text = context.getString(label)
        setPadding(dp(10), dp(2), dp(10), dp(4))
        setTextColor(ContextCompat.getColor(context, R.color.pes_panel_muted))
        textSize = 11f
    }

    private fun button(label: Int, action: () -> Unit) = Button(context).apply {
        text = context.getString(label)
        setOnClickListener { action() }
        styleButton(this)
    }

    private fun styleButton(button: Button) {
        button.setBackgroundResource(R.drawable.bg_pause_button)
        button.setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
        button.textSize = 13f
        button.minHeight = dp(44)
        button.minWidth = 0
    }

    private fun matchWrap(top: Int = 0) = LayoutParams(
        LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT,
    ).apply { topMargin = dp(top) }

    private fun weighted(start: Int = 0) = LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f)
        .apply { marginStart = dp(start) }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).toInt()
}
