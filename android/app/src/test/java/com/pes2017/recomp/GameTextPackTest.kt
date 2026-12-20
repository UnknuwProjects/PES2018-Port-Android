package com.pes2017.recomp

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/** The bundled Indonesian game text: where its files go, and what happens to files already there. */
class GameTextPackTest {

    /** A folder install reads its mods from inside the game folder. */
    @Test
    fun aFolderInstallReadsModsFromInsideTheGameFolder() {
        assertEquals(
            "/storage/emulated/0/PES2018/game/mods",
            GameTextPack.modsPath("/storage/emulated/0/PES2018/game", rootIsFile = false),
        )
    }

    /** An ISO has no inside: the mods folder sits beside the image, as the runtime works it out. */
    @Test
    fun anImageInstallReadsModsFromBesideTheImage() {
        assertEquals(
            "/storage/emulated/0/PES2018/mods",
            GameTextPack.modsPath("/storage/emulated/0/PES2018/PES2018-EU.iso", rootIsFile = true),
        )
    }

    /** On: missing files are placed, ours are kept, an older pack is replaced, a foreign file is never touched. */
    @Test
    fun whenOnEachKindOfFileIsTreatedAsItShouldBe() {
        assertEquals(GameTextPack.Act.PLACE, GameTextPack.decide(true, GameTextPack.Placed.ABSENT))
        assertEquals(GameTextPack.Act.KEEP, GameTextPack.decide(true, GameTextPack.Placed.CURRENT))
        assertEquals(GameTextPack.Act.REPLACE, GameTextPack.decide(true, GameTextPack.Placed.PREVIOUS))
        assertEquals(GameTextPack.Act.SKIP, GameTextPack.decide(true, GameTextPack.Placed.FOREIGN))
    }

    /** Off: only our own files come away; everything else is left exactly as found. */
    @Test
    fun whenOffOnlyOurOwnFilesComeAway() {
        assertEquals(GameTextPack.Act.REMOVE, GameTextPack.decide(false, GameTextPack.Placed.CURRENT))
        assertEquals(GameTextPack.Act.REMOVE, GameTextPack.decide(false, GameTextPack.Placed.PREVIOUS))
        assertEquals(GameTextPack.Act.LEAVE, GameTextPack.decide(false, GameTextPack.Placed.ABSENT))
        assertEquals(GameTextPack.Act.LEAVE, GameTextPack.decide(false, GameTextPack.Placed.FOREIGN))
    }

    /** Indonesian chosen: the pack is on, whatever the phone's own language is. */
    @Test
    fun indonesianChosenPutsThePackOn() {
        assertTrue(AppLanguage.ID.gameTextPackOn("en"))
        assertTrue(AppLanguage.ID.gameTextPackOn("id"))
        assertTrue(AppLanguage.ID.gameTextPackOn(""))
    }

    /** Any other named language: no pack exists for it, so the game plays in its own English. */
    @Test
    fun anotherLanguageChosenLeavesThePackOff() {
        for (language in listOf(AppLanguage.EN, AppLanguage.ES, AppLanguage.PT)) {
            assertEquals(language.name, false, language.gameTextPackOn("id"))
            assertEquals(language.name, false, language.gameTextPackOn("en"))
        }
    }

    /** Following the system: the pack is on exactly when the phone is Indonesian, by either code. */
    @Test
    fun followingTheSystemPutsThePackOnForAnIndonesianPhone() {
        assertTrue(AppLanguage.SYSTEM.gameTextPackOn("id"))
        assertTrue(AppLanguage.SYSTEM.gameTextPackOn("in"))
        assertEquals(false, AppLanguage.SYSTEM.gameTextPackOn("en"))
        assertEquals(false, AppLanguage.SYSTEM.gameTextPackOn("es"))
        assertEquals(false, AppLanguage.SYSTEM.gameTextPackOn(""))
    }

    /** The stored value round-trips, and anything unknown reads as following the system. */
    @Test
    fun storedValuesRoundTrip() {
        for (language in AppLanguage.values()) {
            assertEquals(language, AppLanguage.fromStored(language.stored))
        }
        assertEquals(AppLanguage.SYSTEM, AppLanguage.fromStored(null))
        assertEquals(AppLanguage.SYSTEM, AppLanguage.fromStored("klingon"))
    }

    /** The pack the code promises is the pack that was verified: both files, full-length hashes. */
    @Test
    fun thePackCarriesBothFilesWithFullHashes() {
        assertEquals(
            listOf("dt20_eng_x36.cpk", "dt17_x36.cpk"),
            GameTextPack.FILES.map { it.name },
        )
        for (file in GameTextPack.FILES) {
            assertTrue(file.name, file.size > 0)
            assertTrue(file.sha256, file.sha256.matches(Regex("[0-9a-f]{64}")))
        }
    }

    /** The encrypted pack opens with its key and refuses any other. */
    @Test
    fun theEncryptedPackOpensOnlyWithItsKey() {
        val key = ByteArray(32) { it.toByte() }
        val wrong = ByteArray(32) { (it + 1).toByte() }
        val nonce = ByteArray(12) { (it * 7).toByte() }
        val plain = "CPK".toByteArray() + ByteArray(1000) { (it % 251).toByte() }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(
            Cipher.ENCRYPT_MODE,
            SecretKeySpec(key, "AES"),
            GCMParameterSpec(128, nonce),
        )
        cipher.updateAAD("dt17_x36.cpk".toByteArray(Charsets.US_ASCII))
        val sealed = "PESENC1\u0000".toByteArray(Charsets.US_ASCII) + nonce +
            cipher.doFinal(plain)
        assertArrayEquals(
            plain,
            GameTextPack.decryptPack(sealed, "dt17_x36.cpk", key),
        )
        try {
            GameTextPack.decryptPack(sealed, "dt17_x36.cpk", wrong)
            fail("a wrong key opened the pack")
        } catch (_: Exception) {
            // GCM authentication refuses it, as it should.
        }
        try {
            GameTextPack.decryptPack(sealed, "dt20_eng_x36.cpk", key)
            fail("the other file's name opened the pack")
        } catch (_: Exception) {
            // The name is associated data; swapping assets refuses.
        }
    }
}
