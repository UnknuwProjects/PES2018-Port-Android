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
    fun menuAndMusicMoveTheCoreWithThem() {
        // The device verdict behind this: menu/music off with the core
        // left on changed nothing in the game.
        for (bound in listOf(
            PatchContentCategory.MENU,
            PatchContentCategory.MUSIC,
        )) {
            assertTrue(PatchContents.togglesWith(bound, bound))
            assertTrue(
                PatchContents.togglesWith(
                    bound, PatchContentCategory.DATABASE,
                ),
            )
            assertTrue(
                PatchContents.togglesWith(
                    bound, PatchContentCategory.OTHER,
                ),
            )
            assertFalse(
                PatchContents.togglesWith(bound, PatchContentCategory.KIT),
            )
        }
        // Other categories move only themselves, core included.
        assertTrue(
            PatchContents.togglesWith(
                PatchContentCategory.KIT, PatchContentCategory.KIT,
            ),
        )
        assertFalse(
            PatchContents.togglesWith(
                PatchContentCategory.KIT, PatchContentCategory.DATABASE,
            ),
        )
        assertFalse(
            PatchContents.togglesWith(
                PatchContentCategory.DATABASE, PatchContentCategory.MENU,
            ),
        )
    }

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
    fun stockLayoutPathsAndUnknownPrefixes() {
        fun verdict(vararg files: Pair<String, Long>) =
            PatchContents.classifyPaths(
                files.map { CpkInnerFile(it.first, it.second) },
            )!!
        // dt15's symbol tree and dt12's demo tree are presentation.
        assertEquals(
            PatchContentCategory.LOGO,
            verdict("common/render/symbol/emblem/e1.dds" to 100L).category,
        )
        assertEquals(
            PatchContentCategory.CLUB_PLAYER,
            verdict("common/render/symbol/player/player0.cpk" to 100L).category,
        )
        assertEquals(
            PatchContentCategory.INTRO,
            verdict("common/demo/fixdemo/goal/a.dds" to 100L).category,
        )
        assertEquals(
            PatchContentCategory.MENU,
            verdict("common/script/flow/Edit/Main/a.bin" to 100L).category,
        )
        // Half named, half not: mixed with composition, not unknown.
        val mixed = verdict(
            "common/menu/general/a.bin" to 50L,
            "common/anime/FoxAnim/Body/a.bin" to 50L,
        )
        assertEquals(PatchContentCategory.MIXED, mixed.category)
        assertEquals(
            listOf("common/anime/foxanim" to 50),
            mixed.unknownPrefixes,
        )
        // Nothing named: unknown, and the prefixes say what it holds.
        val unknown = verdict(
            "common/mob/audience_BB/motion/a.bin" to 90L,
            "common/match/ai/team/a.bin" to 10L,
        )
        assertEquals(PatchContentCategory.OTHER, unknown.category)
        assertEquals("common/mob/audience_bb", unknown.unknownPrefixes[0].first)
        assertEquals(90, unknown.unknownPrefixes[0].second)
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
