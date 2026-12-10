package com.pes2017.recomp

import android.content.Context
import android.content.Intent
import android.graphics.Typeface
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import androidx.appcompat.widget.SwitchCompat
import androidx.core.content.ContextCompat

/** Shared own-music controls for the pause panel and the launcher. */
class MusicPlayerView(context: Context) : LinearLayout(context) {
    private val status = TextView(context)
    private val playlistTitle = TextView(context)
    private val playlist = LinearLayout(context)
    private val playButton = ImageButton(context)
    private val shuffleButton = ImageButton(context)
    private val repeatButton = ImageButton(context)
    private val duckSwitch = SwitchCompat(context)
    private val volumeValue = TextView(context)
    private val volumeBar = SeekBar(context)
    private val eqButtons = mutableListOf<Pair<MusicPlaylist.EqPreset, Button>>()
    private val eqValues = mutableListOf<TextView>()
    private val eqBars = mutableListOf<SeekBar>()
    private var quiet = false
    private val listener: () -> Unit = { post { render() } }
    // The player may live in the other process (launcher vs game); its
    // state arrives through a file, so re-render on a slow tick while
    // visible instead of trusting local change events alone.
    private val poll = object : Runnable {
        override fun run() {
            if (!isAttachedToWindow) return
            render()
            postDelayed(this, 1_000)
        }
    }

    init {
        orientation = VERTICAL
        setPadding(dp(2), 0, dp(2), dp(16))

        addView(section(R.string.music_title, top = 0))
        addView(hint(R.string.music_hint))

        // Now playing, then one centred icon transport row:
        // shuffle, previous, play/pause, next, repeat.
        status.apply {
            setBackgroundResource(R.drawable.bg_music_card)
            setPadding(dp(12), dp(10), dp(12), dp(10))
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            textSize = 14f
            setTypeface(typeface, Typeface.BOLD)
            gravity = Gravity.CENTER
            minHeight = dp(48)
        }
        addView(status, matchWrap(top = 8))

        val transport = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER
            setBackgroundResource(R.drawable.bg_music_card)
            setPadding(dp(8), dp(8), dp(8), dp(8))
        }
        shuffleButton.apply {
            setImageResource(R.drawable.ic_music_shuffle)
            contentDescription = context.getString(R.string.music_shuffle)
            setOnClickListener {
                OwnMusicPlayer.setShuffle(context, !OwnMusicPlayer.state(context).shuffle)
            }
        }
        transport.addView(shuffleButton, iconParams())
        transport.addView(iconButton(R.drawable.ic_music_previous, R.string.music_previous) {
            OwnMusicPlayer.previous(context)
        }, iconParams(start = 8))
        playButton.apply {
            contentDescription = context.getString(R.string.music_play)
            setOnClickListener { OwnMusicPlayer.toggle(context) }
        }
        transport.addView(playButton, iconParams(size = 64, start = 8))
        transport.addView(iconButton(R.drawable.ic_music_next, R.string.music_next) {
            OwnMusicPlayer.next(context)
        }, iconParams(start = 8))
        repeatButton.apply {
            contentDescription = context.getString(R.string.music_repeat_off)
            setOnClickListener { OwnMusicPlayer.cycleRepeat(context) }
        }
        transport.addView(repeatButton, iconParams(start = 8))
        addView(transport, matchWrap(top = 8))

        val library = LinearLayout(context).apply { orientation = HORIZONTAL }
        library.addView(button(R.string.music_import) {
            context.startActivity(Intent(context, MusicImportActivity::class.java))
        }, weighted())
        library.addView(iconButton(R.drawable.ic_music_refresh, R.string.music_refresh) {
            OwnMusicPlayer.refresh(context); render()
        }, iconParams(start = 8))
        addView(library, matchWrap(top = 8))

        duckSwitch.apply {
            text = context.getString(R.string.music_duck)
            setBackgroundResource(R.drawable.bg_music_card)
            setPadding(dp(12), dp(8), dp(8), dp(8))
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            textSize = 14f
            minHeight = dp(48)
            setOnCheckedChangeListener { _, on ->
                if (!quiet) OwnMusicPlayer.setDuck(context, on)
            }
        }
        addView(duckSwitch, matchWrap(top = 8))
        addView(hint(R.string.music_duck_hint))

        addView(section(R.string.music_volume))
        val volumeRow = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        volumeBar.max = 100
        volumeBar.contentDescription = context.getString(R.string.music_volume)
        volumeBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser && !quiet) OwnMusicPlayer.setVolume(context, progress)
            }
            override fun onStartTrackingTouch(bar: SeekBar?) = Unit
            override fun onStopTrackingTouch(bar: SeekBar?) = Unit
        })
        volumeRow.addView(volumeBar, weighted())
        volumeValue.apply {
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            textSize = 13f
            gravity = Gravity.END
        }
        volumeRow.addView(volumeValue, fixedWidth(48))
        addView(volumeRow, matchWrap(top = 4))

        addView(section(R.string.music_equalizer))
        val presets = listOf(
            MusicPlaylist.EqPreset.FLAT to R.string.music_eq_flat,
            MusicPlaylist.EqPreset.BASS to R.string.music_eq_bass,
            MusicPlaylist.EqPreset.TREBLE to R.string.music_eq_treble,
            MusicPlaylist.EqPreset.VOCAL to R.string.music_eq_vocal,
            MusicPlaylist.EqPreset.POP to R.string.music_eq_pop,
            MusicPlaylist.EqPreset.ROCK to R.string.music_eq_rock,
            MusicPlaylist.EqPreset.JAZZ to R.string.music_eq_jazz,
            MusicPlaylist.EqPreset.CLASSICAL to R.string.music_eq_classical,
            MusicPlaylist.EqPreset.DANCE to R.string.music_eq_dance,
            MusicPlaylist.EqPreset.HIPHOP to R.string.music_eq_hiphop,
            MusicPlaylist.EqPreset.ACOUSTIC to R.string.music_eq_acoustic,
            MusicPlaylist.EqPreset.ELECTRONIC to R.string.music_eq_electronic,
            MusicPlaylist.EqPreset.RNB to R.string.music_eq_rnb,
            MusicPlaylist.EqPreset.METAL to R.string.music_eq_metal,
            MusicPlaylist.EqPreset.PIANO to R.string.music_eq_piano,
            MusicPlaylist.EqPreset.CUSTOM to R.string.music_eq_custom,
        )
        presets.chunked(4).forEachIndexed { rowIndex, rowPresets ->
            val row = LinearLayout(context).apply { orientation = HORIZONTAL }
            rowPresets.forEachIndexed { i, (preset, label) ->
                val button = button(label) { OwnMusicPlayer.setEqPreset(context, preset) }
                button.textSize = 12f
                eqButtons += preset to button
                row.addView(button, weighted(start = if (i == 0) 0 else 6))
            }
            addView(row, matchWrap(top = if (rowIndex == 0) 8 else 6))
        }
        MusicPlaylist.bandLabels.forEachIndexed { band, label ->
            val row = LinearLayout(context).apply {
                orientation = HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            row.addView(TextView(context).apply {
                text = label
                setTextColor(ContextCompat.getColor(context, R.color.pes_panel_muted))
                textSize = 12f
            }, fixedWidth(64))
            val bar = SeekBar(context).apply {
                max = 24 // -12 dB .. +12 dB in whole steps
                contentDescription = label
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
            row.addView(bar, weighted())
            val value = TextView(context).apply {
                setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
                textSize = 12f
                gravity = Gravity.END
            }
            eqValues += value
            row.addView(value, fixedWidth(52))
            addView(row, matchWrap(top = 2))
        }
        addView(hint(R.string.music_eq_hint))

        playlistTitle.apply {
            setBackgroundColor(ContextCompat.getColor(context, R.color.pes_cyan))
            setPadding(dp(10), dp(3), dp(10), dp(3))
            setTextColor(ContextCompat.getColor(context, R.color.pes_panel_deep))
            textSize = 12f
            setTypeface(typeface, Typeface.BOLD_ITALIC)
        }
        addView(playlistTitle, matchWrap(top = 12))
        playlist.orientation = VERTICAL
        addView(playlist, matchWrap(top = 8))
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        OwnMusicPlayer.addListener(listener)
        OwnMusicPlayer.refresh(context)
        render()
        removeCallbacks(poll)
        postDelayed(poll, 1_000)
    }

    override fun onDetachedFromWindow() {
        removeCallbacks(poll)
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
        playButton.setImageResource(
            if (state.playing) R.drawable.ic_music_pause else R.drawable.ic_music_play,
        )
        playButton.contentDescription = context.getString(
            if (state.playing) R.string.music_pause else R.string.music_play,
        )
        playButton.setBackgroundResource(R.drawable.bg_music_icon_selected)
        playButton.setPadding(dp(14), dp(14), dp(14), dp(14))
        styleIcon(shuffleButton, state.shuffle)
        shuffleButton.contentDescription = context.getString(R.string.music_shuffle)
        repeatButton.setImageResource(
            if (state.repeat == MusicPlaylist.Repeat.ONE) {
                R.drawable.ic_music_repeat_one
            } else {
                R.drawable.ic_music_repeat
            },
        )
        repeatButton.contentDescription = context.getString(
            when (state.repeat) {
                MusicPlaylist.Repeat.OFF -> R.string.music_repeat_off
                MusicPlaylist.Repeat.ALL -> R.string.music_repeat_all
                MusicPlaylist.Repeat.ONE -> R.string.music_repeat_one
            },
        )
        styleIcon(repeatButton, state.repeat != MusicPlaylist.Repeat.OFF)
        duckSwitch.isChecked = state.duckGameMusic
        volumeValue.text = context.getString(R.string.music_volume_value, state.volume)
        volumeBar.progress = state.volume
        eqButtons.forEach { (preset, button) ->
            val selected = preset == state.eqPreset
            button.setBackgroundResource(
                if (selected) R.drawable.bg_music_icon_selected else R.drawable.bg_pause_button,
            )
            button.setTextColor(
                ContextCompat.getColor(
                    context,
                    if (selected) R.color.pes_panel_deep else R.color.pes_on_dark,
                ),
            )
        }
        eqBars.forEachIndexed { band, bar ->
            val db = state.eqBands[band] / 100
            bar.progress = db + 12
            eqValues[band].text = context.getString(
                R.string.music_eq_band, "", if (db > 0) "+$db" else "$db",
            ).trim()
        }
        playlistTitle.text =
            context.getString(R.string.music_playlist) + "  ·  " + state.tracks.size
        playlist.removeAllViews()
        if (state.tracks.isEmpty()) {
            playlist.addView(hint(R.string.music_empty_short))
        } else {
            state.tracks.forEachIndexed { i, track ->
                val selected = i == state.index
                val button = Button(context).apply {
                    text = (if (selected && state.playing) "▶  " else "${i + 1}.  ") +
                        track.nameWithoutExtension
                    gravity = Gravity.START or Gravity.CENTER_VERTICAL
                    isAllCaps = false
                    isSingleLine = true
                    ellipsize = TextUtils.TruncateAt.END
                    setPadding(dp(12), dp(6), dp(12), dp(6))
                    contentDescription = track.nameWithoutExtension
                    setOnClickListener {
                        if (selected && state.playing) OwnMusicPlayer.toggle(context)
                        else OwnMusicPlayer.play(context, i)
                    }
                }
                styleButton(button)
                if (selected) {
                    button.setBackgroundResource(R.drawable.bg_music_icon_selected)
                    button.setTextColor(
                        ContextCompat.getColor(context, R.color.pes_panel_deep),
                    )
                }
                playlist.addView(button, matchWrap(top = if (i == 0) 0 else 4))
            }
        }
        quiet = false
    }

    private fun section(label: Int, top: Int = 12) = TextView(context).apply {
        text = context.getString(label)
        setBackgroundColor(ContextCompat.getColor(context, R.color.pes_cyan))
        setPadding(dp(10), dp(3), dp(10), dp(3))
        setTextColor(ContextCompat.getColor(context, R.color.pes_panel_deep))
        textSize = 12f
        setTypeface(typeface, Typeface.BOLD_ITALIC)
        layoutParams = matchWrap(top = top)
    }

    private fun hint(label: Int) = TextView(context).apply {
        text = context.getString(label)
        setPadding(dp(10), dp(4), dp(10), dp(2))
        setTextColor(ContextCompat.getColor(context, R.color.pes_panel_muted))
        textSize = 11f
    }

    private fun button(label: Int, action: () -> Unit) = Button(context).apply {
        text = context.getString(label)
        isSingleLine = true
        ellipsize = TextUtils.TruncateAt.END
        setPadding(dp(6), dp(6), dp(6), dp(6))
        setOnClickListener { action() }
        styleButton(this)
    }

    private fun iconButton(icon: Int, description: Int, action: () -> Unit) =
        ImageButton(context).apply {
            setImageResource(icon)
            contentDescription = context.getString(description)
            setOnClickListener { action() }
            styleIcon(this, selected = false)
        }

    private fun styleIcon(button: ImageButton, selected: Boolean) {
        button.setBackgroundResource(
            if (selected) R.drawable.bg_music_icon_selected else R.drawable.bg_music_icon,
        )
        button.setPadding(dp(11), dp(11), dp(11), dp(11))
        button.scaleType = ImageView.ScaleType.FIT_CENTER
        button.isFocusable = true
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

    private fun fixedWidth(width: Int) = LayoutParams(dp(width), LayoutParams.WRAP_CONTENT)

    private fun iconParams(size: Int = 48, start: Int = 0) =
        LayoutParams(dp(size), dp(size)).apply { marginStart = dp(start) }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).toInt()
}
