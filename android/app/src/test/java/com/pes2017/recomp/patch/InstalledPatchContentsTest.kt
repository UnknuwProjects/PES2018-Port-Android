package com.pes2017.recomp.patch

import com.pes2017.recomp.PatchesRepository
import java.io.File
import java.util.Properties
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

/**
 * The installed contents menu: toggling a component rebuilds only the
 * DpFileList, the files stay, and turning it back on restores its place.
 */
class InstalledPatchContentsTest {

    @Rule
    @JvmField
    val temp = TemporaryFolder()

    private val names = listOf(
        "kit_2026.cpk", "intro_movie.cpk", "mainmenu.cpk",
        "loading_screen.cpk", "stadium_pack.cpk", "01-ELITTEE_SOOCCER.cpk",
    )

    private fun installed(folder: String): File {
        val dir = temp.newFolder(folder)
        names.forEachIndexed { index, name ->
            File(dir, name).writeBytes(SyntheticStfs.cpkPayload(0x200 + index))
        }
        File(dir, "DpFileList.bin").writeBytes(
            SyntheticStfs.dpFileList(*names.toTypedArray()),
        )
        return dir
    }

    private fun listed(dir: File): List<DpFileListEntry> =
        DpFileListParser.parse(File(dir, "DpFileList.bin").readBytes())

    @Test
    fun paddedShippedListIsNormalized() {
        val dir = installed("padded")
        val exact = File(dir, "DpFileList.bin").readBytes()
        // A pack list padded far past its last record: the title reads
        // it, checks the CPK names, and opens none of them.
        File(dir, "DpFileList.bin").writeBytes(exact + ByteArray(2404))

        val normalized = InstalledPatchContents.normalize(dir)

        assertTrue(normalized != null && normalized.contentEquals(exact))
        assertTrue(File(dir, "DpFileList.bin").readBytes().contentEquals(exact))
        assertEquals(names, listed(dir).map { it.name })
        // Already exact: nothing to do.
        assertNull(InstalledPatchContents.normalize(dir))
    }

    @Test
    fun disablingPresentationKeepsFilesAndListOrder() {
        val dir = installed("disable")
        val before = listed(dir)

        val items = InstalledPatchContents.read(dir, null)!!
        assertEquals(names, items.map { it.name })
        assertTrue(items.all { it.enabled })
        assertEquals(
            PatchContentCategory.OTHER,
            items.last().category,
        )

        val keep = items
            .filter { it.category !in PatchContents.STOCK_PRESENTATION }
            .map { it.name }
            .toSet()
        val applied = InstalledPatchContents.apply(dir, keep, null)

        // Files stay installed; only the list changed.
        names.forEach { assertTrue(File(dir, it).isFile) }
        val after = listed(dir)
        assertEquals(
            listOf("kit_2026.cpk", "stadium_pack.cpk", "01-ELITTEE_SOOCCER.cpk"),
            after.map { it.name },
        )
        // Order and priorities of what stayed are the pack's own.
        assertEquals(
            before.filter { it.name in keep }.map { it.priority },
            after.map { it.priority },
        )
        assertEquals(3, applied.enabled)
        assertEquals(names.size, applied.total)

        val reread = InstalledPatchContents.read(dir, applied.record)!!
        assertEquals(
            setOf("intro_movie.cpk", "mainmenu.cpk", "loading_screen.cpk"),
            reread.filter { !it.enabled }.map { it.name }.toSet(),
        )
    }

    @Test
    fun reEnablingRestoresTheOriginalListExactly() {
        val dir = installed("restore")
        val before = listed(dir)
        val applied = InstalledPatchContents.apply(
            dir,
            setOf("kit_2026.cpk"),
            null,
        )
        assertEquals(listOf("kit_2026.cpk"), listed(dir).map { it.name })

        InstalledPatchContents.apply(dir, names.toSet(), applied.record)
        val after = listed(dir)
        assertEquals(before.map { it.name }, after.map { it.name })
        assertEquals(before.map { it.priority }, after.map { it.priority })
        assertEquals(before.map { it.unknown0 }, after.map { it.unknown0 })
        assertEquals(before.map { it.unknown1 }, after.map { it.unknown1 })
    }

    @Test
    fun everythingOffRemovesTheListAndCanComeBack() {
        val dir = installed("alloff")
        val applied = InstalledPatchContents.apply(dir, emptySet(), null)
        assertNull(applied.dpBytes)
        assertFalse(File(dir, "DpFileList.bin").exists())
        names.forEach { assertTrue(File(dir, it).isFile) }

        val items = InstalledPatchContents.read(dir, applied.record)!!
        assertTrue(items.none { it.enabled })
        assertEquals(names, items.map { it.name })

        InstalledPatchContents.apply(dir, names.toSet(), applied.record)
        assertEquals(names, listed(dir).map { it.name })
    }

    @Test
    fun allOffReadsAsCompleteNotDamaged() {
        val dir = installed("alloffstate")
        val applied = InstalledPatchContents.apply(dir, emptySet(), null)
        val meta = Properties().apply {
            setProperty("patch.name", "content")
            setProperty("patch.contents", applied.record)
            setProperty(
                "patch.manifest",
                names.joinToString("\n") { "$it:${File(dir, it).length()}" },
            )
        }
        val data = PatchesRepository.inspectPatch(dir, meta)!!
        assertTrue(data.complete)
        assertEquals(PatchesRepository.Provenance.APP, data.provenance)
        assertEquals(0, data.entries)
        assertEquals(names.size, data.contents.size)
        assertTrue(data.contents.none { it.enabled })
        assertTrue(data.contentsReadable)
    }

    @Test
    fun handCopiedFolderWithoutListStartsOffAndCanEnable() {
        val dir = temp.newFolder("hand")
        File(dir, "kit_2026.cpk").writeBytes(SyntheticStfs.cpkPayload(0x200))
        File(dir, "intro_movie.cpk").writeBytes(SyntheticStfs.cpkPayload(0x201))

        val items = InstalledPatchContents.read(dir, null)!!
        assertTrue(items.none { it.enabled })

        InstalledPatchContents.apply(dir, setOf("kit_2026.cpk"), null)
        assertEquals(listOf("kit_2026.cpk"), listed(dir).map { it.name })
    }

    @Test
    fun unreadableListRefusesAndStaysUntouched() {
        val dir = installed("broken")
        val broken = ByteArray(96) { 0x55 }
        File(dir, "DpFileList.bin").writeBytes(broken)

        assertNull(InstalledPatchContents.read(dir, null))
        try {
            InstalledPatchContents.apply(dir, setOf("kit_2026.cpk"), null)
            fail("apply must refuse an unreadable list")
        } catch (expected: IllegalStateException) {
            // Refused, as designed.
        }
        assertTrue(File(dir, "DpFileList.bin").readBytes().contentEquals(broken))

        val data = PatchesRepository.inspectPatch(dir)!!
        assertFalse(data.contentsReadable)
        assertTrue(data.contents.isEmpty())
    }

    @Test
    fun entriesNamingMissingFilesAreDroppedOnApply() {
        val dir = installed("missing")
        File(dir, "DpFileList.bin").writeBytes(
            SyntheticStfs.dpFileList("kit_2026.cpk", "ghost.cpk", "intro_movie.cpk"),
        )
        val applied = InstalledPatchContents.apply(
            dir,
            setOf("kit_2026.cpk", "intro_movie.cpk"),
            null,
        )
        assertEquals(listOf("ghost.cpk"), applied.droppedMissing)
        assertEquals(
            listOf("kit_2026.cpk", "intro_movie.cpk"),
            listed(dir).map { it.name },
        )
    }

    @Test
    fun staleRecordIsRebuiltFromTheFolder() {
        val dir = installed("stale")
        // A record from another pack: none of these names are here.
        val foreign = "100\t100\t101\tother.cpk\n99\t100\t101\tanother.cpk"
        val items = InstalledPatchContents.read(dir, foreign)!!
        assertEquals(names, items.map { it.name })
        assertTrue(items.all { it.enabled })
    }

    @Test
    fun partialMergeKeepsDisabledPlaces() {
        val dir = installed("merge")
        val applied = InstalledPatchContents.apply(
            dir,
            setOf("kit_2026.cpk", "stadium_pack.cpk"),
            null,
        )
        // A later CPK-only install merges one new file in.
        val merged = InstalledPatchContents.mergeRecord(
            applied.record,
            emptyList(),
            listOf("new_kit.cpk"),
        )
        File(dir, "new_kit.cpk").writeBytes(SyntheticStfs.cpkPayload(0x300))
        val items = InstalledPatchContents.read(dir, merged)!!
        assertEquals(names + "new_kit.cpk", items.map { it.name })
        assertFalse(items.first { it.name == "intro_movie.cpk" }.enabled)
        // The new file appends below the pack's own priorities.
        assertTrue(
            items.last().priority <
                items.dropLast(1).minOf { it.priority },
        )
    }
}
