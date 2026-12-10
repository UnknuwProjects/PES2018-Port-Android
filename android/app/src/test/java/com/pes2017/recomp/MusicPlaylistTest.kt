package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files
import kotlin.random.Random

class MusicPlaylistTest {
    @Test fun scanFindsOnlyMusicAndSorts() {
        val root = Files.createTempDirectory("music").toFile()
        try {
            File(root, "b.MP3").writeBytes(byteArrayOf(1))
            File(root, "a.flac").writeBytes(byteArrayOf(1))
            File(root, "cover.jpg").writeBytes(byteArrayOf(1))
            File(root, "empty.mp3").writeBytes(byteArrayOf())
            assertEquals(listOf("a.flac", "b.MP3"), MusicPlaylist.scan(listOf(root)).map { it.name })
        } finally { root.deleteRecursively() }
    }

    @Test fun orderRepeatAndShuffle() {
        assertEquals(1, MusicPlaylist.nextIndex(0, 3, false, MusicPlaylist.Repeat.OFF, true))
        assertNull(MusicPlaylist.nextIndex(2, 3, false, MusicPlaylist.Repeat.OFF, true))
        assertEquals(0, MusicPlaylist.nextIndex(2, 3, false, MusicPlaylist.Repeat.ALL, true))
        assertEquals(2, MusicPlaylist.nextIndex(2, 3, false, MusicPlaylist.Repeat.ONE, true))
        assertEquals(0, MusicPlaylist.nextIndex(2, 3, false, MusicPlaylist.Repeat.OFF, false))
        assertEquals(2, MusicPlaylist.previousIndex(0, 3))
        repeat(30) {
            val next = MusicPlaylist.nextIndex(1, 4, true, MusicPlaylist.Repeat.ALL, true, Random(it))!!
            assertTrue(next in 0 until 4 && next != 1)
        }
    }

    @Test fun equalizerPresetsAndCustomClamp() {
        assertEquals(listOf(0, 0, 0, 0, 0),
            MusicPlaylist.eqBands(MusicPlaylist.EqPreset.FLAT, emptyList()))
        assertTrue(MusicPlaylist.eqBands(MusicPlaylist.EqPreset.BASS, emptyList())[0] > 0)
        assertTrue(MusicPlaylist.eqBands(MusicPlaylist.EqPreset.TREBLE, emptyList())[4] > 0)
        assertTrue(MusicPlaylist.eqBands(MusicPlaylist.EqPreset.VOCAL, emptyList())[2] >
            MusicPlaylist.eqBands(MusicPlaylist.EqPreset.VOCAL, emptyList())[0])
        assertEquals(listOf(1200, -1200, 0, 0, 0),
            MusicPlaylist.eqBands(MusicPlaylist.EqPreset.CUSTOM, listOf(9999, -9999)))
        // Every named preset is a full, in-range, distinct curve.
        val named = MusicPlaylist.EqPreset.entries
            .filter { it != MusicPlaylist.EqPreset.CUSTOM }
        assertEquals(15, named.size)
        val curves = named.map { MusicPlaylist.eqBands(it, emptyList()) }
        curves.forEach { curve ->
            assertEquals(5, curve.size)
            assertTrue(curve.all { it in -1200..1200 })
        }
        assertEquals(curves.size, curves.toSet().size)
        assertTrue(MusicPlaylist.eqBands(MusicPlaylist.EqPreset.HIPHOP, emptyList())[0] >
            MusicPlaylist.eqBands(MusicPlaylist.EqPreset.POP, emptyList())[0])
        assertTrue(MusicPlaylist.eqBands(MusicPlaylist.EqPreset.METAL, emptyList())[2] < 0)
        assertTrue(MusicPlaylist.eqBands(MusicPlaylist.EqPreset.ACOUSTIC, emptyList())
            .all { it > 0 })
    }

    @Test fun crossProcessSyncCodecAndFreshness() {
        val remote = OwnMusicSync.Remote(
            pid = 4242, active = true, playing = true, volume = 0,
            shuffle = true, repeat = MusicPlaylist.Repeat.ONE, duck = true,
            preset = MusicPlaylist.EqPreset.ROCK,
            bands = listOf(500, 300, -100, 300, 600),
            updatedMs = 10_000, path = "/music/a=b song.mp3",
        )
        assertEquals(remote, OwnMusicSync.decodeState(OwnMusicSync.encodeState(remote)))
        // Fresh only for the other process, and only while recently published.
        assertTrue(remote.fresh(12_000, ownPid = 1111))
        assertFalse(remote.fresh(12_000, ownPid = 4242))
        assertFalse(remote.fresh(20_000, ownPid = 1111))
        assertFalse(remote.copy(active = false).fresh(12_000, ownPid = 1111))
        assertNull(OwnMusicSync.decodeState("garbage"))
        val command = OwnMusicSync.Command(99, "play", "/music/a=b song.mp3")
        assertEquals(command, OwnMusicSync.decodeCommand(OwnMusicSync.encodeCommand(command)))
        assertNull(OwnMusicSync.decodeCommand("seq=x"))
    }
}
