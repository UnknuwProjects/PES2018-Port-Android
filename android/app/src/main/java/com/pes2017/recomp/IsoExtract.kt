package com.pes2017.recomp

import java.io.File

/**
 * Extracting the disc image into a folder beside it, so the image itself
 * can go and the space comes back.
 *
 * Beside the image is the whole point: saves, DLC, patches and logs live
 * in the image's parent folder, and the extracted folder's parent is that
 * same folder, so nothing the player already has moves or is orphaned.
 *
 * The image is deleted only on the player's explicit choice, only after
 * the extract finished, and only after the extracted executable checks
 * out. Any failure anywhere keeps the image exactly as it was.
 */
object IsoExtract {

    /** Roughly what the files the game needs come to; the installer checks exactly. */
    const val ESTIMATED_BYTES = 7L * 1024 * 1024 * 1024

    fun isIsoName(name: String): Boolean = name.trim().endsWith(".iso", ignoreCase = true)

    fun isIso(file: File): Boolean = file.isFile && isIsoName(file.name)

    /**
     * Where the extract lands: a folder named after the image, beside it.
     * "Download/PES/PES 2018.iso" extracts to "Download/PES/PES 2018", so
     * the shared folder above both stays "Download/PES".
     */
    fun targetFor(iso: File): File {
        val trimmed = iso.name.trim()
        val base = if (trimmed.endsWith(".iso", ignoreCase = true)) {
            trimmed.dropLast(4).trim()
        } else {
            trimmed
        }.ifEmpty { "game" }
        val parent = iso.absoluteFile.parentFile ?: File(".")
        return File(parent, base)
    }

    /**
     * Whether the image may be deleted now. Every condition matters: the
     * player chose it, the extract reported success, the extracted
     * executable verified, and the image is not inside (or the same as)
     * the folder just written -- deleting that would delete the game.
     */
    fun shouldDelete(
        playerChoseDelete: Boolean,
        extractSucceeded: Boolean,
        extractedVerified: Boolean,
        iso: File,
        target: File,
    ): Boolean {
        if (!playerChoseDelete || !extractSucceeded || !extractedVerified) return false
        val isoPath = runCatching { iso.canonicalPath }.getOrDefault(iso.absolutePath)
        val targetPath = runCatching { target.canonicalPath }
            .getOrDefault(target.absolutePath)
        if (isoPath == targetPath) return false
        if (isoPath.startsWith(targetPath + File.separator)) return false
        if (targetPath.startsWith(isoPath + File.separator)) return false
        return true
    }

    /** Space the player gets back once the image goes, roughly; never negative. */
    fun spaceBack(isoBytes: Long): Long = maxOf(0L, isoBytes - ESTIMATED_BYTES)
}
