package com.pes2017.recomp.patch

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

/**
 * Numbered patch CPKs (`01-ELITTEE_SOOCCER.cpk`) are named by their inner
 * files: the table of contents sampled from the head bytes, weighed by
 * [PatchContents.classifyPaths]. The synthetic CPKs here carry a masked
 * @UTF header and TOC exactly like CRI's, so the parser is exercised the
 * way real packs exercise it.
 */
class CpkTocTest {

    @Rule
    @JvmField
    val temp = TemporaryFolder()

    @Test
    fun numberedCpkIsNamedByItsInnerFiles() {
        val cpk = syntheticCpk(
            "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
            "common/menu/mode/myClubMainMenu_tex/bg.bin" to 800_000L,
            "common/menu/system/loadingBg.bin" to 100_000L,
        )
        val files = CpkToc.sample(cpk)
        assertEquals(3, files?.size)
        val verdict = PatchContents.classifyPaths(files!!)
        assertEquals(PatchContentCategory.MENU, verdict?.category)
        assertEquals(100, verdict?.presentationPercent)
    }

    @Test
    fun kitStadiumFaceAndHudPathsClassify() {
        fun categoryOf(path: String) =
            PatchContents.classifyPaths(listOf(CpkInnerFile(path, 1000)))?.category
        assertEquals(
            PatchContentCategory.KIT,
            categoryOf("common/character0/model/character/uniform/team/1/1_DEF_1st.bin"),
        )
        assertEquals(
            PatchContentCategory.LOGO,
            categoryOf("common/character0/model/character/uniform/badge/badge01.dds"),
        )
        assertEquals(
            PatchContentCategory.FACE,
            categoryOf("common/character0/model/character/face/real/100117.cpk"),
        )
        assertEquals(
            PatchContentCategory.STADIUM,
            categoryOf("common/bg/model/bg/staff/common/motion/x.gani"),
        )
        assertEquals(
            PatchContentCategory.TURF_ADBOARD,
            categoryOf("common/bg/model/bg/ad/ad_df.xml"),
        )
        assertEquals(
            PatchContentCategory.HUD,
            categoryOf("common/render/model/game2d/d2_card/d2_card.dds"),
        )
        assertEquals(
            PatchContentCategory.INTRO,
            categoryOf("movie/opening.usm"),
        )
        assertEquals(
            PatchContentCategory.LOADING,
            categoryOf("common/menu/system/systemBgLoading_tex/bg.bin"),
        )
        assertEquals(
            PatchContentCategory.MUSIC,
            categoryOf("common/sound/menu/acb/BGM.acb"),
        )
        assertEquals(
            PatchContentCategory.LANGUAGE,
            categoryOf("common/string/sys_eng.str"),
        )
        assertEquals(
            PatchContentCategory.BALL_BOOTS,
            categoryOf("common/character0/model/character/boots/k0051/boots.model"),
        )
        assertEquals(
            PatchContentCategory.DATABASE,
            categoryOf("common/etc/pesdb/Team.bin"),
        )
        // A path that names nothing stays unknown, never guessed.
        assertEquals(
            PatchContentCategory.OTHER,
            categoryOf("common/demo/anime/FoxAnim/x.gani"),
        )
    }

    @Test
    fun mixedPackReportsItsComposition() {
        val verdict = PatchContents.classifyPaths(
            listOf(
                CpkInnerFile("common/menu/general/a.bin", 500),
                CpkInnerFile("common/character0/model/character/uniform/team/b.bin", 500),
            ),
        )
        assertEquals(PatchContentCategory.MIXED, verdict?.category)
        assertEquals(50, verdict?.presentationPercent)
        // Mostly presentation: the keep-stock choice turns it off.
        assertTrue(
            PatchContents.keepStockOff(PatchContentCategory.MIXED, verdict),
        )
        // A little menu art in a kit pack stays on.
        val kitPack = PatchContents.classifyPaths(
            listOf(
                CpkInnerFile("common/character0/model/character/uniform/team/b.bin", 900),
                CpkInnerFile("common/menu/general/a.bin", 100),
            ),
        )
        assertEquals(PatchContentCategory.KIT, kitPack?.category)
        assertTrue(!PatchContents.keepStockOff(PatchContentCategory.KIT, kitPack))
    }

    @Test
    fun truncatedOrForeignHeadSamplesNothing() {
        val cpk = syntheticCpk("common/menu/general/a.bin" to 1000L)
        // Header only: the TOC sits past the sample.
        assertNull(CpkToc.sample(cpk.copyOf(0x800)))
        assertTrue((CpkToc.tocEnd(cpk.copyOf(0x800)) ?: 0) > 0x800)
        assertNull(CpkToc.sample(ByteArray(4096)))
        assertNull(CpkToc.sample("CPK ".toByteArray() + ByteArray(4096)))
    }

    @Test
    fun scannerNamesNumberedLooseCpkFromContents() {
        val source = temp.newFolder("source")
        File(source, "01-ELITTEE_SOOCCER.cpk").writeBytes(
            syntheticCpk(
                "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
                "common/menu/system/loadingBg.bin" to 100_000L,
            ),
        )
        File(source, "02-ELITTEE_SOOCCER.cpk").writeBytes(
            syntheticCpk(
                "common/character0/model/character/uniform/team/1/kit.bin" to 900_000L,
            ),
        )
        File(source, "DpFileList.bin").writeBytes(
            SyntheticStfs.dpFileList(
                "01-ELITTEE_SOOCCER.cpk", "02-ELITTEE_SOOCCER.cpk",
            ),
        )
        val plan = FolderSource(source).use { scanned ->
            PatchScanner(temp.newFolder("scratch")).scan(scanned)
        }
        val items = PatchContents.items(plan).associateBy { it.name }
        assertEquals(
            PatchContentCategory.MENU,
            items.getValue("01-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.KIT,
            items.getValue("02-ELITTEE_SOOCCER.cpk").category,
        )
    }

    /**
     * The ELITTEE shape: numbered CPKs inside CONs inside an archive.
     * The scanner only holds a 128 KB prefix of each CON, and the inner
     * CPK data starts part-way through it, so a sample request for the
     * whole prefix can never be satisfied — the TOC must be read from
     * what the prefix holds, reading the entry on (bounded) when the
     * table itself runs past the prefix. Neither CPK is extracted.
     */
    @Test
    fun scannerNamesNumberedCpkInsideConInArchive() {
        val root = "content/0000000000000000/4A3007D3/00000002"
        fun con(name: String, cpk: ByteArray): ByteArray = SyntheticStfs.build(
            temp.newFile("con-$name"),
            specs = listOf(SyntheticStfs.Spec(name, cpk)),
        ).readBytes()
        // Small TOC, payload far past the scanned prefix.
        val menu = syntheticCpk(
            "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
            "common/menu/system/loadingBg.bin" to 100_000L,
        ) + ByteArray(300_000)
        val kit = syntheticCpk(
            "common/character0/model/character/uniform/team/1/kit.bin" to 900_000L,
        ) + ByteArray(300_000)
        // A TOC too large for the prefix: thousands of inner files.
        val stadiumFiles = Array(3_000) {
            "common/bg/model/bg/staff/common/motion/staff$it.gani" to 1_000L
        }
        val stadium = syntheticCpk(*stadiumFiles) + ByteArray(64_000)
        val zip = File(temp.root, "content.zip")
        ZipOutputStream(FileOutputStream(zip)).use { out ->
            fun entry(path: String, bytes: ByteArray) {
                out.putNextEntry(ZipEntry(path))
                out.write(bytes)
                out.closeEntry()
            }
            entry(
                "$root/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
                con("01-ELITTEE_SOOCCER.cpk", menu),
            )
            entry(
                "$root/BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
                con("02-ELITTEE_SOOCCER.cpk", kit),
            )
            entry(
                "$root/CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC",
                con("03-ELITTEE_SOOCCER.cpk", stadium),
            )
            // Two components in one CON: the second starts past the
            // prefix, so even its header must be read on to.
            val pair = SyntheticStfs.build(
                temp.newFile("con-pair"),
                specs = listOf(
                    SyntheticStfs.Spec("04-ELITTEE_SOOCCER.cpk", kit),
                    SyntheticStfs.Spec("05-ELITTEE_SOOCCER.cpk", menu),
                ),
            ).readBytes()
            entry("$root/DDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDD", pair)
            entry(
                "DpFileList.bin",
                SyntheticStfs.dpFileList(
                    "01-ELITTEE_SOOCCER.cpk",
                    "02-ELITTEE_SOOCCER.cpk",
                    "03-ELITTEE_SOOCCER.cpk",
                    "04-ELITTEE_SOOCCER.cpk",
                    "05-ELITTEE_SOOCCER.cpk",
                ),
            )
        }
        val plan = TestZipSource(zip, "content.zip").use { scanned ->
            PatchScanner(temp.newFolder("scratch")).scan(scanned)
        }
        val items = PatchContents.items(plan).associateBy { it.name }
        assertEquals(
            PatchContentCategory.MENU,
            items.getValue("01-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.KIT,
            items.getValue("02-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.STADIUM,
            items.getValue("03-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.KIT,
            items.getValue("04-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.MENU,
            items.getValue("05-ELITTEE_SOOCCER.cpk").category,
        )
    }

    /**
     * The shapes the ELITTEE scan actually hit: a chained (not
     * consecutive) CON whose TOC runs past the prefix, a TOC larger
     * than the old 4 MB sample bound, and a component that only starts
     * several MB into its CON. All three must still be named.
     */
    @Test
    fun scannerNamesChainedHugeTocAndOffsetComponents() {
        val root = "content/0000000000000000/4A3007D3/00000002"
        val faceFiles = Array(3_000) {
            "common/character0/model/character/face/real/$it/face.fmdl" to 1_000L
        }
        val chained = SyntheticStfs.build(
            temp.newFile("con-chained"),
            specs = listOf(
                SyntheticStfs.Spec(
                    "06-ELITTEE_SOOCCER.cpk",
                    syntheticCpk(*faceFiles) + ByteArray(64_000),
                    consecutive = false,
                ),
            ),
        ).readBytes()
        val hugeFiles = Array(90_000) {
            "common/character0/model/character/uniform/team/$it/kit.bin" to 1_000L
        }
        val huge = SyntheticStfs.build(
            temp.newFile("con-huge"),
            specs = listOf(
                SyntheticStfs.Spec(
                    "07-ELITTEE_SOOCCER.cpk",
                    syntheticCpk(*hugeFiles),
                    consecutive = false,
                ),
            ),
        ).readBytes()
        val menu = syntheticCpk(
            "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
        )
        val offsetPair = SyntheticStfs.build(
            temp.newFile("con-offset"),
            specs = listOf(
                SyntheticStfs.Spec(
                    "08-ELITTEE_SOOCCER.cpk",
                    syntheticCpk(
                        "common/bg/model/bg/stadium/st001/bg.bin" to 900_000L,
                    ) + ByteArray(5_000_000),
                    consecutive = false,
                ),
                SyntheticStfs.Spec(
                    "09-ELITTEE_SOOCCER.cpk",
                    menu,
                    consecutive = false,
                ),
            ),
        ).readBytes()
        val zip = File(temp.root, "content.zip")
        ZipOutputStream(FileOutputStream(zip)).use { out ->
            fun entry(path: String, bytes: ByteArray) {
                out.putNextEntry(ZipEntry(path))
                out.write(bytes)
                out.closeEntry()
            }
            entry("$root/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", chained)
            entry("$root/BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB", huge)
            entry("$root/CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC", offsetPair)
            entry(
                "DpFileList.bin",
                SyntheticStfs.dpFileList(
                    "06-ELITTEE_SOOCCER.cpk",
                    "07-ELITTEE_SOOCCER.cpk",
                    "08-ELITTEE_SOOCCER.cpk",
                    "09-ELITTEE_SOOCCER.cpk",
                ),
            )
        }
        val plan = TestZipSource(zip, "content.zip").use { scanned ->
            PatchScanner(temp.newFolder("scratch")).scan(scanned)
        }
        val items = PatchContents.items(plan).associateBy { it.name }
        assertEquals(
            PatchContentCategory.FACE,
            items.getValue("06-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.KIT,
            items.getValue("07-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.MENU,
            items.getValue("09-ELITTEE_SOOCCER.cpk").category,
        )
    }

    @Test
    fun tocAtEndIsLocatedByOffsetAndReadBySeeking() {
        val cpk = syntheticCpk(
            "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
            tocAtEnd = true,
        )
        val head = cpk.copyOf(0x8000)
        val (offset, size) = CpkToc.tocLocation(head)!!
        // The table is small; only its offset is large. Reporting the
        // end as the table size was the absurd-gigabytes diagnostic.
        assertTrue(offset > 16L * 1024 * 1024)
        assertTrue(size < 64 * 1024)
        assertNull(CpkToc.sample(head))
        val file = temp.newFile("31-ELITTEE_SOOCCER.cpk")
        file.writeBytes(cpk)
        val files = CpkToc.sample(file)
        assertEquals(1, files?.size)
        assertEquals(
            PatchContentCategory.MENU,
            PatchContents.classifyPaths(files!!)?.category,
        )
    }

    /**
     * A contents list written last is unreachable from the head of a
     * sequential archive entry, but a bounded entry can be read
     * through to the tail window the table sits in — in a CON and
     * loose alike. That names most numbered components before
     * install; only the multi-gigabyte ones wait for the installed
     * screen's seek.
     */
    @Test
    fun scannerNamesTocAtEndComponentsFromTheTail() {
        val root = "content/0000000000000000/4A3007D3/00000002"
        val menu = syntheticCpk(
            "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
            tocAtEnd = true,
        )
        val kit = syntheticCpk(
            "common/character0/model/character/uniform/team/1/kit.bin" to 900_000L,
            tocAtEnd = true,
        )
        val con = SyntheticStfs.build(
            temp.newFile("con-tail"),
            specs = listOf(SyntheticStfs.Spec("31-ELITTEE_SOOCCER.cpk", menu)),
        ).readBytes()
        val zip = File(temp.root, "content.zip")
        ZipOutputStream(FileOutputStream(zip)).use { out ->
            fun entry(path: String, bytes: ByteArray) {
                out.putNextEntry(ZipEntry(path))
                out.write(bytes)
                out.closeEntry()
            }
            entry("$root/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", con)
            entry("35-ELITTEE_SOOCCER.cpk", kit)
            entry(
                "DpFileList.bin",
                SyntheticStfs.dpFileList(
                    "31-ELITTEE_SOOCCER.cpk", "35-ELITTEE_SOOCCER.cpk",
                ),
            )
        }
        val plan = TestZipSource(zip, "content.zip").use { scanned ->
            PatchScanner(temp.newFolder("scratch")).scan(scanned)
        }
        val items = PatchContents.items(plan).associateBy { it.name }
        assertEquals(
            PatchContentCategory.MENU,
            items.getValue("31-ELITTEE_SOOCCER.cpk").category,
        )
        assertEquals(
            PatchContentCategory.KIT,
            items.getValue("35-ELITTEE_SOOCCER.cpk").category,
        )
    }

    /**
     * The beta-910 shape: a small component whose contents list sits
     * at its end, inside a chained CON in an archive. The old tail
     * capture required consecutive blocks and a single inner file, so
     * these stayed unknown; reading through the block chain names
     * them, and a second inner file does not block it.
     */
    @Test
    fun scannerNamesChainedTocAtEndComponentInArchive() {
        val root = "content/0000000000000000/4A3007D3/00000002"
        val menu = syntheticCpk(
            "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
            tocAtEnd = true,
        )
        val blocks = (menu.size + 0xFFF) / 0x1000
        // Fragmented allocation: the chain jumps around the package,
        // so the component's tail is nowhere near the entry's tail.
        val chain = (0 until blocks).shuffled(kotlin.random.Random(7))
            .map { it + 1 }
        val chained = SyntheticStfs.build(
            temp.newFile("con-chained-tail"),
            specs = listOf(
                SyntheticStfs.Spec(
                    "35-ELITTEE_SOOCCER.cpk", menu,
                    consecutive = false,
                    chain = chain,
                ),
                SyntheticStfs.Spec("readme.bin", ByteArray(128)),
            ),
        ).readBytes()
        val zip = File(temp.root, "content.zip")
        ZipOutputStream(FileOutputStream(zip)).use { out ->
            fun entry(path: String, bytes: ByteArray) {
                out.putNextEntry(ZipEntry(path))
                out.write(bytes)
                out.closeEntry()
            }
            entry("$root/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", chained)
            entry(
                "DpFileList.bin",
                SyntheticStfs.dpFileList("35-ELITTEE_SOOCCER.cpk"),
            )
        }
        val plan = TestZipSource(zip, "content.zip").use { scanned ->
            PatchScanner(temp.newFolder("scratch")).scan(scanned)
        }
        val items = PatchContents.items(plan).associateBy { it.name }
        assertEquals(
            PatchContentCategory.MENU,
            items.getValue("35-ELITTEE_SOOCCER.cpk").category,
        )
        // Category diagnostics are log lines, not summary warnings.
        assertTrue(plan.warnings.none { "category unknown" in it })
    }

    @Test
    fun unalignedAndZeroRowLengthTablesParse() {
        val cpk = syntheticCpk(
            "common/character0/model/character/uniform/team/1/kit.bin" to 900_000L,
        )
        // The TOC packet at an unaligned offset in junk bytes.
        val tocAt = 2048
        val packet = cpk.copyOfRange(tocAt, cpk.size)
        val junk = ByteArray(37) + packet
        val found = CpkToc.searchPacket(junk, "TOC ")
        assertEquals(
            PatchContentCategory.KIT,
            PatchContents.classifyPaths(found!!)?.category,
        )
        // A builder that leaves the @UTF row length zero: the column
        // widths still say how wide a row is. Row length sits at
        // packet header 16 + table header 26, under the mask.
        val zeroed = packet.copyOf()
        val table = mask(zeroed.copyOfRange(16, zeroed.size))
        table[26] = 0
        table[27] = 0
        mask(table).copyInto(zeroed, 16)
        val rows = CpkToc.parseTocPacket(zeroed)
        assertEquals(
            PatchContentCategory.KIT,
            PatchContents.classifyPaths(rows!!)?.category,
        )
    }

    @Test
    fun stockDtCodesNameTheirReplacement() {
        assertEquals(
            PatchContentCategory.KIT,
            PatchContents.categorize("dt34_x36.cpk"),
        )
        assertEquals(
            PatchContentCategory.MENU,
            PatchContents.categorize("dt11_x36.cpk"),
        )
        assertEquals(
            PatchContentCategory.LANGUAGE,
            PatchContents.categorize("dt20_eng_x36.cpk"),
        )
        // dt15's render tree spans categories; it stays unnamed.
        assertEquals(
            PatchContentCategory.OTHER,
            PatchContents.categorize("dt15_x36.cpk"),
        )
    }

    @Test
    fun etocDirectoryRowsNameThePack() {
        val table = utfTable(
            listOf(Triple("LocalDir", 0xA, 0x50)),
            listOf(
                listOf<Any>("common/character0/model/character/uniform/team/1"),
                listOf<Any>("common/character0/model/character/uniform/team/2"),
                listOf<Any>("common/menu/general"),
            ),
        )
        val files = CpkToc.parseEtoc(packet("ETOC", table))
        assertEquals(
            PatchContentCategory.KIT,
            PatchContents.classifyPaths(files!!)?.category,
        )
    }

    @Test
    fun bareEmblemPngSizesAreLogos() {
        val verdict = PatchContents.classifyPaths(
            listOf(
                CpkInnerFile("64.png", 69_000),
                CpkInnerFile("32.png", 31_000),
            ),
        )
        assertEquals(PatchContentCategory.LOGO, verdict?.category)
    }

    @Test
    fun installedContentsSampleAndCacheTheVerdict() {
        val dir = temp.newFolder("patch")
        File(dir, "01-ELITTEE_SOOCCER.cpk").writeBytes(
            syntheticCpk(
                "common/menu/general/topModeSelect_tex/tile.bin" to 900_000L,
                "common/menu/system/loadingBg.bin" to 100_000L,
            ),
        )
        File(dir, "DpFileList.bin").writeBytes(
            SyntheticStfs.dpFileList("01-ELITTEE_SOOCCER.cpk"),
        )
        val items = InstalledPatchContents.read(dir, null)!!
        assertEquals(PatchContentCategory.MENU, items.single().category)

        // Applying writes the verdict into the record; the next read is
        // served from that cache while the size matches.
        val applied = InstalledPatchContents.apply(
            dir, setOf("01-ELITTEE_SOOCCER.cpk"), null,
        )
        assertTrue(applied.record.contains("MENU:"))
        val cached = InstalledPatchContents.read(dir, applied.record)!!
        assertEquals(PatchContentCategory.MENU, cached.single().category)

        // A same-name file of another size is not the cached component:
        // it is sampled fresh and named by its new contents.
        File(dir, "01-ELITTEE_SOOCCER.cpk").writeBytes(
            syntheticCpk(
                "common/bg/model/bg/staff/common/motion/x.gani" to 900_000L,
                "common/bg/model/bg/cheer/texture/y.dds" to 900_000L,
            ),
        )
        val fresh = InstalledPatchContents.read(dir, applied.record)!!
        assertEquals(PatchContentCategory.STADIUM, fresh.single().category)
    }

    // ---- a synthetic CRI CPK: header packet, TOC packet, padding -------

    private fun syntheticCpk(
        vararg files: Pair<String, Long>,
        tocAtEnd: Boolean = false,
    ): ByteArray {
        val tocRows = files.map { (path, size) ->
            listOf<Any>(
                path.substringBeforeLast('/', ""),
                path.substringAfterLast('/'),
                size,
                size,
            )
        }
        val tocTable = utfTable(
            listOf(
                Triple("DirName", 0xA, 0x50),
                Triple("FileName", 0xA, 0x50),
                Triple("FileSize", 4, 0x50),
                Triple("ExtractSize", 4, 0x50),
            ),
            tocRows,
        )
        val tocPacket = packet("TOC ", tocTable)
        // Community builders write the contents list last, after the
        // content: the offset lands near the end of the pack while the
        // table itself stays small.
        val tocOffset = if (tocAtEnd) 20_000_000L else 2048L
        val headerTable = utfTable(
            listOf(
                Triple("TocOffset", 6, 0x50),
                Triple("TocSize", 6, 0x50),
                Triple("ContentOffset", 6, 0x50),
                Triple("Files", 4, 0x50),
            ),
            listOf(
                listOf<Any>(
                    tocOffset,
                    tocPacket.size.toLong(),
                    tocOffset + tocPacket.size,
                    files.size.toLong(),
                ),
            ),
        )
        val headerPacket = packet("CPK ", headerTable)
        val out = ByteArrayOutputStream()
        out.write(headerPacket)
        out.write(ByteArray((tocOffset - headerPacket.size).toInt()))
        out.write(tocPacket)
        out.write(ByteArray(4096))
        return out.toByteArray()
    }

    /** A CRI packet: magic, twelve bytes, then the masked @UTF table. */
    private fun packet(magic: String, table: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        out.write(magic.toByteArray(Charsets.ISO_8859_1))
        out.write(ByteArray(12))
        out.write(mask(table))
        return out.toByteArray()
    }

    private fun mask(data: ByteArray): ByteArray {
        val out = data.copyOf()
        var m = 0x655F
        for (i in out.indices) {
            out[i] = (out[i].toInt() xor (m and 0xFF)).toByte()
            m = (m * 0x4115) and 0xFFFF
        }
        return out
    }

    /** One @UTF table, big-endian, per-row storage only. */
    private fun utfTable(
        columns: List<Triple<String, Int, Int>>,
        rows: List<List<Any>>,
    ): ByteArray {
        val strings = ByteArrayOutputStream()
        strings.write(0)
        val stringOffsets = HashMap<String, Int>()
        fun stringOffset(value: String): Int = stringOffsets.getOrPut(value) {
            val offset = strings.size()
            strings.write(value.toByteArray(Charsets.UTF_8))
            strings.write(0)
            offset
        }
        columns.forEach { stringOffset(it.first) }
        rows.forEach { row ->
            row.forEach { if (it is String) stringOffset(it) }
        }
        val rowLength = columns.fold(0) { sum, column ->
            sum + if (column.second == 6) 8 else 4
        }
        val columnsBytes = ByteArrayOutputStream()
        columns.forEach { (name, type, store) ->
            columnsBytes.write(store or type)
            writeBe32(columnsBytes, stringOffset(name).toLong())
        }
        val rowsBytes = ByteArrayOutputStream()
        rows.forEach { row ->
            row.forEachIndexed { index, value ->
                when (columns[index].second) {
                    6 -> writeBe64(rowsBytes, value as Long)
                    0xA -> writeBe32(rowsBytes, stringOffset(value as String).toLong())
                    else -> writeBe32(rowsBytes, value as Long)
                }
            }
        }
        val headerSize = 24
        val rowsOff = headerSize + columnsBytes.size()
        val strOff = rowsOff + rowsBytes.size()
        val size = strOff + strings.size()
        val out = ByteArrayOutputStream()
        out.write("@UTF".toByteArray(Charsets.ISO_8859_1))
        writeBe32(out, size.toLong())
        out.write(0) // unknown
        out.write(0) // encoding
        writeBe16(out, rowsOff)
        writeBe32(out, strOff.toLong())
        writeBe32(out, size.toLong()) // data offset: no blobs
        writeBe32(out, 0) // table name: the empty string
        writeBe16(out, columns.size)
        writeBe16(out, rowLength)
        writeBe32(out, rows.size.toLong())
        out.write(columnsBytes.toByteArray())
        out.write(rowsBytes.toByteArray())
        out.write(strings.toByteArray())
        return out.toByteArray()
    }

    private fun writeBe16(out: ByteArrayOutputStream, value: Int) {
        out.write((value ushr 8) and 0xFF)
        out.write(value and 0xFF)
    }

    private fun writeBe32(out: ByteArrayOutputStream, value: Long) {
        for (shift in 24 downTo 0 step 8) {
            out.write(((value ushr shift) and 0xFF).toInt())
        }
    }

    private fun writeBe64(out: ByteArrayOutputStream, value: Long) {
        for (shift in 56 downTo 0 step 8) {
            out.write(((value ushr shift) and 0xFF).toInt())
        }
    }
}
