package com.pes2017.recomp

import android.content.Context
import android.content.res.Configuration
import androidx.appcompat.app.AppCompatActivity
import java.util.Locale

/**
 * Every screen of the app, in whichever process it lives, in the player's
 * language (Prefs.appLanguage).
 *
 * The wrapping is done by hand rather than through AppCompat's per-app
 * locales for one reason: reach. Below Android 13 those locales persist
 * through a metadata service this app does not declare, they are applied
 * per process whenever that process happens to sync them, and the game
 * process -- killed and restarted on every settings relaunch -- has no
 * moment at which a value set from the launcher is guaranteed to have
 * arrived. Reading the same Prefs value every other setting already
 * travels by, at the one moment every activity passes through, has no
 * such gap: the launcher's screens see a change as they are recreated,
 * and a run always starts in a fresh process that reads what the
 * launcher last stored.
 *
 * SYSTEM wraps nothing: the base context goes through untouched, so the
 * phone's locale rules exactly as it did before there was a choice.
 */
abstract class LocalizedActivity : AppCompatActivity() {

    /** The choice this instance was wrapped with, to notice a change made elsewhere. */
    private var wrappedLanguage: AppLanguage? = null

    override fun attachBaseContext(newBase: Context) {
        val language = Prefs(newBase).appLanguage
        wrappedLanguage = language
        super.attachBaseContext(wrap(newBase, language))
    }

    override fun onResume() {
        super.onResume()
        // A choice made on another screen (the launcher under this one, the
        // settings over it) while this one was paused: rebuild in the new
        // language. Posted, so the screen's own onResume finishes first.
        // Inside one process the stored value cannot move under a running
        // screen -- the game process only ever reads what it started with,
        // and stages its own changes through the relaunch intent -- so this
        // never fires mid-match.
        val wrapped = wrappedLanguage ?: return
        window.decorView.post {
            if (!isFinishing && !isDestroyed && Prefs(this).appLanguage != wrapped) recreate()
        }
    }

    companion object {
        /** [base] re-read in [language]; the base itself for SYSTEM. */
        fun wrap(base: Context, language: AppLanguage): Context {
            val tag = language.tag ?: return base
            val locale = Locale.forLanguageTag(tag)
            val config = Configuration(base.resources.configuration)
            config.setLocale(locale)
            config.setLocales(android.os.LocaleList(locale))
            return base.createConfigurationContext(config)
        }
    }
}
