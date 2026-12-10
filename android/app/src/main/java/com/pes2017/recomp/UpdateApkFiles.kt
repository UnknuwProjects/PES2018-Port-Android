package com.pes2017.recomp

/**
 * Which downloaded update APKs are leftovers, with no Android in it.
 *
 * The updater writes `PES2018-recomp-<tag>.apk` into the public Download
 * folder, where the player can see and delete it. Older builds wrote it
 * into the app's own files/Download, where nobody finds it. Both places
 * are swept when the app opens: a file whose version is the installed one
 * or older has done its job, and one newer than the installed build is
 * still waiting to be installed and is kept.
 *
 * A test build's name (beta-<sha>) carries no version to compare, so for
 * those the install time decides: a file older than the moment this build
 * was installed predates it and is a leftover, a newer one arrived after
 * and is kept.
 */
object UpdateApkFiles {

    private const val PREFIX = "PES2018-recomp-"

    fun isUpdateApk(name: String): Boolean {
        val lower = name.lowercase()
        return lower.startsWith(PREFIX.lowercase()) &&
            (lower.endsWith(".apk") || lower.endsWith(".apk.part")) &&
            lower.length > PREFIX.length + ".apk".length
    }

    /** The version a downloaded file names, or null when it names none. */
    fun versionOf(name: String): String? {
        if (!isUpdateApk(name)) return null
        var version = name.substring(PREFIX.length)
            .removeSuffix(".part")
            .removeSuffix(".apk")
            .removeSuffix(".APK")
            .removePrefix("v")
            .removePrefix("V")
            .removeSuffix("-compat")
            .trim()
        if (version.isEmpty()) return null
        // Only a plain version can be compared; anything else (a beta tag)
        // leaves the decision to the install time.
        val base = version.substringBefore('-')
        if (base.split('.').any { it.toIntOrNull() == null }) return null
        return version
    }

    /**
     * Whether opening the app should delete this file. The download in
     * flight ([pendingName]) is never touched.
     */
    fun shouldDeleteOnOpen(
        name: String,
        lastModified: Long,
        installedName: String,
        lastUpdateTime: Long,
        pendingName: String,
    ): Boolean {
        if (!isUpdateApk(name) || name == pendingName) return false
        val version = versionOf(name)
        if (version != null && versionOfInstalled(installedName)) {
            // Installed is this version or newer: the file has done its job.
            // A newer file is still waiting for its install.
            return !UpdateFeed.isNewerName(installedName, version)
        }
        return lastUpdateTime > 0 && lastModified in 1..lastUpdateTime
    }

    /** A fresh download replaces every older update file, in both folders. */
    fun shouldDeleteBeforeDownload(name: String): Boolean = isUpdateApk(name)

    private fun versionOfInstalled(installedName: String): Boolean {
        val base = installedName.trim().substringBefore(' ')
            .removePrefix("v").removePrefix("V").substringBefore('-')
        return base.isNotEmpty() && base.split('.').all { it.toIntOrNull() != null }
    }
}
