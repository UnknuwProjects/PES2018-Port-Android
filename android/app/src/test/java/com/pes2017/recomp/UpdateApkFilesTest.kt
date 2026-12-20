package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** Leftover update APKs: deleted once installed, kept while still newer. */
class UpdateApkFilesTest {

    @Test
    fun recognisesOnlyUpdaterFiles() {
        assertTrue(UpdateApkFiles.isUpdateApk("PES2018-recomp-v1.0.3.apk"))
        assertTrue(UpdateApkFiles.isUpdateApk("PES2018-recomp-v1.0.4.apk.part"))
        assertFalse(UpdateApkFiles.isUpdateApk("PES2018.apk"))
        assertFalse(UpdateApkFiles.isUpdateApk("PES2018-recomp-v1.0.3.zip"))
        assertFalse(UpdateApkFiles.isUpdateApk("notes.txt"))
    }

    @Test
    fun readsTheVersionFromTheName() {
        assertEquals("1.0.3", UpdateApkFiles.versionOf("PES2018-recomp-v1.0.3.apk"))
        assertEquals("1.0.4", UpdateApkFiles.versionOf("PES2018-recomp-1.0.4-compat.apk"))
        assertNull(UpdateApkFiles.versionOf("PES2018-recomp-beta-910f963.apk"))
        assertNull(UpdateApkFiles.versionOf("other.apk"))
    }

    @Test
    fun deletesInstalledOrOlderKeepsNewer() {
        // Installed 1.0.3: its own file and older ones go, 1.0.4 waits.
        assertTrue(delete("PES2018-recomp-v1.0.3.apk", installed = "1.0.3"))
        assertTrue(delete("PES2018-recomp-v1.0.2.apk", installed = "1.0.3"))
        assertFalse(delete("PES2018-recomp-v1.0.4.apk", installed = "1.0.3"))
        assertFalse(delete("PES2018-recomp-v1.0.3.apk", installed = "1.0.2"))
    }

    @Test
    fun neverTouchesTheDownloadInFlightOrOtherFiles() {
        assertFalse(
            UpdateApkFiles.shouldDeleteOnOpen(
                "PES2018-recomp-v1.0.3.apk", 10, "1.0.3", 20,
                pendingName = "PES2018-recomp-v1.0.3.apk",
            )
        )
        assertFalse(delete("PES2018.apk", installed = "1.0.3"))
    }

    @Test
    fun betaBuildsDecideByInstallTime() {
        // beta-910f963 has no version: a file from before this install is a
        // leftover, one downloaded after it is still waiting.
        assertTrue(
            UpdateApkFiles.shouldDeleteOnOpen(
                "PES2018-recomp-v1.0.3.apk", 100, "beta-910f963", 200, "",
            )
        )
        assertFalse(
            UpdateApkFiles.shouldDeleteOnOpen(
                "PES2018-recomp-v1.0.4.apk", 300, "beta-910f963", 200, "",
            )
        )
    }

    @Test
    fun aFreshDownloadReplacesEveryOlderFile() {
        assertTrue(UpdateApkFiles.shouldDeleteBeforeDownload("PES2018-recomp-v1.0.2.apk"))
        assertFalse(UpdateApkFiles.shouldDeleteBeforeDownload("PES2018.iso"))
    }

    private fun delete(name: String, installed: String): Boolean =
        UpdateApkFiles.shouldDeleteOnOpen(name, 100, installed, 200, "")
}
