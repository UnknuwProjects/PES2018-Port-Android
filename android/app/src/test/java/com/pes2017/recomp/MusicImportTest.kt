package com.pes2017.recomp

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.File
import java.nio.file.Files

class MusicImportTest {

    private fun source(
        name: String, bytes: ByteArray, deleted: MutableList<String>,
        deleteWorks: Boolean = true, declaredSize: Long = bytes.size.toLong(),
    ) = MusicImport.Source(
        name = name,
        size = declaredSize,
        open = { ByteArrayInputStream(bytes) },
        delete = { if (deleteWorks) deleted += name; deleteWorks },
    )

    @Test fun copyKeepsSourcesAndNamesCollisions() {
        val dest = Files.createTempDirectory("music-import").toFile()
        try {
            File(dest, "song.mp3").writeBytes(byteArrayOf(9))
            val deleted = mutableListOf<String>()
            val result = MusicImport.importAll(
                listOf(
                    source("song.mp3", byteArrayOf(1, 2, 3), deleted),
                    source("cover.jpg", byteArrayOf(1), deleted),
                    source("empty.flac", ByteArray(0), deleted),
                ),
                dest, move = false,
            )
            assertEquals(1, result.imported)
            assertEquals(2, result.skipped)
            assertTrue(deleted.isEmpty())
            assertArrayEquals(byteArrayOf(9), File(dest, "song.mp3").readBytes())
            assertArrayEquals(byteArrayOf(1, 2, 3), File(dest, "song (2).mp3").readBytes())
            assertFalse(File(dest, "song (2).mp3.part").exists())
        } finally { dest.deleteRecursively() }
    }

    @Test fun moveDeletesOnlyAfterVerifiedCopy() {
        val dest = Files.createTempDirectory("music-import").toFile()
        try {
            val deleted = mutableListOf<String>()
            val result = MusicImport.importAll(
                listOf(
                    source("a.mp3", byteArrayOf(1, 2), deleted),
                    // Declared size lies: verification must refuse the copy
                    // and the source must survive the move.
                    source("b.mp3", byteArrayOf(1, 2), deleted, declaredSize = 99),
                    source("c.mp3", byteArrayOf(3), deleted, deleteWorks = false),
                ),
                dest, move = true,
            )
            assertEquals(2, result.imported)
            assertEquals(1, result.moved)
            assertEquals(1, result.keptSources)
            assertEquals(1, result.failed)
            assertEquals(listOf("a.mp3"), deleted)
            assertTrue(File(dest, "a.mp3").isFile)
            assertFalse(File(dest, "b.mp3").exists())
            assertFalse(File(dest, "b.mp3.part").exists())
            assertTrue(File(dest, "c.mp3").isFile)
        } finally { dest.deleteRecursively() }
    }

    @Test fun cancelStopsAndKeepsTheRest() {
        val dest = Files.createTempDirectory("music-import").toFile()
        try {
            val deleted = mutableListOf<String>()
            var checks = 0
            val result = MusicImport.importAll(
                listOf(
                    source("a.mp3", byteArrayOf(1), deleted),
                    source("b.mp3", byteArrayOf(2), deleted),
                ),
                dest, move = true,
                shouldContinue = { ++checks <= 2 },
            )
            assertTrue(result.cancelled)
            assertEquals(1, result.imported)
            assertEquals(listOf("a.mp3"), deleted)
            assertFalse(File(dest, "b.mp3").exists())
        } finally { dest.deleteRecursively() }
    }

    @Test fun safeNamesStayPlainFiles() {
        assertEquals("song.mp3", MusicImport.safeName("../../song.MP3"))
        assertEquals("song.mp3", MusicImport.safeName("folder\\song.mp3"))
        assertEquals("hidden.mp3", MusicImport.safeName(".hidden.mp3"))
        assertTrue(MusicImport.isSupported("a.OPUS"))
        assertFalse(MusicImport.isSupported("a.zip"))
        assertEquals("a (3).mp3", MusicImport.uniqueName("a.mp3", setOf("a.mp3", "a (2).mp3")))
    }
}
