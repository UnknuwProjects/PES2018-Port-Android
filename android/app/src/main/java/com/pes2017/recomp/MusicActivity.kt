package com.pes2017.recomp

import android.os.Bundle
import android.view.View
import android.widget.LinearLayout

/**
 * MUSIC from the launcher: a full page like PATCH, not a dialog. The
 * player is the same view the pause panel's music page hosts, so import,
 * transport, volume, equalizer and the playlist behave identically in
 * both places and the whole page scrolls.
 */
class MusicActivity : LocalizedActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_music)
        applySystemBars()
        findViewById<View>(R.id.back_button).setOnClickListener {
            onBackPressedDispatcher.onBackPressed()
        }
        title = getString(R.string.music_title)
        findViewById<LinearLayout>(R.id.music_container)
            .addView(MusicPlayerView(this))
    }
}
