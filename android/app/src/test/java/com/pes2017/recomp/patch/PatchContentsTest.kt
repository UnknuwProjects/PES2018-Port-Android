package com.pes2017.recomp.patch

import com.pes2017.recomp.patch.install.InstallResult
import com.pes2017.recomp.patch.install.InstallSelection
import com.pes2017.recomp.patch.install.PatchInstaller
import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

/** Contents menu categories and the partial-component install behind them. */
class PatchContentsTest {

    @Rule
    @JvmField
    val temp = TemporaryFolder()

    @Test
    fun categoriesComeFromNamesAndUnknownStaysUnknown() {
        assertEquals(
            PatchContentCategory.INTRO,
            PatchContents.categorize("01-intro_movie.cpk"),
        )
        assertEquals(
            PatchContentCategory.MENU,
            PatchContents.categorize("mainmenu_theme.cpk"),
        )
        assertEquals(
            PatchContentCategory.LOADING,
            PatchContents.categorize("loading_screen.cpk"),
        )
        assertEquals(
            PatchContentCategory.STADIUM,
            PatchContents.categorize("estadios_sulamericanos.cpk"),
        )
        assertEquals(
            PatchContentCategory.KIT,
            PatchContents.categorize("uniformes_2026.cpk"),
        )
        assertEquals(
            PatchContentCategory.HUD,
            PatchContents.categorize("placar_sporttv.cpk"),
        )
        assertEquals(
            PatchContentCategory.CLUB_PLAYER,
            PatchContents.categorize("clubes_brasileiros.cpk"),
        )
        assertEquals(
            PatchContentCategory.LANGUAGE,
            PatchContents.categorize("dt20_eng_x36.cpk"),
        )
        // A name that says nothing is not guessed at.
        assertEquals(
            PatchContentCategory.OTHER,
            PatchContents.categorize("01-ELITTEE_SOOCCER.cpk"),
        )
        assertTrue(PatchContentCategory.INTRO in PatchContents.STOCK_PRESENTATION)
        assertTrue(PatchContentCategory.MENU in PatchContents.STOCK_PRESENTATION)
        assertTrue(PatchContentCategory.LOADING in PatchContents.STOCK_PRESENTATION)
    }

    @Test
    fun serializedListRoundTrips() {
        val entries = DpFileListParser.parse(
            SyntheticStfs.dpFileList("kit.cpk", "intro.cpk"),
        )
        val again = DpFileListParser.parse(DpFileListParser.serialize(entries))
        assertEquals(entries.map { it.name }, again.map { it.name })
        assertEquals(entries.map { it.priority }, again.map { it.priority })
    }

    @Test
    fun keepingStockPresentationInstallsOnlyTheRest() {
        val source = temp.newFolder("source")
        val names = listOf(
            "kit_2026.cpk", "intro_movie.cpk", "mainmenu.cpk",
            "loading_screen.cpk", "stadium_pack.cpk",
        )
        names.forEachIndexed { index, name ->
            File(source, name).writeBytes(SyntheticStfs.cpkPayload(0x200 + index))
        }
        File(source, "DpFileList.bin").writeBytes(
            SyntheticStfs.dpFileList(*names.toTypedArray()),
        )
        val plan = FolderSource(source).use { scanned ->
            PatchScanner(temp.newFolder("scratch")).scan(scanned)
        }
        assertEquals(names.size, plan.cpks.size)

        // The keep-stock choice: everything except intro/menu/loading.
        val keep = PatchContents.items(plan)
            .filter { it.category !in PatchContents.STOCK_PRESENTATION }
            .map { it.name }
            .toSet()
        assertEquals(setOf("kit_2026.cpk", "stadium_pack.cpk"), keep)

        val root = temp.newFolder("root")
        val selection = InstallSelection(
            patch = true,
            editedData = false,
            cpkNames = keep,
            moveSource = true,
        )
        assertTrue(selection.isPartialComponents(plan))
        val result = PatchInstaller(root, freeSpace = { Long.MAX_VALUE }).install(
            FolderSource(source),
            plan,
            selection,
        )
        assertTrue(result.toString(), result is InstallResult.Success)

        val patchDir = File(root, "dlc/SYSTEM00000000")
        assertTrue(File(patchDir, "kit_2026.cpk").isFile)
        assertTrue(File(patchDir, "stadium_pack.cpk").isFile)
        assertFalse(File(patchDir, "intro_movie.cpk").exists())
        assertFalse(File(patchDir, "mainmenu.cpk").exists())
        assertFalse(File(patchDir, "loading_screen.cpk").exists())

        // The list that landed names exactly what landed, in order.
        val landed = DpFileListParser.parse(File(patchDir, "DpFileList.bin").readBytes())
        assertEquals(listOf("kit_2026.cpk", "stadium_pack.cpk"), landed.map { it.name })

        // Move stages loose files by hard link on one filesystem, and the
        // installer itself never deletes the source: that is the service's
        // step after a verified commit, refused for a partial selection.
        assertTrue(
            Files.isSameFile(
                File(patchDir, "kit_2026.cpk").toPath(),
                File(source, "kit_2026.cpk").toPath(),
            ),
        )
        names.forEach { assertTrue(File(source, it).isFile) }
    }
}
