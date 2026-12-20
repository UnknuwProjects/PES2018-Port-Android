package com.pes2017.recomp

/**
 * The words a bug report carries beside its zip: the player's own
 * description, the build and phone it came from, and where reports go.
 *
 * Pure on purpose, like [Scrub]'s rules: the panel gathers the facts,
 * this shapes them, and a plain JVM test can hold the shaping to
 * account. The zip leaves through the system share sheet, so the
 * player sends it with whatever app they already have; the form is
 * the other door, for a player with no chat or mail app to send
 * from -- it asks for the Google account every Android phone
 * already carries, because its file upload requires a sign-in. The
 * Discord channel is the third door, for a player already there.
 */
object BugReport {

    /** Where a report with an account can be filed; the zip attaches there too. */
    const val ISSUES_URL = "https://github.com/UnknuwProjects/PES2018-Port-Android/issues"

    /** The report form; the zip made here is attached there. */
    const val FORM_URL = "https://forms.gle/rLKKX66cTXe9xGQV9"

    /** The Discord bug channel; the zip made here attaches there. */
    const val DISCORD_URL =
        "https://discord.com/channels/1572940290283667466/1573336660379304096"

    /** A description is a sentence or two, not a second log file. */
    const val NOTE_MAX = 1000

    /** One settings value in the zip; the long ones are layouts, not evidence. */
    const val VALUE_MAX = 200

    /** Keys whose values never belong in a shared zip, whatever they hold. */
    private val SECRET_KEY = Regex("(?i)token|password|passwd|secret|credential|api[_-]?key")

    /** The player's description as the report keeps it: trimmed and bounded. */
    fun cleanNote(raw: String): String = raw.trim().take(NOTE_MAX)

    /** Only our own exports are pruned from the shared logs folder. */
    fun isDiagnosticsZip(name: String): Boolean =
        name.startsWith("pes2018-diagnostics-") && name.endsWith(".zip")

    /**
     * The text that travels with the zip through the share sheet, so a
     * report landing in a chat or an inbox says what it is before the
     * zip is opened. The description leads when there is one.
     */
    fun shareText(note: String, version: String, device: String): String {
        val lines = ArrayList<String>(4)
        cleanNote(note).takeIf { it.isNotEmpty() }?.let { lines += it }
        lines += "PES 2018 Android $version"
        lines += device
        lines += "Bug report zip attached. Reports: $ISSUES_URL"
        return lines.joinToString("\n")
    }

    /**
     * The settings as `state/settings.txt` in the zip: every stored
     * preference, sorted, one per line. [effective] fills keys that
     * were never stored, so a switch still at its default is named
     * with the value the run actually used; a stored value always
     * wins. Secret-looking keys are left out entirely and long
     * values are cut, so the file stays the size of the evidence it
     * is. Paths in values are the caller's to scrub, like every
     * other text entry in the zip.
     */
    fun settingsText(
        values: Map<String, *>,
        effective: Map<String, *> = emptyMap<String, Any?>(),
    ): String {
        val merged = HashMap<String, Any?>()
        for ((key, value) in effective) merged[key] = value
        for ((key, value) in values) merged[key] = value
        val lines = merged.entries
            .filter { !SECRET_KEY.containsMatchIn(it.key) }
            .sortedBy { it.key }
            .map { (key, value) -> "$key=${value.toString().take(VALUE_MAX)}" }
        return if (lines.isEmpty()) "(no settings stored)\n" else lines.joinToString("\n") + "\n"
    }
}
