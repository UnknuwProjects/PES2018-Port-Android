package com.pes2017.recomp.patch

import java.io.ByteArrayInputStream
import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

class CustomPatchTest {

    private fun entry(path: String, bytes: ByteArray) =
        CpkWriteEntry(path, bytes.size.toLong()) { ByteArrayInputStream(bytes) }

    private fun dds(size: Int = 256): ByteArray =
        ByteArray(size) { index -> if (index < 4) "DDS "[index].code.toByte() else index.toByte() }

    @Test
    fun builtCpkReadsBackWithExactPayloads() {
        val dir = Files.createTempDirectory("cpk-writer").toFile()
        val target = File(dir, "custom.cpk")
        val ball = dds(5000)
        val bin = ByteArray(123) { it.toByte() }
        CpkWriter.write(
            listOf(
                entry("common/character0/model/character/ball/ball000/ball.dds", ball),
                entry("common/etc/pesdb/Ball.bin", bin),
            ),
            target,
        )
        val sampled = CpkToc.sample(target)!!
        assertEquals(
            listOf(
                "common/character0/model/character/ball/ball000/ball.dds",
                "common/etc/pesdb/Ball.bin",
            ),
            sampled.map { it.path },
        )
        assertEquals(listOf(5000L, 123L), sampled.map { it.size })
        assertTrue(target.length() > 4096)
    }

    @Test
    fun installPutsCustomFirstAndBacksUpPreviousList() {
        val root = Files.createTempDirectory("custom-patch").toFile()
        val patchDir = File(root, "dlc/SYSTEM00000000").apply { mkdirs() }
        File(patchDir, "01-PACK.cpk").writeBytes(ByteArray(8192))
        val oldDp = DpFileListParser.serialize(
            listOf(DpFileListEntry(0, 36, 100, 101, "01-PACK.cpk")),
        )
        File(patchDir, "DpFileList.bin").writeBytes(oldDp)

        val built = CustomPatch.install(
            root,
            patchDir,
            listOf(entry("common/etc/pesdb/Ball.bin", ByteArray(64) { 7 })),
        )
        val entries = DpFileListParser.parse(
            File(patchDir, "DpFileList.bin").readBytes(),
        )
        assertEquals(CustomPatch.NAME, entries[0].name)
        assertEquals(37, entries[0].priority)
        assertEquals("01-PACK.cpk", entries[1].name)
        assertTrue(File(patchDir, CustomPatch.NAME).isFile)
        assertTrue(
            File(built.backupDir, "DpFileList.bin").readBytes()
                .contentEquals(oldDp),
        )
        // Contents menu can turn it off without deleting it.
        val items = InstalledPatchContents.read(patchDir, null)!!
        assertTrue(items.first { it.name == CustomPatch.NAME }.enabled)
    }

    @Test
    fun badFilesAreRefusedBeforeAnythingIsWritten() {
        val root = Files.createTempDirectory("custom-bad").toFile()
        val patchDir = File(root, "dlc/SYSTEM00000000").apply { mkdirs() }
        for (bad in listOf(
            entry("../common/etc/Ball.bin", ByteArray(8)),
            entry("ball.dds", dds()),
            entry("common/ball.dds", ByteArray(256)),
            entry("common/evil.exe", ByteArray(8)),
        )) {
            try {
                CustomPatch.install(root, patchDir, listOf(bad))
                fail("accepted ${bad.path}")
            } catch (_: IllegalArgumentException) {
                // expected
            }
        }
        assertTrue(!File(patchDir, CustomPatch.NAME).exists())
        assertTrue(!File(patchDir, "DpFileList.bin").exists())
    }

    @Test
    fun unreadableListRefusesBuild() {
        val root = Files.createTempDirectory("custom-unreadable").toFile()
        val patchDir = File(root, "dlc/SYSTEM00000000").apply { mkdirs() }
        File(patchDir, "DpFileList.bin").writeBytes(ByteArray(96) { 9 })
        try {
            CustomPatch.install(
                root,
                patchDir,
                listOf(entry("common/etc/pesdb/Ball.bin", ByteArray(8))),
            )
            fail("built over an unreadable list")
        } catch (_: IllegalStateException) {
            // expected
        }
        assertTrue(!File(patchDir, CustomPatch.NAME).exists())
    }

    @Test
    fun templatesCoverEveryCategoryAndPreviewGroups() {
        assertEquals(
            setOf("ball", "kit", "face", "stadium", "hud", "menu", "music", "boots"),
            CustomPatchTemplates.all.map { it.id }.toSet(),
        )
        for (template in CustomPatchTemplates.all) {
            for (example in template.examples) {
                CpkWriter.validatePath(example)
            }
        }
        val preview = CustomPatchTemplates.preview(
            listOf(
                entry("common/render/model/ball/ball000/ball000_c.dds", dds(1000)),
                entry("common/menu/general/game2d.bin", ByteArray(10)),
            ),
        )
        assertEquals("ball", preview[0].first)
        assertEquals("hud", preview[1].first)
    }

    @Test
    fun exportImportAndUndoRoundTrip() {
        val root = Files.createTempDirectory("custom-share").toFile()
        val patchDir = File(root, "dlc/SYSTEM00000000").apply { mkdirs() }
        File(patchDir, "01-PACK.cpk").writeBytes(ByteArray(8192))
        val oldDp = DpFileListParser.serialize(
            listOf(DpFileListEntry(0, 36, 100, 101, "01-PACK.cpk")),
        )
        File(patchDir, "DpFileList.bin").writeBytes(oldDp)
        CustomPatch.install(
            root, patchDir,
            listOf(
                entry("common/render/model/ball/ball000/ball000_c.dds", dds(3000)),
                entry("common/etc/pesdb/Ball.bin", ByteArray(64) { 3 }),
            ),
        )
        val zip = CustomPatch.export(patchDir, File(root, "share.zip"))
        assertTrue(zip.length() > 0)

        // Import into a fresh folder reproduces the component.
        val root2 = Files.createTempDirectory("custom-import").toFile()
        val patchDir2 = File(root2, "dlc/SYSTEM00000000").apply { mkdirs() }
        CustomPatch.importArchive(root2, patchDir2, zip, File(root2, "scratch"))
        val inner = CpkToc.sample(File(patchDir2, CustomPatch.NAME))!!
        assertEquals(2, inner.size)
        assertEquals(
            CustomPatch.NAME,
            DpFileListParser.parse(File(patchDir2, "DpFileList.bin").readBytes())
                .first().name,
        )

        // Undo restores the list from before the build.
        CustomPatch.undo(root, patchDir)
        assertTrue(
            File(patchDir, "DpFileList.bin").readBytes().contentEquals(oldDp),
        )
        assertTrue(!File(patchDir, CustomPatch.NAME).exists())
    }

    @Test
    fun thumbnailsLiftStoredImagesAndSkipCompressed() {
        val dir = Files.createTempDirectory("cpk-thumbs").toFile()
        val target = File(dir, "custom.cpk")
        val png = ByteArray(64) { index ->
            when (index) {
                0 -> 0x89.toByte()
                1 -> 'P'.code.toByte()
                else -> index.toByte()
            }
        }
        CpkWriter.write(
            listOf(
                entry("common/render/symbol/emblem/64.png", png),
                entry("common/render/model/ball/ball000/ball000_c.dds", dds(1024)),
                entry("common/render/model/ball/ball000/ball000_n.dds", dds(1024)),
            ),
            target,
        )
        val thumbs = CpkThumbnails.fromFile(target)
        assertEquals(2, thumbs.size)
        assertTrue(thumbs[0].path.endsWith("64.png"))
        assertTrue(thumbs[0].bytes.contentEquals(png))
        assertTrue(thumbs.none { it.path.contains("_n.dds") })
        assertEquals(thumbs.map { it.path }, CpkThumbnails.fromBytes(target.readBytes()).map { it.path })
    }

    @Test
    fun ddsDecoderReadsDxt1AndUncompressed() {
        fun header(width: Int, height: Int, fourCc: String): ByteArray {
            val bytes = ByteArray(128)
            "DDS ".toByteArray().copyInto(bytes)
            fun le32(at: Int, value: Int) {
                for (i in 0..3) bytes[at + i] = (value ushr (8 * i)).toByte()
            }
            le32(4, 124); le32(12, height); le32(16, width)
            le32(76, 32); le32(80, 0x4)
            fourCc.toByteArray().copyInto(bytes, 84)
            return bytes
        }
        // DXT1 4x4, both endpoints red, all indices 0.
        val block = byteArrayOf(
            0x00, 0xF8.toByte(), 0x00, 0xF8.toByte(), 0, 0, 0, 0,
        )
        val dxt = DdsDecoder.decode(header(4, 4, "DXT1") + block)!!
        assertEquals(4, dxt.width)
        assertEquals(0xFFFF0000.toInt(), dxt.argb[0])

        // Uncompressed BGRA 2x1.
        val raw = header(2, 1, "\u0000\u0000\u0000\u0000")
        fun le32(bytes: ByteArray, at: Int, value: Int) {
            for (i in 0..3) bytes[at + i] = (value ushr (8 * i)).toByte()
        }
        le32(raw, 80, 0x41); le32(raw, 88, 32)
        le32(raw, 92, 0x00FF0000); le32(raw, 96, 0x0000FF00)
        le32(raw, 100, 0x000000FF); le32(raw, 104, 0xFF000000.toInt())
        val bgra = byteArrayOf(0, 0, 0xFF.toByte(), 0xFF.toByte())
        val decoded = DdsDecoder.decode(raw + bgra + bgra)!!
        assertEquals(0xFFFF0000.toInt(), decoded.argb[0])
    }
}
