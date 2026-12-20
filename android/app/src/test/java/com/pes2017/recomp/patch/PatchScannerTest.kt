package com.pes2017.recomp.patch

import java.io.BufferedOutputStream
import java.io.ByteArrayInputStream
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.nio.ByteBuffer
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class PatchScannerTest {

    @Rule
    @JvmField
    val temp = TemporaryFolder()

    private val MIB = 1024L * 1024

    private val titleRoot = "content/0000000000000000/4A3007D3/00000001"

    @Test
    fun scansZipWithCpkDpFileListAndDedupedEdit() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            specs = listOf(SyntheticStfs.Spec("test.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val dpCon = SyntheticStfs.build(
            temp.newFile("dp-con"),
            specs = listOf(
                SyntheticStfs.Spec("DpFileList.bin", SyntheticStfs.dpFileList("test.cpk")),
            ),
        ).readBytes()
        val saveFile = SyntheticStfs.saveCon(temp.newFile("EDIT00000000"))
        val saveBytes = saveFile.readBytes()
        val tu = SyntheticStfs.build(
            temp.newFile("tu"),
            contentType = 0xB0000,
            specs = listOf(SyntheticStfs.Spec("default.xexp", ByteArray(16))),
        ).readBytes()
        val profile = SyntheticStfs.build(
            temp.newFile("profile"),
            layout = StfsLayout.SAVE,
            contentType = 0x10000,
            titleId = 0xFFFE07D1L,
            specs = listOf(SyntheticStfs.Spec("Account", ByteArray(16))),
        ).readBytes()
        val cache = SyntheticStfs.build(
            temp.newFile("cache"),
            layout = StfsLayout.SAVE,
            contentType = 0x40000,
            titleId = 0,
            specs = listOf(SyntheticStfs.Spec("CDIs.bin", ByteArray(16))),
        ).readBytes()

        val zip = zip(
            "$titleRoot/TEST.cpk" to cpkCon,
            "$titleRoot/DpFileList.bin" to dpCon,
            "$titleRoot/EDIT00000000" to saveBytes,
            "content/E000000000000000/4A3007D3/00000001/EDIT00000000" to saveBytes,
            "$titleRoot/000B0000/tu0000000E_00000000" to tu,
            "content/E000000000000000/FFFE07D1/00010000/E000000000000000" to profile,
            "content/FFFE07DF/00040000/ContentCache.pkg" to cache,
            "readme.txt" to "not a patch".toByteArray(),
        )
        val scratch = temp.newFolder("scratch")
        val plan = TestZipSource(zip, "Patch FL 2026.zip").use { source ->
            PatchScanner(scratch).scan(source, backupBytes = 1234)
        }

        assertEquals("Patch FL 2026", plan.name)
        assertEquals(1, plan.cpkCount)
        assertEquals(1, plan.cpkListedCount)
        assertEquals("test.cpk", plan.cpks[0].innerName)
        assertEquals(0xFF, plan.cpks[0].variant)
        assertEquals(100, plan.cpks[0].priority)
        assertTrue(plan.cpks[0].listed)
        assertEquals(1, plan.dpFileList!!.entries.size)
        assertEquals("test.cpk", plan.dpFileList!!.entries[0].name)

        assertEquals(1, plan.saves.size)
        val save = plan.saves[0]
        assertEquals(SaveSlot.EDIT, save.slot)
        assertEquals("EDIT00000000", save.targetName)
        assertEquals(sha256(saveBytes), save.outerSha256)
        assertEquals(96L, save.dataBinSize)
        assertEquals(14, save.payload.version)
        assertEquals(10_502, save.payload.players)
        assertEquals(401, save.payload.teams)
        assertEquals("Dados Editados", save.dataInfName)
        assertEquals(2, save.copies.size)
        assertTrue(save.sourcePath.contains("/0000000000000000/"))
        assertEquals(1, plan.duplicates.size)
        assertEquals(save.dataBinSha256, plan.duplicates[0].sha256)
        assertTrue(plan.duplicates[0].copyPaths.single().contains("E000"))

        assertEquals(4, plan.skipped.size)
        assertEquals(0x300L, plan.cpkBytes)
        assertEquals(96L, plan.dpFileListBytes)
        assertEquals(saveBytes.size.toLong(), plan.saveBytes)
        assertEquals(0x300L + 96L + saveBytes.size, plan.rawBytes)
        assertEquals(plan.rawBytes, plan.stagingBytes)
        assertEquals(zip.length(), plan.sourcePartsBytes)
        assertEquals(1234L, plan.backupBytes)
        assertEquals(zip.length() + plan.rawBytes + 1234L, plan.peakBytes)
        assertTrue(plan.warnings.any { it.contains("appears 2 times") })

        assertTrue(scratch.listFiles().orEmpty().isEmpty())
    }

    @Test
    fun lowerCaseContentAndBackslashPathsAreAccepted() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            specs = listOf(SyntheticStfs.Spec("test.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val dpCon = SyntheticStfs.build(
            temp.newFile("dp-con"),
            specs = listOf(
                SyntheticStfs.Spec("DpFileList.bin", SyntheticStfs.dpFileList("test.cpk")),
            ),
        ).readBytes()
        val zip = zip(
            "content\\0000000000000000\\4A3007D3\\00000001\\TEST.cpk" to cpkCon,
            "content\\0000000000000000\\4A3007D3\\00000001\\DpFileList.bin" to dpCon,
        )
        val plan = TestZipSource(zip).use { source ->
            PatchScanner(temp.newFolder("scratch2")).scan(source)
        }
        assertEquals(1, plan.cpkCount)
        assertEquals(1, plan.cpkListedCount)
    }

    @Test
    fun singleCpkWithoutListIsAccepted() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            specs = listOf(SyntheticStfs.Spec("test.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val zip = zip("$titleRoot/TEST.cpk" to cpkCon)
        val plan = TestZipSource(zip).use { PatchScanner(temp.newFolder()).scan(it) }
        assertEquals(1, plan.cpkCount)
        assertEquals(null, plan.dpFileList)
    }

    @Test
    fun missingListedCpkIsAWarning() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            specs = listOf(SyntheticStfs.Spec("listed.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val dpCon = SyntheticStfs.build(
            temp.newFile("dp-con"),
            specs = listOf(
                SyntheticStfs.Spec("DpFileList.bin", SyntheticStfs.dpFileList("missing.cpk")),
            ),
        ).readBytes()
        val zip = zip(
            "$titleRoot/LISTED.cpk" to cpkCon,
            "$titleRoot/DpFileList.bin" to dpCon,
        )
        val plan = TestZipSource(zip).use { PatchScanner(temp.newFolder()).scan(it) }
        assertEquals(1, plan.cpkCount)
        assertTrue(plan.warnings.any { it.contains("missing.cpk") })
    }

    @Test
    fun wrongTitleIsRejected() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            titleId = 0x5A3007D3L,
            specs = listOf(SyntheticStfs.Spec("test.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val zip = zip(
            "content/0000000000000000/5A3007D3/00000001/TEST.cpk" to cpkCon,
        )
        expectFailure(PatchScanFailure.WRONG_TITLE, zip)
    }

    @Test
    fun looseCpkWithoutAnyPackageIsAccepted() {
        val zip = zip("Patch CPK/TEST.cpk" to SyntheticStfs.cpkPayload(0x300))
        val plan = TestZipSource(zip).use { PatchScanner(temp.newFolder()).scan(it) }
        assertEquals(1, plan.cpkCount)
        assertTrue(plan.cpks[0].loose)
    }

    @Test
    fun patchShapedPackageUnderTheTitleTreeWithAnotherTitleFindsNothing() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con-other-title"),
            titleId = 0x5A3007D3L,
            specs = listOf(SyntheticStfs.Spec("test.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val zip = zip("$titleRoot/TEST.cpk" to cpkCon)
        expectFailure(PatchScanFailure.NO_DPFILELIST, zip)
    }

    @Test
    fun titleUpdateOnlySourceIsRejectedWithoutDpFileList() {
        val tu = SyntheticStfs.build(
            temp.newFile("tu-only"),
            contentType = 0xB0000,
            specs = listOf(SyntheticStfs.Spec("default.xexp", ByteArray(16))),
        ).readBytes()
        val zip = zip("$titleRoot/000B0000/tu0000000E_00000000" to tu)
        expectFailure(PatchScanFailure.NO_DPFILELIST, zip)
    }

    @Test
    fun unknownHeaderInsideTitleIsRejected() {
        val bytes = ByteArray(0x4000)
        "CON ".toByteArray(Charsets.ISO_8859_1).copyInto(bytes, 0)
        ByteBuffer.wrap(bytes).putInt(0x340, 0x1234)
        val zip = zip("$titleRoot/BAD.cpk" to bytes)
        expectFailure(PatchScanFailure.UNKNOWN_STFS_HEADER, zip)
    }

    @Test
    fun unsafeInnerNameIsRejected() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-con"),
            specs = listOf(SyntheticStfs.Spec("../evil.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val zip = zip("$titleRoot/EVIL.cpk" to cpkCon)
        expectFailure(PatchScanFailure.UNSAFE_NAME, zip)
    }

    @Test
    fun unlistedCpkIsReportedButKept() {
        val listed = SyntheticStfs.build(
            temp.newFile("listed"),
            specs = listOf(SyntheticStfs.Spec("listed.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val extra = SyntheticStfs.build(
            temp.newFile("extra"),
            specs = listOf(SyntheticStfs.Spec("extra.cpk", SyntheticStfs.cpkPayload(0x300))),
        ).readBytes()
        val dpCon = SyntheticStfs.build(
            temp.newFile("dp-con"),
            specs = listOf(
                SyntheticStfs.Spec("DpFileList.bin", SyntheticStfs.dpFileList("listed.cpk")),
            ),
        ).readBytes()
        val zip = zip(
            "$titleRoot/LISTED.cpk" to listed,
            "$titleRoot/EXTRA.cpk" to extra,
            "$titleRoot/DpFileList.bin" to dpCon,
        )
        val plan = TestZipSource(zip).use { source ->
            PatchScanner(temp.newFolder("scratch3")).scan(source)
        }
        assertEquals(2, plan.cpkCount)
        assertEquals(1, plan.cpkListedCount)
        assertEquals(0x300L * 2, plan.cpkBytes)
        assertTrue(plan.warnings.any { it.contains("extra.cpk") })
    }

    @Test
    fun scanReportsProgressAndHonoursCancel() {
        val cpkCon = SyntheticStfs.build(
            temp.newFile("cpk-progress"),
            specs = listOf(
                SyntheticStfs.Spec("test.cpk", SyntheticStfs.cpkPayload(0x300)),
            ),
        ).readBytes()
        val zip = zip(
            "readme.txt" to "not a patch".toByteArray(),
            "$titleRoot/TEST.cpk" to cpkCon,
        )
        val ticks = ArrayList<PatchScanProgress>()
        TestZipSource(zip).use { source ->
            PatchScanner(
                temp.newFolder("scratch-progress"),
                onProgress = { ticks.add(it) },
            ).scan(source)
        }
        assertTrue(ticks.isNotEmpty())
        assertEquals("readme.txt", ticks.first().entryName)
        // The skipped readme still counts as checked, so the next
        // entry's tick and the notification agree on the count.
        assertTrue(ticks.any { it.entryName == "TEST.cpk" && it.entriesDone == 1 })
        assertTrue(ticks.all { it.entryPercent in 0..100 })

        val control = PatchScanControl()
        control.cancel()
        try {
            TestZipSource(zip).use { source ->
                PatchScanner(
                    temp.newFolder("scratch-cancel"),
                    control = control,
                ).scan(source)
            }
            fail("cancelled scan must not produce a plan")
        } catch (e: PatchScanException) {
            assertEquals(PatchScanFailure.CANCELLED, e.failure)
        }
    }

    @Test
    fun oversizedEntryThatCannotFitIsSkippedForSmallerOnes() {
        // Archive order cannot change, so a component whose table
        // read cannot finish inside the naming budget must not burn
        // the whole budget and still come back unnamed: skip it and
        // name the smaller oversized component behind it instead.
        // The fake clock advances 1 ms per MiB read, so sizes below
        // read as milliseconds of deep-read time against a 1000 ms
        // budget.
        val clock = FakeClock()
        val source = FakeSource(
            clock,
            "seed.cpk" to 100L * MIB,
            "huge.cpk" to 2000L * MIB,
            "big.cpk" to 400L * MIB,
        )
        val plan = source.use {
            PatchScanner(
                temp.newFolder("scratch-oversized"),
                deepBudgetMs = 1000,
                nowMs = clock::now,
            ).scan(it)
        }
        val verdicts = plan.cpks.associate {
            it.innerName to it.verdict?.category
        }
        assertEquals(PatchContentCategory.KIT, verdicts["seed.cpk"])
        assertEquals(null, verdicts["huge.cpk"])
        assertEquals(PatchContentCategory.KIT, verdicts["big.cpk"])
        assertTrue(plan.warnings.any { it.contains("naming patch contents") })
    }

    @Test
    fun boundedEntryIsNamedAfterTheBudgetIsSpent() {
        // A bounded component is read through anyway when the
        // archive skips it, so naming it must not stop just because
        // an oversized component ahead of it spent the budget.
        val clock = FakeClock()
        val source = FakeSource(
            clock,
            "big.cpk" to 950L * MIB,
            "medium.cpk" to 150L * MIB,
        )
        val plan = source.use {
            PatchScanner(
                temp.newFolder("scratch-bounded"),
                deepBudgetMs = 1000,
                nowMs = clock::now,
            ).scan(it)
        }
        val verdicts = plan.cpks.associate {
            it.innerName to it.verdict?.category
        }
        assertEquals(PatchContentCategory.KIT, verdicts["big.cpk"])
        assertEquals(PatchContentCategory.KIT, verdicts["medium.cpk"])
    }

    @Test
    fun cheapEntriesAreNamedEvenWithNoDeepBudget() {
        // The budget bounds oversized read-throughs; a bounded entry
        // is named regardless, because skipping it in the archive
        // costs nearly as much as reading its table.
        val clock = FakeClock()
        val source = FakeSource(clock, "test.cpk" to 100L * MIB)
        val plan = source.use {
            PatchScanner(
                temp.newFolder("scratch-cheap"),
                deepBudgetMs = 1,
                nowMs = clock::now,
            ).scan(it)
        }
        assertEquals(1, plan.cpkCount)
        assertEquals(
            PatchContentCategory.KIT,
            plan.cpks[0].verdict?.category,
        )
    }

    @Test
    fun fastScanValidatesWithoutNamingContents() {
        val clock = FakeClock()
        val source = FakeSource(clock, "test.cpk" to 100L * MIB)
        val plan = source.use {
            PatchScanner(
                temp.newFolder("scratch-fast"),
                nameContents = false,
                nowMs = clock::now,
            ).scan(it)
        }
        assertEquals(1, plan.cpkCount)
        assertEquals(null, plan.cpks[0].verdict)
        assertTrue(plan.warnings.none { it.contains("naming patch contents") })
    }

    /** Advances 1 ms per MiB read: entry sizes double as read time. */
    private class FakeClock {
        private var ms = 1_000_000.0
        fun advance(bytes: Int) {
            ms += bytes / (1024.0 * 1024)
        }
        fun now(): Long = ms.toLong()
    }

    /**
     * Loose CPKs whose contents list sits at the end, like the real
     * packs: naming one means reading the entry through to its
     * table. The payload between header and table is generated
     * zeros, so a multi-gigabyte component costs no memory.
     */
    private inner class FakeSource(
        private val clock: FakeClock,
        vararg entries: Pair<String, Long>,
    ) : PatchSource {
        private val entries = entries.toList()
        override val label = "fake.rar"
        override val kind = PatchSourceKind.RAR
        override val sourceBytes = entries.sumOf { it.second }
        override val partCount = 1
        override fun close() = Unit

        override fun openSession(): PatchSourceSession {
            var index = -1
            return object : PatchSourceSession {
                override fun next(): PatchSourceEntry? {
                    index++
                    val entry = entries.getOrNull(index) ?: return null
                    return PatchSourceEntry(
                        path = "pack/${entry.first}",
                        size = entry.second,
                        isDirectory = false,
                    )
                }

                override fun open(): InputStream =
                    EndTocStream(clock, entries[index].second, endTocParts())

                override fun close() = Unit
            }
        }
    }

    /** Header packet (table offset patched to the end) + table packet. */
    private fun endTocParts(): Pair<ByteArray, ByteArray> {
        val built = temp.newFile("end-toc-${System.nanoTime()}.cpk")
        val payload = ByteArray(12345)
        "DDS ".toByteArray(Charsets.ISO_8859_1).copyInto(payload, 0)
        CpkWriter.write(
            listOf(
                CpkWriteEntry(
                    "common/render/model/uniform/team/kit.dds",
                    payload.size.toLong(),
                ) { ByteArrayInputStream(payload) },
            ),
            built,
        )
        val bytes = built.readBytes()
        val info = CpkToc.headerInfo(bytes)!!
        val header = bytes.copyOfRange(0, info.tocOffset.toInt())
        // The writer masks its @UTF tables; unmask the header table
        // so the stream can patch its table offset. The scanner
        // reads a plain table just as well.
        val tableSize = (0 until 4).fold(0) { acc, i ->
            acc or ((header[8 + i].toInt() and 0xFF) shl (8 * i))
        }
        var mask = 0x655F
        for (i in 0x10 until minOf(header.size, 0x10 + tableSize)) {
            header[i] = (header[i].toInt() xor (mask and 0xFF)).toByte()
            mask = (mask * 0x4115) and 0xFFFF
        }
        val toc = bytes.copyOfRange(
            info.tocOffset.toInt(),
            (info.tocOffset + info.tocSize).toInt(),
        )
        return header to toc
    }

    private class EndTocStream(
        private val clock: FakeClock,
        private val total: Long,
        parts: Pair<ByteArray, ByteArray>,
    ) : InputStream() {
        private val header: ByteArray
        private val toc: ByteArray = parts.second
        private var position = 0L

        init {
            header = parts.first.copyOf()
            // Point the header at the table's place at the end: the
            // one big-endian u64 holding the old table offset.
            val old = CpkToc.headerInfo(header)!!.tocOffset
            val at = indexOfU64(header, old)
            require(at >= 0) { "table offset not found in header" }
            writeU64(header, at, total - toc.size)
        }

        override fun read(): Int {
            val one = ByteArray(1)
            return if (read(one, 0, 1) < 0) -1 else one[0].toInt() and 0xFF
        }

        override fun read(buffer: ByteArray, offset: Int, length: Int): Int {
            if (position >= total) return -1
            val count = minOf(length.toLong(), total - position).toInt()
            buffer.fill(0, offset, offset + count)
            val tocAt = total - toc.size
            fun copy(from: ByteArray, fromAt: Long) {
                val start = maxOf(position, fromAt)
                val end = minOf(position + count, fromAt + from.size)
                if (start < end) {
                    from.copyInto(
                        buffer,
                        offset + (start - position).toInt(),
                        (start - fromAt).toInt(),
                        (end - fromAt).toInt(),
                    )
                }
            }
            copy(header, 0)
            copy(toc, tocAt)
            position += count
            clock.advance(count)
            return count
        }

        private fun indexOfU64(bytes: ByteArray, value: Long): Int {
            var found = -1
            for (i in 0..bytes.size - 8) {
                var read = 0L
                for (j in 0 until 8) {
                    read = (read shl 8) or (bytes[i + j].toLong() and 0xFF)
                }
                if (read == value) {
                    require(found < 0) { "table offset is not unique" }
                    found = i
                }
            }
            return found
        }

        private fun writeU64(bytes: ByteArray, at: Int, value: Long) {
            for (j in 0 until 8) {
                bytes[at + j] = (value ushr (8 * (7 - j))).toByte()
            }
        }
    }

    private fun expectFailure(failure: PatchScanFailure, zip: File) {
        try {
            TestZipSource(zip).use { source ->
                PatchScanner(temp.newFolder()).scan(source)
            }
            fail("expected $failure")
        } catch (e: PatchScanException) {
            assertEquals(failure, e.failure)
        }
    }

    private fun zip(vararg entries: Pair<String, ByteArray>): File {
        val file = temp.newFile("patch-${System.nanoTime()}.zip")
        ZipOutputStream(BufferedOutputStream(FileOutputStream(file))).use { out ->
            entries.forEach { (name, bytes) ->
                out.putNextEntry(ZipEntry(name))
                out.write(bytes)
                out.closeEntry()
            }
        }
        return file
    }

    private fun sha256(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).toHex()
}
