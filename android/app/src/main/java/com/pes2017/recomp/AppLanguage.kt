package com.pes2017.recomp

/**
 * The one language choice for the whole app: the launcher's screens, the
 * pause panel and the game's own text all follow it (Prefs.appLanguage).
 *
 * SYSTEM is the first-run default and means the phone decides, exactly as
 * the app behaved before there was a choice. A named language applies
 * everywhere, in both processes: every activity wraps its base context
 * with it (LocalizedActivity), so a screen reads the same value whichever
 * process it lives in.
 *
 * The game's own text follows the same choice, through the one translation
 * there is: the bundled Indonesian pack (GameTextPack). Indonesian chosen
 * -- or SYSTEM on an Indonesian phone -- and the pack is on; any other
 * choice and the game plays in its own English, because no pack exists
 * for it.
 */
enum class AppLanguage(val stored: String, val tag: String?) {

    SYSTEM("system", null),
    ID("id", "id"),
    EN("en", "en"),
    ES("es", "es"),
    PT("pt", "pt");

    /**
     * Whether the bundled Indonesian game text is in place under this
     * choice. [systemLanguage] is the phone's language code, read from the
     * system configuration -- never from a wrapped context, which would
     * only report this app's own choice back. Indonesian answers to both
     * its modern code ("id") and the legacy one ("in") Android still
     * reports on some phones.
     */
    fun gameTextPackOn(systemLanguage: String): Boolean = when (this) {
        ID -> true
        SYSTEM -> systemLanguage == "id" || systemLanguage == "in"
        EN, ES, PT -> false
    }

    companion object {
        /** The stored value back to a choice; anything unknown is SYSTEM. */
        fun fromStored(value: String?): AppLanguage =
            values().firstOrNull { it.stored == value } ?: SYSTEM
    }
}
