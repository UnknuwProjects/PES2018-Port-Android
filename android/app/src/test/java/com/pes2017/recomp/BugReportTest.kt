package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The bug report's words: the note, the share text, the settings dump. */
class BugReportTest {

    @Test
    fun theNoteIsTrimmedAndBounded() {
        assertEquals("black polygons", BugReport.cleanNote("  black polygons  "))
        assertEquals("", BugReport.cleanNote("   "))
        assertEquals(BugReport.NOTE_MAX, BugReport.cleanNote("x".repeat(5000)).length)
    }

    @Test
    fun theShareTextLeadsWithTheDescription() {
        val text = BugReport.shareText("stuck after a goal", "1.0.3 (110300)", "Xiaomi 22101316G, Android 14")
        assertTrue(text.startsWith("stuck after a goal\n"))
        assertTrue(text.contains("PES 2018 Android 1.0.3 (110300)"))
        assertTrue(text.contains("Xiaomi 22101316G, Android 14"))
        assertTrue(text.contains(BugReport.ISSUES_URL))
    }

    @Test
    fun anEmptyDescriptionStillNamesTheBuild() {
        val text = BugReport.shareText("", "beta-abc", "Pixel, Android 15")
        assertTrue(text.startsWith("PES 2018 Android beta-abc"))
    }

    @Test
    fun settingsAreSortedAndSecretsStayOut() {
        val text = BugReport.settingsText(
            mapOf(
                "scene" to 63,
                "api_token" to "hunter2",
                "crowd" to "off",
                "layout" to "y".repeat(500),
            ),
        )
        assertFalse(text.contains("hunter2"))
        assertFalse(text.contains("api_token"))
        assertTrue(text.indexOf("crowd=off") < text.indexOf("layout="))
        assertTrue(text.indexOf("layout=") < text.indexOf("scene=63"))
        assertTrue(text.lines().first { it.startsWith("layout=") }.length <= 7 + BugReport.VALUE_MAX)
    }

    @Test
    fun theFormIsTheReportForm() {
        assertEquals("https://forms.gle/rLKKX66cTXe9xGQV9", BugReport.FORM_URL)
    }

    @Test
    fun discordIsTheBugChannel() {
        assertEquals(
            "https://discord.com/channels/1572940290283667466/1573336660379304096",
            BugReport.DISCORD_URL,
        )
    }

    @Test
    fun onlyOurZipsArePrunedFromLogs() {
        assertTrue(BugReport.isDiagnosticsZip("pes2018-diagnostics-beta-1-20261210-Xiaomi.zip"))
        assertFalse(BugReport.isDiagnosticsZip("patch.zip"))
        assertFalse(BugReport.isDiagnosticsZip("pes2018-diagnostics-beta.zip.tmp"))
    }

    @Test
    fun unstoredSwitchesShowTheirEffectiveValue() {
        // Never stored, so absent from the preferences dump: the
        // effective values fill them in, and a stored value wins.
        val text = BugReport.settingsText(
            mapOf("shadows" to false),
            mapOf(
                "shadows" to true,
                "playerDetailLow" to true,
                "prefer60Hz" to false,
            ),
        )
        assertTrue(text.contains("shadows=false\n"))
        assertFalse(text.contains("shadows=true"))
        assertTrue(text.contains("playerDetailLow=true\n"))
        assertTrue(text.contains("prefer60Hz=false\n"))
    }

    @Test
    fun noSettingsSaysSo() {
        assertEquals("(no settings stored)\n", BugReport.settingsText(emptyMap<String, Any>()))
    }
}
