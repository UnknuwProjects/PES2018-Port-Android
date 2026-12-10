package com.pes2017.recomp.patch

import java.io.BufferedOutputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.security.DigestOutputStream
import java.security.MessageDigest
import java.util.Locale
import java.util.UUID

/**
 * Reads a patch source and produces a [PatchPlan].
 *
 * Only the first 0x20000 bytes of each CON are parsed, extended by a
 * bounded read of the entry when a CPK's table of contents runs past
 * them. A CPK's 1.5 GB payload is never extracted for scanning; a save
 * (about 5 MB) is read in full because its outer SHA-256 is what
 * identifies duplicate copies, and its data.bin is
 * verified block by block to report a hash the installer can trust.
 *
 * The scanner is JVM-testable: it only knows [PatchSource] and [StfsPackage],
 * not Android or libarchive.
 */
/**
 * Lets the caller stop a scan that is reading a multi-gigabyte
 * archive through just to name patch contents. Checked between
 * entries and inside every long read, so cancel lands promptly
 * instead of after the current entry finishes decompressing.
 */
class PatchScanControl {
    @Volatile
    var cancelled: Boolean = false
        private set

    fun cancel() {
        cancelled = true
    }
}

/**
 * One progress tick: the entry being read, how far through it the
 * scan is, and the running totals. An archive's uncompressed total
 * is not known until its last entry, so the percent is per entry;
 * [entriesDone] and [bytesRead] carry the overall sense of motion.
 */
data class PatchScanProgress(
    val entryName: String,
    val entryPercent: Int,
    val entriesDone: Int,
    val bytesRead: Long,
)

class PatchScanner(
    private val scratchDir: File,
    private val onProgress: ((PatchScanProgress) -> Unit)? = null,
    private val control: PatchScanControl? = null,
    private val deepBudgetMs: Long = DEEP_BUDGET_MS,
    /**
     * False for the fast install: validation still parses every package,
     * save and list, but no entry is read through just to name its category.
     */
    private val nameContents: Boolean = true,
    private val nowMs: () -> Long = System::currentTimeMillis,
) {

    private var entriesDone = 0
    private var bytesRead = 0L
    private var deepSpentMs = 0L
    private var deepStartedAtMs = -1L
    private var deepCharged = false
    private var deepBytesAtStart = 0L
    private var deepRateBytesPerMs = 0L
    private var budgetWarned = false
    private var activeWarnings: MutableList<String>? = null

    private fun checkCancelled() {
        if (control?.cancelled == true) {
            throw PatchScanException(
                PatchScanFailure.CANCELLED,
                "scan cancelled",
            )
        }
    }

    /**
     * Reading an entry through to its end just to name its contents
     * (streamed capture, tail window, verdict spool) shares one
     * time budget for the whole scan. Only time actually spent in
     * those deep reads counts: beta-929c8b5 charged the budget from
     * the first deep read onward, so head sampling and a pause all
     * ate it, and the scan stopped naming at 16 of 36 where
     * beta-836d038 named 34. The budget itself is generous (ten
     * minutes of deep reading): naming the contents is worth a
     * longer scan, and the progress bar with its cancel button is
     * what bounds it for the player.
     * Admission is cost-aware too — the archive streams in its own
     * order and cannot be reordered, so a multi-gigabyte entry that
     * cannot finish inside what is left is skipped to preserve the
     * budget for the smaller entries behind it, instead of burning
     * the whole budget and still coming back unnamed when the read
     * is cut off at the cap. A bounded entry is always named and
     * never charged: the archive decompresses it to skip it either
     * way, so reading its table costs little extra, and charging
     * that unavoidable work is what left a dozen components unnamed
     * in beta-3b87a0a. Its read still measures the rate the
     * oversized estimates use. On a slow phone the budget stops
     * the oversized naming, not the scan — the remaining
     * components stay honestly unnamed until installed, where
     * seeking names them without decompressing anything.
     */
    private fun deepElapsedMs(): Long =
        deepSpentMs + if (deepStartedAtMs >= 0L && deepCharged) {
            nowMs() - deepStartedAtMs
        } else {
            0L
        }

    private fun beginDeep(charge: Boolean) {
        if (deepStartedAtMs < 0L) {
            deepStartedAtMs = nowMs()
            deepBytesAtStart = bytesRead
            deepCharged = charge
        }
    }

    private fun endDeep() {
        if (deepStartedAtMs < 0L) return
        val elapsed = nowMs() - deepStartedAtMs
        if (deepCharged) deepSpentMs += elapsed
        val bytes = bytesRead - deepBytesAtStart
        if (elapsed > 0L && bytes > 1024L * 1024L) {
            deepRateBytesPerMs = bytes / elapsed
        }
        deepStartedAtMs = -1L
        deepCharged = false
    }

    private fun warnBudget() {
        if (budgetWarned) return
        budgetWarned = true
        activeWarnings?.add(
            "naming patch contents stopped after " +
                "${deepBudgetMs / 1000}s to keep the scan bounded; " +
                "components still unnamed are named after install",
        )
    }

    private fun deepAllowed(entrySize: Long = 0L): Boolean {
        checkCancelled()
        if (!nameContents) return false
        // Bounded entries are always named; see the budget note.
        if (entrySize in 1..MAX_TAIL_CAPTURE_ENTRY) return true
        if (deepBudgetMs <= 0L) {
            warnBudget()
            return false
        }
        val remaining = deepBudgetMs - deepElapsedMs()
        if (remaining <= 0L) {
            warnBudget()
            return false
        }
        if (deepRateBytesPerMs > 0L) {
            // A quarter of grace: finishing a little over budget
            // still names the component, cutting it off names
            // nothing and spends the time anyway.
            val estimatedMs = entrySize / deepRateBytesPerMs
            if (estimatedMs > remaining + remaining / 4) {
                warnBudget()
                return false
            }
        }
        return true
    }

    private fun deepContinue(): Boolean =
        control?.cancelled != true &&
            deepElapsedMs() < deepBudgetMs + deepBudgetMs / 4

    /** Counts bytes as they pass and reports throttled progress. */
    private inner class CountingStream(
        private val inner: InputStream,
        private val entry: PatchSourceEntry,
    ) : InputStream() {
        private var entryBytes = 0L
        private var lastReported = 0L

        private fun counted(read: Int): Int {
            if (read > 0) {
                entryBytes += read
                bytesRead += read
                if (entryBytes - lastReported >= PROGRESS_STEP_BYTES) {
                    lastReported = entryBytes
                    report(entry, entryBytes)
                }
            }
            return read
        }

        override fun read(): Int {
            val value = inner.read()
            if (value >= 0) counted(1)
            return value
        }

        override fun read(buffer: ByteArray): Int =
            counted(inner.read(buffer))

        override fun read(buffer: ByteArray, offset: Int, length: Int): Int =
            counted(inner.read(buffer, offset, length))

        override fun close() = inner.close()
    }

    private fun report(entry: PatchSourceEntry, entryBytes: Long) {
        val callback = onProgress ?: return
        val percent = if (entry.size > 0) {
            (entryBytes * 100 / entry.size).toInt().coerceIn(0, 100)
        } else {
            0
        }
        callback(
            PatchScanProgress(
                entryName = entry.path.substringAfterLast('/'),
                entryPercent = percent,
                entriesDone = entriesDone,
                bytesRead = bytesRead,
            ),
        )
    }


    fun scan(source: PatchSource, backupBytes: Long = 0L): PatchPlan {
        val temps = ArrayList<File>()
        val cpks = LinkedHashMap<String, CpkCandidate>()
        val saves = ArrayList<SaveCandidate>()
        val skipped = ArrayList<SkippedItem>()
        val warnings = ArrayList<String>()
        activeWarnings = warnings
        var dpFileList: DpCandidate? = null
        var packages = 0
        var titlePackages = 0

        try {
            val session = source.openSession()
            try {
                while (true) {
                    checkCancelled()
                    val entry = session.next() ?: break
                    if (entry.isDirectory) continue
                    report(entry, 0)
                    val insideTitle = inTitleTree(entry.path)
                    val entryName = entry.path.substringAfterLast('/')
                    val ext = entryName.substringAfterLast('.', "").lowercase(Locale.US)
                    if (ext in JUNK_EXTENSIONS) {
                        skipped.add(SkippedItem(entry.path, entry.size, "not patch content"))
                        entriesDone++
                        continue
                    }

                    val rawStream = try {
                        session.open()
                    } catch (e: PatchSourceException) {
                        if (insideTitle || ext.isEmpty() || ext == "cpk" || ext == "bin") {
                            throw sourceFailure(e)
                        }
                        skipped.add(SkippedItem(entry.path, entry.size, "unreadable: ${e.message}"))
                        entriesDone++
                        continue
                    }
                    val stream: InputStream = CountingStream(rawStream, entry)
                    var head: ByteArray
                    try {
                        val looseDp = entryName.equals("DpFileList.bin", ignoreCase = true)
                        val looseCpk = ext == "cpk"
                        head = readUpTo(
                            stream,
                            if (insideTitle || looseDp || looseCpk) PREFIX_BYTES else OUTSIDE_HEAD,
                        )
                        if (!isStfsMagic(head)) {
                            // Loose DLC files: many packs ship the inner CPKs
                            // and DpFileList.bin without STFS wrappers.
                            if (looseCpk && head.size >= 4 &&
                                String(head, 0, 4, Charsets.ISO_8859_1) == "CPK " &&
                                isSafePatchFileName(entryName.trim())
                            ) {
                                titlePackages++
                                val (looseVerdict, looseDiagnostic) =
                                    looseVerdict(head, stream, entry.file, entry.size)
                                val candidate = CpkCandidate(
                                    innerName = entryName.trim(),
                                    sourcePath = entry.path,
                                    outerSize = entry.size.coerceAtLeast(0),
                                    size = if (entry.size > 0) entry.size else head.size.toLong(),
                                    blocks = 0,
                                    startBlock = 0,
                                    consecutive = true,
                                    variant = if (head.size > 4) head[4].toInt() and 0xFF else 0,
                                    loose = true,
                                    verdict = looseVerdict,
                                    diagnostic = looseDiagnostic,
                                )
                                addCpk(cpks, candidate, warnings)
                                continue
                            }
                            if (looseDp) {
                                val bytes = head + readUpTo(stream, MAX_DP_BYTES)
                                if (bytes.size > MAX_DP_BYTES) {
                                    throw PatchScanException(
                                        PatchScanFailure.UNSUPPORTED,
                                        "${entry.path}: DpFileList.bin is over $MAX_DP_BYTES bytes",
                                    )
                                }
                                val records = try {
                                    DpFileListParser.parse(bytes)
                                } catch (e: StfsException) {
                                    throw PatchScanException(
                                        PatchScanFailure.CORRUPT,
                                        "${entry.path}: ${e.message}",
                                        e,
                                    )
                                }
                                titlePackages++
                                dpFileList = chooseDp(
                                    dpFileList,
                                    DpCandidate(
                                        sourcePath = entry.path,
                                        innerName = "DpFileList.bin",
                                        size = bytes.size.toLong(),
                                        sha256 = sha256(bytes),
                                        blocks = 0,
                                        startBlock = 0,
                                        consecutive = true,
                                        entries = records,
                                        loose = true,
                                    ),
                                    warnings,
                                )
                                continue
                            }
                            skipped.add(
                                SkippedItem(
                                    entry.path,
                                    entry.size,
                                    if (insideTitle) "not an STFS package" else "outside 4A3007D3",
                                ),
                            )
                            continue
                        }
                        packages++
                        if (insideTitle) titlePackages++
                        if (!insideTitle) {
                            val outsideName = entry.path.substringAfterLast('/')
                            if (hasSegment(entry.path, "FFFE07D1")) {
                                skipped.add(
                                    SkippedItem(entry.path, entry.size, "Xbox profile container"),
                                )
                                continue
                            }
                            if (outsideName.equals("ContentCache.pkg", ignoreCase = true)) {
                                skipped.add(
                                    SkippedItem(entry.path, entry.size, "content cache"),
                                )
                                continue
                            }
                            if (head.size >= 0x348) {
                                when (be32(head, 0x344)) {
                                    CT_TITLE_UPDATE -> {
                                        skipped.add(
                                            SkippedItem(entry.path, entry.size, "title update"),
                                        )
                                        continue
                                    }

                                    CT_PROFILE -> {
                                        skipped.add(
                                            SkippedItem(entry.path, entry.size, "Xbox profile container"),
                                        )
                                        continue
                                    }

                                    CT_CACHE -> {
                                        skipped.add(
                                            SkippedItem(entry.path, entry.size, "content cache"),
                                        )
                                        continue
                                    }
                                }
                            }
                            if (head.size < TITLE_FIELD_END) {
                                skipped.add(
                                    SkippedItem(entry.path, entry.size, "truncated package outside 4A3007D3"),
                                )
                                continue
                            }
                            val title = be32(head, 0x360)
                            if (title != TITLE_ID && title != 0L) {
                                skipped.add(
                                    SkippedItem(
                                        entry.path,
                                        entry.size,
                                        "another title (0x${title.toString(16).uppercase(Locale.US)})",
                                    ),
                                )
                                continue
                            }
                            titlePackages++
                            val missing = PREFIX_BYTES - head.size
                            if (missing > 0) {
                                head += readUpTo(stream, missing)
                            }
                        }

                        // Title updates, profiles and caches ride along in
                        // patch bundles, sometimes inside the title tree;
                        // skip them from the head bytes before a full parse
                        // can abort the scan on their different shape.
                        if (head.size >= 0x348) {
                            val ct = be32(head, 0x344)
                            val foreign = when {
                                ct == CT_TITLE_UPDATE || hasSegment(entry.path, "000B0000") ->
                                    "title update"
                                ct == CT_PROFILE || hasSegment(entry.path, "FFFE07D1") ->
                                    "Xbox profile container"
                                ct == CT_CACHE ||
                                    entryName.equals("ContentCache.pkg", ignoreCase = true) ->
                                    "content cache"
                                else -> null
                            }
                            if (foreign != null) {
                                skipped.add(SkippedItem(entry.path, entry.size, foreign))
                                continue
                            }
                        }

                        val prefix = try {
                            StfsPrefix.parse(head)
                        } catch (e: StfsException) {
                            val patchShapedPath = hasSegment(entry.path, "00000002") ||
                                hasSegment(entry.path, "00000001")
                            if (patchShapedPath || !insideTitle) {
                                throw stfsFailure(entry.path, e)
                            }
                            skipped.add(
                                SkippedItem(
                                    entry.path,
                                    entry.size,
                                    "unreadable package skipped: ${e.message}",
                                ),
                            )
                            warnings.add("${entry.path} skipped: ${e.message}")
                            continue
                        }
                        warnings.addAll(prefix.header.warnings.map { "${entry.path}: $it" })

                        // Sampling a CPK's table of contents may need more
                        // of this entry than the prefix holds. The stream
                        // is sequential, so read on — bounded by the
                        // caller's wanted size under a hard cap, never the
                        // whole component. head stays the entry's bytes so
                        // far, so a later spool of head + stream is exact.
                        var currentPrefix = prefix
                        val extendPrefix: (Long) -> StfsPrefix = { wanted ->
                            val cap = minOf(wanted, MAX_CON_SAMPLE.toLong())
                            while (head.size < cap) {
                                val chunk = readUpTo(
                                    stream,
                                    minOf(COPY_BUFFER.toLong(), cap - head.size).toInt(),
                                )
                                if (chunk.isEmpty()) break
                                head += chunk
                            }
                            if (head.size.toLong() > currentPrefix.prefixSize) {
                                currentPrefix = StfsPrefix.parse(head)
                            }
                            currentPrefix
                        }

                        // A contents list written at the end of a CPK
                        // cannot be reached from the head of a sequential
                        // entry, and a chained component's tail blocks
                        // are not physically at the entry's tail either.
                        // For a bounded entry the exact route is to spool
                        // the CON once to scratch and read the component
                        // through its block chain; the spooled file then
                        // also serves a DpFileList or save in the same
                        // package, so nothing else loses the stream.
                        var spooledCon: File? = null
                        var spooledSha = ""
                        val spooledVerdict: (StfsEntry) -> PatchContentVerdict? =
                            { inner ->
                                spooledVerdict(
                                    entry, inner, head, stream, temps,
                                    spooledCon,
                                ) { file, sha ->
                                    spooledCon = file
                                    spooledSha = sha
                                } ?: streamedVerdict(
                                    entry, currentPrefix, inner, head, stream,
                                )
                            }

                        for (result in classify(
                            prefix, entry, warnings, extendPrefix, spooledVerdict,
                        )) {
                            when (result) {
                                is Classification.Cpk -> addCpk(cpks, result.candidate, warnings)

                                is Classification.DpFileList -> {
                                    var candidate = result.candidate
                                    if (candidate.needsFullRead) {
                                        candidate = readDpFull(
                                            candidate,
                                            if (spooledCon != null) {
                                                entry.copy(file = spooledCon)
                                            } else {
                                                entry
                                            },
                                            head, stream, temps,
                                        )
                                    }
                                    dpFileList = chooseDp(dpFileList, candidate, warnings)
                                }

                                is Classification.Save -> {
                                    val candidate = if (entry.file != null) {
                                        readSave(
                                            entry.file,
                                            entry,
                                            result.slot,
                                            outerSha256 = sha256File(entry.file),
                                            warnings = warnings,
                                        )
                                    } else if (spooledCon != null) {
                                        readSave(
                                            spooledCon!!,
                                            entry,
                                            result.slot,
                                            outerSha256 = spooledSha,
                                            warnings = warnings,
                                        )
                                    } else {
                                        if (entry.size > MAX_SAVE_CON) {
                                            throw PatchScanException(
                                                PatchScanFailure.UNSUPPORTED,
                                                "${entry.path} is ${entry.size} bytes; " +
                                                    "the scanner reads saves up to " +
                                                    "$MAX_SAVE_CON bytes. Extract the patch " +
                                                    "to a folder and scan it there.",
                                            )
                                        }
                                        val (temp, hash) = spool(
                                            head, stream, temps, MAX_SAVE_CON,
                                        )
                                        readSave(temp, entry, result.slot, hash, warnings)
                                    }
                                    if (candidate != null) {
                                        saves.add(candidate)
                                    } else {
                                        skipped.add(
                                            SkippedItem(
                                                entry.path,
                                                entry.size,
                                                "save slot cannot be determined",
                                            ),
                                        )
                                    }
                                }

                                is Classification.Skip -> skipped.add(
                                    SkippedItem(entry.path, entry.size, result.reason),
                                )
                            }
                        }
                    } finally {
                        runCatching { stream.close() }
                        // In the finally, not after it: the loose, skipped
                        // and foreign-package paths continue from inside
                        // the try and were never counted as checked.
                        entriesDone++
                    }
                }
            } finally {
                session.close()
            }
        } catch (e: PatchSourceException) {
            throw sourceFailure(e)
        } finally {
            temps.forEach { runCatching { it.delete() } }
        }

        if (packages == 0 && cpks.isEmpty() && dpFileList == null) {
            throw PatchScanException(
                PatchScanFailure.NO_PACKAGES,
                "no Xbox 360 packages in ${source.label}",
            )
        } else if (titlePackages == 0 && cpks.isEmpty() && dpFileList == null &&
            saves.isEmpty()
        ) {
            throw PatchScanException(
                PatchScanFailure.WRONG_TITLE,
                "no content under title 4A3007D3 was found in ${source.label}",
            )
        }

        val list = dpFileList
        if (list == null && cpks.isEmpty() && saves.isEmpty()) {
            throw PatchScanException(
                PatchScanFailure.NO_DPFILELIST,
                "no DpFileList.bin, CPK or save was found under 4A3007D3",
            )
        }
        if (list == null && cpks.isNotEmpty()) {
            warnings.add(
                "no DpFileList.bin in the patch; CPKs merge with the installed " +
                    "patch and its list is kept",
            )
        }

        val priorities = HashMap<String, Int>()
        list?.entries?.forEach { record ->
            val key = record.name.lowercase(Locale.US)
            val cpk = cpks[key]
            if (cpk == null) {
                // Lists legitimately reference stock game CPKs and CPKs from
                // an earlier part of a multi-part patch.
                warnings.add(
                    "DpFileList.bin references ${record.name}, which is not in " +
                        "this patch (stock or earlier-part CPK assumed)",
                )
            } else if (!cpk.innerName.equals(record.name, ignoreCase = true)) {
                warnings.add(
                    "DpFileList.bin spells ${record.name}; the CPK inner name is " +
                        cpk.innerName,
                )
            }
            if (priorities.put(key, record.priority) != null) {
                warnings.add("DpFileList.bin lists ${record.name} more than once")
            }
        }
        val plannedCpks = cpks.values.map { candidate ->
            val key = candidate.innerName.lowercase(Locale.US)
            candidate.toPlanned(
                listed = priorities.containsKey(key),
                priority = priorities[key],
            )
        }.sortedWith(compareBy({ it.priority ?: Int.MAX_VALUE }, { it.innerName }))

        if (list != null && plannedCpks.any { !it.listed }) {
            warnings.add(
                "CPK(s) not referenced by DpFileList.bin: " +
                    plannedCpks.filter { !it.listed }
                        .joinToString(", ") { it.innerName } +
                    " (still extracted; the game may enumerate the folder)",
            )
        }
        // An unnamed component says why: the sampled inner prefixes
        // when its table was read, the sampling failure when it was not.
        // These lines are log diagnostics, not summary warnings: the
        // contents menu already shows the same fact per component in
        // the player's language, and raw English duplicates in red
        // only frighten.
        val diagnostics = ArrayList<String>()
        for (cpk in plannedCpks) {
            val verdict = cpk.verdict
            if (verdict != null &&
                verdict.category != PatchContentCategory.OTHER
            ) {
                continue
            }
            val detail = when {
                verdict != null && verdict.unknownPrefixes.isNotEmpty() ->
                    "inner files: " + verdict.unknownPrefixes
                        .joinToString(", ") { "${it.first} ${it.second}%" }
                cpk.diagnostic != null -> cpk.diagnostic.logText()
                else -> "contents not sampled"
            }
            diagnostics.add("${cpk.innerName}: category unknown ($detail)")
        }
        if (list != null &&
            list.entries.zipWithNext().any { (a, b) -> a.priority <= b.priority }
        ) {
            warnings.add("DpFileList.bin priorities are not strictly descending")
        }

        val byHash = saves.groupBy { it.dataBinSha256.lowercase(Locale.US) }
        val uniqueSaves = ArrayList<SaveCandidate>()
        val duplicates = ArrayList<DuplicateSave>()
        byHash.forEach { (hash, group) ->
            val canonical = group.sortedWith(
                compareBy(
                    { !it.sourcePath.contains("/0000000000000000/", ignoreCase = true) },
                    { it.sourcePath },
                ),
            ).first()
            if (group.map { it.slot }.distinct().size > 1) {
                warnings.add(
                    "one save appears as both EDIT and SYSTEM; using " +
                        "${canonical.slot.targetName} from ${canonical.sourcePath}",
                )
            }
            val copies = group.map { it.sourcePath }
            if (copies.size > 1) {
                duplicates.add(
                    DuplicateSave(
                        slot = canonical.slot,
                        sha256 = canonical.dataBinSha256,
                        canonicalPath = canonical.sourcePath,
                        copyPaths = copies.filter { it != canonical.sourcePath },
                    ),
                )
                warnings.add(
                    "${canonical.slot.targetName} appears ${copies.size} times with the " +
                        "same data.bin; using ${canonical.sourcePath}",
                )
            }
            uniqueSaves.add(canonical.copy(copies = copies))
        }
        val chosenSaves = ArrayList<SaveCandidate>()
        uniqueSaves.groupBy { it.slot }.forEach { (slot, group) ->
            if (group.size > 1) {
                val canonical = group.sortedWith(
                    compareBy(
                        { !it.sourcePath.contains("/0000000000000000/", ignoreCase = true) },
                        { it.sourcePath },
                    ),
                ).first()
                warnings.add(
                    "the patch contains ${group.size} different ${slot.targetName} " +
                        "saves (${group.joinToString(", ") { it.sourcePath }}); " +
                        "using ${canonical.sourcePath}",
                )
                chosenSaves.add(canonical)
            } else {
                chosenSaves.add(group.first())
            }
        }
        val plannedSaves = chosenSaves.sortedBy { it.slot.ordinal }.map { it.toPlanned() }
        val plannedDp = list?.toPlanned()

        val cpkBytes = plannedCpks.fold(0L) { total, cpk ->
            PatchPlan.safeAdd(total, cpk.size)
        }
        val saveBytes = plannedSaves.fold(0L) { total, save ->
            PatchPlan.safeAdd(total, save.outerSize)
        }
        val dataBinBytes = plannedSaves.fold(0L) { total, save ->
            PatchPlan.safeAdd(total, save.dataBinSize)
        }
        val rawBytes = PatchPlan.safeAdd(
            cpkBytes,
            PatchPlan.safeAdd(saveBytes, plannedDp?.size ?: 0),
        )
        val stagingBytes = rawBytes
        val sourceParts = source.sourceBytes.coerceAtLeast(0)
        val backup = backupBytes.coerceAtLeast(0)
        val peakBytes = PatchPlan.safeAdd(
            sourceParts,
            PatchPlan.safeAdd(stagingBytes, backup),
        )

        return PatchPlan(
            name = planName(source),
            sourceKind = source.kind,
            sourceLabel = source.label,
            titleId = "4A3007D3",
            cpks = plannedCpks,
            dpFileList = plannedDp,
            saves = plannedSaves,
            duplicates = duplicates,
            skipped = skipped,
            warnings = warnings,
            cpkBytes = cpkBytes,
            dataBinBytes = dataBinBytes,
            dpFileListBytes = plannedDp?.size ?: 0,
            saveBytes = saveBytes,
            rawBytes = rawBytes,
            stagingBytes = stagingBytes,
            sourcePartsBytes = sourceParts,
            backupBytes = backup,
            peakBytes = peakBytes,
            diagnostics = diagnostics,
        )
    }

    // ---- classification --------------------------------------------------

    private sealed interface Classification {
        data class Cpk(val candidate: CpkCandidate) : Classification
        data class DpFileList(val candidate: DpCandidate) : Classification
        data class Save(val slot: SaveSlot?) : Classification
        data class Skip(val reason: String) : Classification
    }

    /**
     * Classifies by the inner files, not by layout or content type: a CPK
     * CON rebuilt by a console tool in save layout, a save in persistent
     * layout, a CON holding CPK + DpFileList together, and content types
     * 0/1/2 all occur in real packs.
     */
    private fun classify(
        prefix: StfsPrefix,
        entry: PatchSourceEntry,
        warnings: MutableList<String>,
        extendPrefix: (Long) -> StfsPrefix,
        spooledVerdict: (StfsEntry) -> PatchContentVerdict?,
    ): List<Classification> {
        val header = prefix.header
        val path = entry.path
        val name = path.substringAfterLast('/')

        if (header.contentType == CT_TITLE_UPDATE || hasSegment(path, "000B0000")) {
            return listOf(Classification.Skip("title update (content type 0xB0000)"))
        }
        if (header.contentType == CT_PROFILE || hasSegment(path, "FFFE07D1")) {
            return listOf(Classification.Skip("Xbox profile container (content type 0x10000)"))
        }
        if (header.contentType == CT_CACHE ||
            name.equals("ContentCache.pkg", ignoreCase = true)
        ) {
            return listOf(Classification.Skip("content cache (content type 0x40000)"))
        }
        if (header.titleId != TITLE_ID && header.titleId != 0L) {
            return listOf(
                Classification.Skip(
                    "another title ID (0x${header.titleId.toString(16).uppercase(Locale.US)})",
                ),
            )
        }
        if (header.titleId == 0L) {
            warnings.add("${entry.path}: title ID is zeroed; classified by content")
        }
        if (header.contentType !in ACCEPTED_CONTENT_TYPES) {
            return listOf(
                Classification.Skip(
                    "CON with content type 0x${header.contentType.toString(16)}",
                ),
            )
        }

        val results = ArrayList<Classification>()
        var sawSave = false
        for (inner in prefix.entries) {
            if (inner.directory) continue
            val innerName = inner.name.trim()
            when {
                innerName.equals("DpFileList.bin", ignoreCase = true) ->
                    results.add(dpCandidate(prefix, entry, inner))

                innerName.lowercase(Locale.US).endsWith(".cpk") ->
                    cpkCandidate(
                        prefix, entry, inner, warnings, extendPrefix,
                        spooledVerdict,
                    )
                        ?.let { results.add(it) }

                innerName.equals("data.bin", ignoreCase = true) && inner.size > 0 -> {
                    if (!sawSave) {
                        sawSave = true
                        results.add(Classification.Save(slotForName(name)))
                    }
                }

                else -> Unit // readme/inf/png extras ride along
            }
        }
        if (results.isEmpty()) {
            results.add(
                Classification.Skip(
                    "CON with an unrecognised file table " +
                        "(${prefix.entries.count { !it.directory }} file entries)",
                ),
            )
        }
        return results
    }

    private fun slotForName(name: String): SaveSlot? {
        val cleaned = name.trim().substringBeforeLast('.', name.trim())
            .uppercase(Locale.US)
        return when {
            cleaned.startsWith("EDIT") -> SaveSlot.EDIT
            cleaned.startsWith("SYSTEM") -> SaveSlot.SYSTEM
            else -> null
        }
    }

    private fun dpCandidate(
        prefix: StfsPrefix,
        entry: PatchSourceEntry,
        inner: StfsEntry,
    ): Classification {
        if (inner.size <= 0 || inner.size > MAX_DP_BYTES) {
            throw PatchScanException(
                PatchScanFailure.UNSUPPORTED,
                "${entry.path}: DpFileList.bin is ${inner.size} bytes",
            )
        }
        val bytes = try {
            prefix.readInner(inner, inner.size.toInt())
        } catch (e: StfsException) {
            if (e.kind == StfsErrorKind.TRUNCATED) {
                // The list's blocks sit past the scanned prefix; the caller
                // spools the whole CON and reads it there.
                return Classification.DpFileList(
                    DpCandidate(
                        sourcePath = entry.path,
                        innerName = inner.name,
                        size = inner.size,
                        sha256 = "",
                        blocks = inner.blocks,
                        startBlock = inner.start,
                        consecutive = inner.consecutive,
                        entries = emptyList(),
                        needsFullRead = true,
                    ),
                )
            }
            throw stfsFailure(entry.path, e)
        }
        val records = try {
            DpFileListParser.parse(bytes)
        } catch (e: StfsException) {
            throw PatchScanException(
                PatchScanFailure.CORRUPT,
                "${entry.path}: ${e.message}",
                e,
            )
        }
        return Classification.DpFileList(
            DpCandidate(
                sourcePath = entry.path,
                innerName = inner.name,
                size = inner.size,
                sha256 = sha256(bytes),
                blocks = inner.blocks,
                startBlock = inner.start,
                consecutive = inner.consecutive,
                entries = records,
            ),
        )
    }

    private fun cpkCandidate(
        prefix: StfsPrefix,
        entry: PatchSourceEntry,
        inner: StfsEntry,
        warnings: MutableList<String>,
        extendPrefix: (Long) -> StfsPrefix,
        spooledVerdict: (StfsEntry) -> PatchContentVerdict?,
    ): Classification? {
        val innerName = inner.name.trim()
        if (!isSafePatchFileName(innerName)) {
            throw PatchScanException(
                PatchScanFailure.UNSAFE_NAME,
                "${entry.path}: inner CPK name is not a plain filename: ${inner.name}",
            )
        }
        if (inner.size <= 0) {
            warnings.add("${entry.path}: ${inner.name} is empty; skipped")
            return null
        }
        var variant = -1
        try {
            val magic = prefix.readInner(inner, 0x40)
            if (magic.size >= 4 &&
                String(magic, 0, 4, Charsets.ISO_8859_1) != "CPK "
            ) {
                throw PatchScanException(
                    PatchScanFailure.CORRUPT,
                    "${entry.path}: ${inner.name} does not start with CPK magic",
                )
            }
            if (magic.size > 4) variant = magic[4].toInt() and 0xFF
        } catch (e: StfsException) {
            if (e.kind != StfsErrorKind.TRUNCATED) throw stfsFailure(entry.path, e)
            warnings.add(
                "${entry.path}: ${inner.name} starts past the scanned prefix; " +
                    "magic is verified at install",
            )
        }
        // Even a component starting past the prefix can be sampled: the
        // bounded extension reads the entry on to its table.
        val (verdict, sampledVariant, diagnostic) =
            conVerdict(prefix, entry, inner, extendPrefix, spooledVerdict)
        if (variant < 0) variant = sampledVariant
        return Classification.Cpk(
            CpkCandidate(
                innerName = innerName,
                sourcePath = entry.path,
                outerSize = entry.size.coerceAtLeast(0),
                size = inner.size,
                blocks = inner.blocks,
                startBlock = inner.start,
                consecutive = inner.consecutive,
                variant = variant,
                verdict = verdict,
                diagnostic = diagnostic,
            ),
        )
    }

    /**
     * What a CPK inside a CON contains, from its table of contents.
     *
     * The scanned prefix is 128 KB of CON, and the inner CPK starts
     * part-way through it, so only part of the component is ever in
     * hand — asking for a fixed sample size fails outright on every
     * component larger than the part present. Read what is there; the
     * table usually sits in it. When the header says the table runs
     * further, read the entry on through [extendPrefix], bounded by
     * [MAX_TOC_SAMPLE] of inner bytes: a numbered pack is named without
     * extracting it. A table beyond the bound is no failure: the
     * component falls back to its file name at install, and the
     * installed screen samples it by seeking.
     */
    private fun conVerdict(
        prefix: StfsPrefix,
        entry: PatchSourceEntry,
        inner: StfsEntry,
        extendPrefix: (Long) -> StfsPrefix,
        spooledVerdict: (StfsEntry) -> PatchContentVerdict?,
    ): Triple<PatchContentVerdict?, Int, PatchContentDiagnostic?> {
        try {
            var current = prefix
            // The component's own place in the CON: a table bound that
            // ignores it refuses every component starting a few MB in,
            // however small its table is.
            val componentOffset = current.layout.offset(inner.start)
            val conBound = minOf(
                MAX_CON_SAMPLE.toLong(),
                componentOffset + MAX_TOC_SAMPLE +
                    MAX_TOC_SAMPLE / STFS_PER_TABLE + PREFIX_BYTES,
            )
            var sample = current.readInnerPartial(
                inner,
                minOf(inner.size, MAX_TOC_SAMPLE.toLong()).toInt(),
            )
            while (true) {
                if (sample.size >= 4 &&
                    String(sample, 0, 4, Charsets.ISO_8859_1) != "CPK "
                ) {
                    throw PatchScanException(
                        PatchScanFailure.CORRUPT,
                        "${entry.path}: ${inner.name} does not start with CPK magic",
                    )
                }
                CpkToc.sample(sample)?.let {
                    return Triple(
                        PatchContents.classifyPaths(it),
                        variantOf(sample),
                        null,
                    )
                }
                // A bounded entry is read exactly through its block
                // chain instead of by extending the prefix: that
                // reaches a contents list at the end of a chained
                // component, whose tail blocks sit wherever the chain
                // put them, and it settles unreadable tables too.
                if (entry.size in 1..MAX_TAIL_CAPTURE_ENTRY ||
                    entry.file != null
                ) {
                    spooledVerdict(inner)?.let {
                        return Triple(it, variantOf(sample), null)
                    }
                    // The spool spent the stream; extending the prefix
                    // further would only read the next entry's bytes
                    // as this one's, so report from what is known.
                    if (entry.file == null) {
                        val known = CpkToc.tocLocation(sample)
                        return Triple(
                            null,
                            variantOf(sample),
                            if (known != null &&
                                known.first > MAX_TOC_SAMPLE
                            ) {
                                PatchContentDiagnostic(
                                    PatchContentDiagnostic.Kind.TOC_AT_END,
                                    arg = known.second / 1024,
                                )
                            } else if (known == null &&
                                sample.size >= CPK_HEADER_SAMPLE
                            ) {
                                PatchContentDiagnostic(
                                    PatchContentDiagnostic.Kind.NO_HEADER,
                                )
                            } else {
                                PatchContentDiagnostic(
                                    PatchContentDiagnostic.Kind.TOC_UNREADABLE,
                                )
                            },
                        )
                    }
                }
                fun fail(
                    reason: PatchContentDiagnostic,
                ): Triple<PatchContentVerdict?, Int, PatchContentDiagnostic?> {
                    // An oversized entry was never spooled; before
                    // giving up on it, capture its table blocks as
                    // they stream past (the closure falls back to
                    // that when spooling does not apply).
                    if (entry.file == null &&
                        entry.size > MAX_TAIL_CAPTURE_ENTRY
                    ) {
                        spooledVerdict(inner)?.let {
                            return Triple(it, variantOf(sample), null)
                        }
                    }
                    return Triple(null, variantOf(sample), reason)
                }
                if (sample.size.toLong() >= inner.size) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.TOC_UNREADABLE,
                        ),
                    )
                }
                // Offset and size are different facts: builders that
                // write the contents list last put its offset near the
                // end of a multi-gigabyte pack while the list itself
                // is small. That list cannot be reached by reading the
                // head of a sequential archive entry, but the installed
                // screen seeks straight to it, so say exactly that.
                val location = CpkToc.tocLocation(sample)
                val end = location?.let { it.first + it.second }
                if (location != null && location.first > MAX_TOC_SAMPLE) {
                    // Bounded entries are read through to the tail
                    // window the table sits in; a multi-gigabyte one
                    // is not decompressed just to name it, and the
                    // installed screen seeks to the table instead.
                    spooledVerdict(inner)?.let {
                        return Triple(it, variantOf(sample), null)
                    }
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.TOC_AT_END,
                            arg = location.second / 1024,
                        ),
                    )
                }
                if (end != null && end <= sample.size) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.TOC_UNREADABLE,
                        ),
                    )
                }
                if (end != null && end > MAX_TOC_SAMPLE) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.TOC_TOO_BIG,
                            arg = (location?.second ?: end) / 1024,
                        ),
                    )
                }
                if (end == null && sample.size >= CPK_HEADER_SAMPLE) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.NO_HEADER,
                        ),
                    )
                }
                if (componentOffset >= MAX_CON_SAMPLE) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.COMPONENT_FAR,
                            arg = componentOffset / 1024 / 1024,
                        ),
                    )
                }
                // CON bytes that would cover the table (or, before the
                // header is in hand, the component's first blocks). A
                // chained component's later blocks are only known from
                // hash tables further in, so it grows in chunks.
                val wanted = when {
                    end != null && inner.consecutive -> {
                        val lastBlock = inner.start +
                            ((end - 1) / STFS_BLOCK_SIZE).toInt()
                        current.layout.offset(lastBlock) + STFS_BLOCK_SIZE
                    }
                    end != null -> minOf(
                        conBound,
                        current.prefixSize + EXTEND_CHUNK,
                    )
                    inner.consecutive ->
                        current.layout.offset(inner.start) + 2L * STFS_BLOCK_SIZE
                    else -> minOf(
                        conBound,
                        current.prefixSize + EXTEND_CHUNK,
                    )
                }
                if (wanted > conBound) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.COMPONENT_FAR,
                            arg = componentOffset / 1024 / 1024,
                        ),
                    )
                }
                if (wanted <= current.prefixSize) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.TOC_UNREADABLE,
                        ),
                    )
                }
                val grown = extendPrefix(wanted)
                if (grown.prefixSize <= current.prefixSize) {
                    return fail(
                        PatchContentDiagnostic(
                            PatchContentDiagnostic.Kind.PACKAGE_ENDED,
                        ),
                    )
                }
                current = grown
                sample = current.readInnerPartial(
                    inner,
                    minOf(
                        inner.size,
                        (end ?: MAX_TOC_SAMPLE.toLong()),
                    ).toInt(),
                )
            }
        } catch (e: StfsException) {
            return Triple(
                null,
                -1,
                PatchContentDiagnostic(
                    PatchContentDiagnostic.Kind.PACKAGE_TABLE,
                    detail = e.message,
                ),
            )
        }
    }

    /**
     * Names a component by reading its contents list through the STFS
     * block chain of a spooled copy of its CON. Consecutive or chained
     * makes no difference here, and neither does where in the component
     * the list sits: the chain is followed to the exact range. Only a
     * bounded entry is spooled; a multi-gigabyte one stays unnamed
     * until installed, where seeking names it without decompressing.
     * [onSpooled] hands the spooled file back so a DpFileList or save
     * in the same package can still be read after the stream is spent.
     */
    private fun spooledVerdict(
        entry: PatchSourceEntry,
        inner: StfsEntry,
        head: ByteArray,
        stream: InputStream,
        temps: MutableList<File>,
        alreadySpooled: File?,
        onSpooled: (File, String) -> Unit,
    ): PatchContentVerdict? {
        if (entry.file == null && alreadySpooled == null &&
            entry.size !in 1..MAX_TAIL_CAPTURE_ENTRY
        ) {
            return null
        }
        if (entry.file == null && alreadySpooled == null &&
            !deepAllowed(entry.size)
        ) {
            return null
        }
        if (entry.file == null && alreadySpooled == null) {
            beginDeep(charge = false)
        }
        return try {
            val conFile = entry.file ?: alreadySpooled ?: run {
                val (file, sha) = spool(
                    head, stream, temps, MAX_TAIL_CAPTURE_ENTRY,
                )
                onSpooled(file, sha)
                file
            }
            StfsPackage.open(conFile).use { pkg ->
                val pkgInner = pkg.entries.firstOrNull {
                    it.name == inner.name && it.start == inner.start
                } ?: pkg.findNamed(inner.name) ?: return null
                fun range(offset: Long, length: Long): ByteArray? {
                    if (offset < 0 || length <= 0 ||
                        offset + length > pkgInner.size ||
                        length > CpkToc.MAX_TOC_BYTES + 0x20
                    ) {
                        return null
                    }
                    return try {
                        pkg.readRange(pkgInner, offset, length.toInt())
                    } catch (e: StfsException) {
                        if (e.kind != StfsErrorKind.HASH_MISMATCH) {
                            null
                        } else {
                            // Stale block hashes from a console-tool
                            // rebuild; the table still has to parse.
                            runCatching {
                                pkg.readRange(
                                    pkgInner, offset, length.toInt(),
                                    verify = false,
                                )
                            }.getOrNull()
                        }
                    }
                }
                val headRange = range(0, minOf(pkgInner.size, 0x8000))
                    ?: return null
                CpkToc.sample(headRange)
                    ?.let { return PatchContents.classifyPaths(it) }
                val info = CpkToc.headerInfo(headRange)
                if (info != null) {
                    range(info.tocOffset, info.tocSize)?.let { packet ->
                        (CpkToc.parseTocPacket(packet)
                            ?: CpkToc.searchPacket(packet, "TOC "))
                            ?.let { return PatchContents.classifyPaths(it) }
                    }
                    range(info.etocOffset, info.etocSize)?.let { packet ->
                        (CpkToc.parseEtoc(packet)
                            ?: CpkToc.searchPacket(packet, "ETOC"))
                            ?.let { return PatchContents.classifyPaths(it) }
                    }
                }
                // Header fields that point nowhere useful: search the
                // component's head and tail windows for the packet.
                val window = minOf(
                    pkgInner.size,
                    CpkToc.MAX_TOC_BYTES + 0x20,
                )
                range(0, window)?.let { bytes ->
                    (CpkToc.searchPacket(bytes, "TOC ")
                        ?: CpkToc.searchPacket(bytes, "ETOC"))
                        ?.let { return PatchContents.classifyPaths(it) }
                }
                if (pkgInner.size > window) {
                    range(pkgInner.size - window, window)?.let { bytes ->
                        (CpkToc.searchPacket(bytes, "TOC ")
                            ?: CpkToc.searchPacket(bytes, "ETOC"))
                            ?.let { return PatchContents.classifyPaths(it) }
                    }
                }
                null
            }
        } catch (_: Exception) {
            null
        } finally {
            endDeep()
        }
    }

    /**
     * Names a component in an entry too large to spool by capturing
     * its contents-list blocks as the entry streams past, keeping
     * only the table bytes. Only a CON holding this one component is
     * read through: spending the stream must not starve a DpFileList,
     * a save, or a second component sharing the package. A table the
     * header cannot point at falls back to searching the component's
     * tail window, and a small component is captured whole.
     */
    private fun streamedVerdict(
        entry: PatchSourceEntry,
        prefix: StfsPrefix,
        inner: StfsEntry,
        head: ByteArray,
        stream: InputStream,
    ): PatchContentVerdict? {
        if (entry.file != null || entry.size <= MAX_TAIL_CAPTURE_ENTRY) {
            return null
        }
        if (!deepAllowed(entry.size)) return null
        val files = prefix.entries.filter { !it.directory }
        if (files.size != 1 || files[0].name != inner.name ||
            files[0].start != inner.start
        ) {
            return null
        }
        beginDeep(charge = true)
        return try {
            val sampleHead = prefix.readInnerPartial(inner, CPK_HEADER_SAMPLE)
            val info = CpkToc.headerInfo(sampleHead)
            val ranges = ArrayList<LongRange>()
            val kinds = ArrayList<String>()
            fun addRange(offset: Long, size: Long, kind: String) {
                if (offset >= 0 && size in 1..CpkToc.MAX_TOC_BYTES &&
                    offset + size <= inner.size
                ) {
                    ranges.add(offset until offset + size)
                    kinds.add(kind)
                }
            }
            if (info != null) {
                addRange(info.tocOffset, info.tocSize, "TOC ")
                addRange(info.etocOffset, info.etocSize, "ETOC")
            }
            if (ranges.isEmpty()) {
                if (inner.size <= MAX_TOC_SAMPLE) {
                    ranges.add(0 until inner.size)
                    kinds.add("WHOLE")
                } else {
                    val keep = minOf(
                        inner.size,
                        CpkToc.MAX_TOC_BYTES + 0x20,
                    )
                    ranges.add(inner.size - keep until inner.size)
                    kinds.add("TAIL")
                }
            }
            val captured = StreamedConCapture.capture(
                prefix.layout,
                prefix.header.allocatedBlocks,
                entry.size,
                inner,
                ranges,
                head,
                stream,
                shouldContinue = ::deepContinue,
            ) ?: return null
            for ((index, bytes) in captured.withIndex()) {
                val filesInPack = when (kinds[index]) {
                    "TOC " -> CpkToc.parseTocPacket(bytes)
                        ?: CpkToc.searchPacket(bytes, "TOC ")
                    "ETOC" -> CpkToc.parseEtoc(bytes)
                        ?: CpkToc.searchPacket(bytes, "ETOC")
                    "WHOLE" -> CpkToc.sample(bytes)
                        ?: CpkToc.searchPacket(bytes, "TOC ")
                        ?: CpkToc.searchPacket(bytes, "ETOC")
                    else -> CpkToc.searchPacket(bytes, "TOC ")
                        ?: CpkToc.searchPacket(bytes, "ETOC")
                }
                if (filesInPack != null) {
                    return PatchContents.classifyPaths(filesInPack)
                }
            }
            null
        } catch (_: Exception) {
            null
        } finally {
            endDeep()
        }
    }

    private fun variantOf(sample: ByteArray): Int =
        if (sample.size > 4) sample[4].toInt() and 0xFF else -1

    /** Identical copies dedupe; differing copies prefer the canonical tree. */
    private fun addCpk(
        cpks: MutableMap<String, CpkCandidate>,
        candidate: CpkCandidate,
        warnings: MutableList<String>,
    ) {
        val key = candidate.innerName.lowercase(Locale.US)
        val existing = cpks[key]
        if (existing == null) {
            cpks[key] = candidate
            return
        }
        if (existing.size == candidate.size) {
            warnings.add(
                "${candidate.innerName} appears twice with the same size; " +
                    "using ${existing.sourcePath}",
            )
            return
        }
        val keep = listOf(existing, candidate).sortedWith(
            compareBy(
                { !it.sourcePath.contains("/0000000000000000/", ignoreCase = true) },
                { it.sourcePath },
            ),
        ).first()
        warnings.add(
            "the patch contains two different ${candidate.innerName} CPKs " +
                "(${existing.sourcePath}, ${candidate.sourcePath}); using ${keep.sourcePath}",
        )
        cpks[key] = keep
    }

    private fun chooseDp(
        existing: DpCandidate?,
        candidate: DpCandidate,
        warnings: MutableList<String>,
    ): DpCandidate {
        if (existing == null) return candidate
        if (existing.sha256 == candidate.sha256) {
            warnings.add(
                "DpFileList.bin appears twice with the same SHA-256; " +
                    "using ${existing.sourcePath}",
            )
            return existing
        }
        val keep = listOf(existing, candidate).sortedWith(
            compareBy(
                { !it.sourcePath.contains("/0000000000000000/", ignoreCase = true) },
                { it.sourcePath },
            ),
        ).first()
        warnings.add(
            "the patch contains two different DpFileList.bin files " +
                "(${existing.sourcePath}, ${candidate.sourcePath}); using ${keep.sourcePath}",
        )
        return keep
    }

    /** Reads a DpFileList whose blocks sat past the scanned prefix. */
    private fun readDpFull(
        candidate: DpCandidate,
        entry: PatchSourceEntry,
        head: ByteArray,
        stream: InputStream,
        temps: MutableList<File>,
    ): DpCandidate {
        val file = entry.file ?: spool(head, stream, temps, MAX_DP_CON).first
        try {
            StfsPackage.open(file).use { pkg ->
                val inner = pkg.findNamed(candidate.innerName)
                    ?: throw PatchScanException(
                        PatchScanFailure.CORRUPT,
                        "${entry.path}: no ${candidate.innerName} inside the CON",
                    )
                val bytes = readEntryTolerant(pkg, inner, candidate.size.toInt())
                val records = try {
                    DpFileListParser.parse(bytes)
                } catch (e: StfsException) {
                    throw PatchScanException(
                        PatchScanFailure.CORRUPT,
                        "${entry.path}: ${e.message}",
                        e,
                    )
                }
                return candidate.copy(
                    sha256 = sha256(bytes),
                    entries = records,
                    needsFullRead = false,
                )
            }
        } catch (e: StfsException) {
            throw stfsFailure(entry.path, e)
        }
    }

    // ---- save reading ----------------------------------------------------

    private fun readSave(
        conFile: File,
        entry: PatchSourceEntry,
        slot: SaveSlot?,
        outerSha256: String,
        warnings: MutableList<String>,
    ): SaveCandidate? {
        if (entry.size > 0 && entry.file != null && conFile.length() != entry.size) {
            throw PatchScanException(
                PatchScanFailure.TRUNCATED_CON,
                "${entry.path}: ${entry.size} bytes in the source, ${conFile.length()} " +
                    "on disk",
            )
        }
        try {
            StfsPackage.open(conFile).use { pkg ->
                val dataBin = pkg.findNamed("data.bin") ?: throw PatchScanException(
                    PatchScanFailure.CORRUPT,
                    "${entry.path}: no data.bin in the save container",
                )
                var sink = Sha256Sink()
                val read = try {
                    pkg.readEntry(dataBin, sink, verify = true)
                } catch (e: StfsException) {
                    if (e.kind != StfsErrorKind.HASH_MISMATCH) throw e
                    // Edited without rehashing; the payload checks below are
                    // the structure proof that remains.
                    warnings.add("${entry.path}: save block hashes are stale")
                    sink = Sha256Sink()
                    pkg.readEntry(dataBin, sink, verify = false)
                }
                if (read.bytes != dataBin.size) {
                    throw PatchScanException(
                        PatchScanFailure.CORRUPT,
                        "${entry.path}: data.bin wrote ${read.bytes} of ${dataBin.size} bytes",
                    )
                }
                val dataBinSha = sink.digestHex()
                val payload = try {
                    SavePayloadParser.parse(sink.headerBytes(), dataBin.size)
                } catch (e: StfsException) {
                    throw PatchScanException(
                        PatchScanFailure.CORRUPT,
                        "${entry.path}: ${e.message}",
                        e,
                    )
                }
                val resolvedSlot = slot ?: when (payload.version) {
                    14 -> SaveSlot.EDIT
                    16 -> SaveSlot.SYSTEM
                    else -> return null
                }
                val inf = pkg.findNamed("data.inf")
                val infName = if (inf != null) {
                    val bytes = try {
                        pkg.readPrefix(inf, minOf(inf.size, 4096L).toInt())
                    } catch (e: StfsException) {
                        if (e.kind != StfsErrorKind.HASH_MISMATCH) throw e
                        pkg.readPrefix(inf, minOf(inf.size, 4096L).toInt(), verify = false)
                    }
                    String(bytes, Charsets.ISO_8859_1).substringBefore('\u0000')
                } else {
                    null
                }
                val pngSize = pkg.findNamed("data.png")?.size
                return SaveCandidate(
                    slot = resolvedSlot,
                    sourcePath = entry.path,
                    outerSize = conFile.length(),
                    outerSha256 = outerSha256,
                    dataBinSize = dataBin.size,
                    dataBinSha256 = dataBinSha,
                    payload = payload,
                    dataInfName = infName,
                    dataPngSize = pngSize,
                    copies = listOf(entry.path),
                )
            }
        } catch (e: StfsException) {
            throw stfsFailure(entry.path, e)
        }
    }

    private fun spool(
        head: ByteArray,
        stream: InputStream,
        temps: MutableList<File>,
        capBytes: Long = MAX_SAVE_CON,
    ): Pair<File, String> {
        if (!scratchDir.isDirectory && !scratchDir.mkdirs()) {
            throw PatchScanException(
                PatchScanFailure.IO,
                "cannot create scan scratch directory ${scratchDir.path}",
            )
        }
        val temp = File(scratchDir, "scan-${UUID.randomUUID()}.con")
        val digest = MessageDigest.getInstance("SHA-256")
        try {
            DigestOutputStream(
                BufferedOutputStream(FileOutputStream(temp), COPY_BUFFER),
                digest,
            ).use { out ->
                out.write(head)
                var total = head.size.toLong()
                val buffer = ByteArray(COPY_BUFFER)
                while (true) {
                    checkCancelled()
                    val read = stream.read(buffer)
                    if (read <= 0) break
                    total += read
                    if (total > capBytes) {
                        throw PatchScanException(
                            PatchScanFailure.UNSUPPORTED,
                            "package is over $capBytes bytes; extract the patch " +
                                "to a folder and scan it there",
                        )
                    }
                    out.write(buffer, 0, read)
                }
            }
        } catch (e: PatchScanException) {
            runCatching { temp.delete() }
            throw e
        } catch (t: Throwable) {
            runCatching { temp.delete() }
            throw PatchScanException(
                PatchScanFailure.IO,
                "cannot copy a save CON to ${temp.path}: ${t.message}",
                t,
            )
        }
        temps.add(temp)
        return temp to digest.digest().toHex()
    }

    private fun readEntryTolerant(
        pkg: StfsPackage,
        inner: StfsEntry,
        maxBytes: Int,
    ): ByteArray = try {
        pkg.readPrefix(inner, maxBytes)
    } catch (e: StfsException) {
        if (e.kind != StfsErrorKind.HASH_MISMATCH) throw e
        pkg.readPrefix(inner, maxBytes, verify = false)
    }

    // ---- failures --------------------------------------------------------

    private fun stfsFailure(path: String, e: StfsException): PatchScanException {
        val failure = when (e.kind) {
            StfsErrorKind.UNKNOWN_LAYOUT -> PatchScanFailure.UNKNOWN_STFS_HEADER
            StfsErrorKind.TRUNCATED -> PatchScanFailure.TRUNCATED_CON
            StfsErrorKind.HASH_MISMATCH -> PatchScanFailure.CORRUPT
            StfsErrorKind.MALFORMED -> PatchScanFailure.CORRUPT
            StfsErrorKind.UNSUPPORTED_LIMIT -> PatchScanFailure.UNSUPPORTED
        }
        return PatchScanException(failure, "$path: ${e.message}", e)
    }

    private fun sourceFailure(e: PatchSourceException): PatchScanException {
        val failure = when (e.failure) {
            PatchSourceFailure.PASSWORD -> PatchScanFailure.PASSWORD
            PatchSourceFailure.MISSING_PART -> PatchScanFailure.MISSING_PART
            PatchSourceFailure.UNSUPPORTED_ARCHIVE -> PatchScanFailure.UNSUPPORTED
            PatchSourceFailure.NOT_SEEKABLE -> PatchScanFailure.UNSUPPORTED
            PatchSourceFailure.IO -> PatchScanFailure.IO
        }
        return PatchScanException(failure, e.message ?: "source error", e)
    }

    // ---- small pieces ----------------------------------------------------

    private fun planName(source: PatchSource): String {
        val label = source.label.ifBlank { "PATCH" }
        return if (source.kind == PatchSourceKind.FOLDER) {
            label
        } else {
            label.substringBeforeLast('.', label)
        }
    }

    private fun inTitleTree(path: String): Boolean = hasSegment(path, "4A3007D3")

    private fun hasSegment(path: String, wanted: String): Boolean =
        path.split('/').any { it.equals(wanted, ignoreCase = true) }

    private fun isStfsMagic(head: ByteArray): Boolean {
        if (head.size < 4) return false
        val magic = String(head, 0, 4, Charsets.ISO_8859_1)
        return magic == "CON " || magic == "LIVE" || magic == "PIRS"
    }

    /**
     * What a loose CPK contains, from its table of contents. The head
     * already read usually covers the table; when the header says it runs
     * further, read on a little — bounded, so classifying a numbered pack
     * never turns into extracting it. The stream is sequential and the
     * rest of the entry is skipped either way.
     */
    private fun looseVerdict(
        head: ByteArray,
        stream: InputStream,
        file: java.io.File?,
        entrySize: Long,
    ): Pair<PatchContentVerdict?, PatchContentDiagnostic?> {
        // A loose file on disk can be seeked, so a contents list
        // written at the end of the pack is read directly.
        if (file != null) {
            CpkToc.sample(file)?.let {
                return PatchContents.classifyPaths(it) to null
            }
        }
        var sample = head
        val location = CpkToc.tocLocation(head)
        val end = location?.let { it.first + it.second }
        if (location != null && location.first > MAX_TOC_SAMPLE) {
            // A loose pack in an archive is read through to its tail
            // window, however large it is: only the window is kept,
            // so the bound is the table size, not the pack size.
            if (entrySize > 0 && deepAllowed(entrySize) &&
                location.first + location.second <= entrySize
            ) {
                val keep = entrySize - location.first
                if (keep <= CpkToc.MAX_TOC_BYTES + STFS_BLOCK_SIZE) {
                    val (tail, total) = readTail(stream, head, keep, entrySize)
                    if (total == entrySize && tail.size.toLong() >= keep) {
                        val verdict = CpkToc.parseTocPacket(
                            tail.copyOfRange(0, location.second.toInt()),
                        )?.let { PatchContents.classifyPaths(it) }
                        if (verdict != null) return verdict to null
                    }
                }
            }
            return null to PatchContentDiagnostic(
                PatchContentDiagnostic.Kind.TOC_AT_END,
                arg = location.second / 1024,
            )
        }
        if (end != null && end > head.size && end <= MAX_TOC_SAMPLE) {
            sample = head + readUpTo(stream, (end - head.size).toInt())
        }
        var verdict = CpkToc.sample(sample)?.let {
            PatchContents.classifyPaths(it)
        }
        if (verdict == null && entrySize > 0 && deepAllowed(entrySize)) {
            // An unreadable table in a loose pack: read it through,
            // keeping head and tail windows, and search both for the
            // packet wherever the builder wrote it. Only the windows
            // are kept, so pack size does not bound this.
            val keep = minOf(entrySize, CpkToc.MAX_TOC_BYTES + 0x20)
            val (tail, total) = readTail(stream, sample, keep, entrySize)
            if (total == entrySize) {
                verdict = (CpkToc.searchPacket(sample, "TOC ")
                    ?: CpkToc.searchPacket(tail, "TOC ")
                    ?: CpkToc.searchPacket(sample, "ETOC")
                    ?: CpkToc.searchPacket(tail, "ETOC"))
                    ?.let { PatchContents.classifyPaths(it) }
            }
        }
        return verdict to if (verdict == null) {
            PatchContentDiagnostic(PatchContentDiagnostic.Kind.TOC_UNREADABLE)
        } else {
            null
        }
    }

    /**
     * Reads [stream] to its end, keeping only the last [keep] bytes
     * (seeded with [head], already read). Returns the tail window and
     * the entry's total length, so the caller can line the window up
     * against offsets from the entry's start.
     */
    private fun readTail(
        stream: InputStream,
        head: ByteArray,
        keep: Long,
        entrySize: Long,
    ): Pair<ByteArray, Long> {
        beginDeep(charge = entrySize > MAX_TAIL_CAPTURE_ENTRY)
        try {
        val window = ByteArrayOutputStream()
        window.write(head)
        var total = head.size.toLong()
        val buffer = ByteArray(COPY_BUFFER)
        while (true) {
            if (!deepContinue()) break
            val read = stream.read(buffer)
            if (read <= 0) break
            window.write(buffer, 0, read)
            total += read
            // Trim in chunks so a long entry does not copy per read.
            if (window.size() > keep + COPY_BUFFER * 4) {
                val bytes = window.toByteArray()
                window.reset()
                window.write(bytes, (bytes.size - keep).toInt(), keep.toInt())
            }
        }
        val bytes = window.toByteArray()
        val tail = if (bytes.size > keep) {
            bytes.copyOfRange((bytes.size - keep).toInt(), bytes.size)
        } else {
            bytes
        }
        return tail to total
        } finally {
            endDeep()
        }
    }

    private fun readUpTo(input: InputStream, limit: Int): ByteArray {
        val out = ByteArrayOutputStream(minOf(limit, COPY_BUFFER))
        val buffer = ByteArray(minOf(COPY_BUFFER, limit.coerceAtLeast(1)))
        var left = limit
        while (left > 0) {
            val read = input.read(buffer, 0, minOf(buffer.size, left))
            if (read <= 0) break
            out.write(buffer, 0, read)
            left -= read
        }
        return out.toByteArray()
    }

    private companion object {
        const val TITLE_ID = 0x4A3007D3L
        const val PREFIX_BYTES = 0x20000
        const val OUTSIDE_HEAD = 0x400

        /**
         * Most inner bytes read to sample one CPK's table of contents.
         * A face or kit pack with tens of thousands of inner files has
         * a table of several MB; 4 MB left most of a real pack unnamed.
         */
        const val MAX_TOC_SAMPLE = 16 * 1024 * 1024

        /**
         * Hard cap on CON bytes held while sampling one component,
         * wherever in the package it starts. Sequential archive reads
         * make this a decompression bound, not just a memory one.
         */
        const val MAX_CON_SAMPLE = 64 * 1024 * 1024

        /** Entry bytes read at a time when the block chain is unknown. */
        const val EXTEND_CHUNK = 1024 * 1024

        /** Inner bytes that always cover a CPK header packet. */
        const val CPK_HEADER_SAMPLE = 0x8000

        /**
         * Largest entry read through to capture a contents list at its
         * end. Most numbered components are far below this; the few
         * multi-gigabyte ones stay honestly unnamed until installed,
         * where seeking names them without decompressing anything.
         */
        const val MAX_TAIL_CAPTURE_ENTRY = 256L * 1024 * 1024
        const val TITLE_FIELD_END = 0x364
        const val MAX_SAVE_CON = 128L * 1024 * 1024
        const val MAX_DP_BYTES = 1024 * 1024
        const val MAX_DP_CON = 256L * 1024 * 1024
        val ACCEPTED_CONTENT_TYPES = setOf(0L, 1L, 2L)
        val JUNK_EXTENSIONS = setOf(
            "txt", "md", "jpg", "jpeg", "png", "gif", "mp4", "mkv", "avi",
            "mp3", "wav", "pdf", "html", "htm", "url", "nfo", "ini", "log",
        )
        const val COPY_BUFFER = 64 * 1024
        // 8 MB ticks still move smoothly on a multi-gigabyte entry
        // without posting thousands of UI updates per scan.
        const val PROGRESS_STEP_BYTES = 8L * 1024 * 1024

        /** Total deep-read naming budget per scan; see deepAllowed. */
        const val DEEP_BUDGET_MS = 600_000L
        const val CT_PROFILE = 0x10000L
        const val CT_CACHE = 0x40000L
        const val CT_TITLE_UPDATE = 0xB0000L
    }

    private class Sha256Sink : OutputStream() {
        private val digest = MessageDigest.getInstance("SHA-256")
        private val header = ByteArrayOutputStream()

        override fun write(b: Int) {
            digest.update(b.toByte())
            capture(byteArrayOf(b.toByte()))
        }

        override fun write(b: ByteArray, off: Int, len: Int) {
            digest.update(b, off, len)
            capture(b.copyOfRange(off, off + len))
        }

        private fun capture(bytes: ByteArray) {
            val remaining = SavePayloadParser.MIN_HEADER_BYTES - header.size()
            if (remaining > 0) header.write(bytes, 0, minOf(remaining, bytes.size))
        }

        fun digestHex(): String = digest.digest().toHex()

        fun headerBytes(): ByteArray = header.toByteArray()
    }

    private data class CpkCandidate(
        val innerName: String,
        val sourcePath: String,
        val outerSize: Long,
        val size: Long,
        val blocks: Int,
        val startBlock: Int,
        val consecutive: Boolean,
        val variant: Int,
        val loose: Boolean = false,
        val listed: Boolean = false,
        val priority: Int? = null,
        val verdict: PatchContentVerdict? = null,
        val diagnostic: PatchContentDiagnostic? = null,
    ) {
        fun toPlanned(listed: Boolean, priority: Int?): PlannedCpk = PlannedCpk(
            innerName = innerName,
            sourcePath = sourcePath,
            outerSize = outerSize,
            size = size,
            blocks = blocks,
            startBlock = startBlock,
            consecutive = consecutive,
            variant = variant,
            priority = priority,
            listed = listed,
            loose = loose,
            verdict = verdict,
            diagnostic = diagnostic,
        )
    }

    private data class DpCandidate(
        val sourcePath: String,
        val innerName: String,
        val size: Long,
        val sha256: String,
        val blocks: Int,
        val startBlock: Int,
        val consecutive: Boolean,
        val entries: List<DpFileListEntry>,
        val loose: Boolean = false,
        val needsFullRead: Boolean = false,
    ) {
        fun toPlanned(): PlannedDpFileList = PlannedDpFileList(
            sourcePath = sourcePath,
            innerName = innerName,
            size = size,
            sha256 = sha256,
            blocks = blocks,
            startBlock = startBlock,
            consecutive = consecutive,
            entries = entries,
            loose = loose,
        )
    }

    private data class SaveCandidate(
        val slot: SaveSlot,
        val sourcePath: String,
        val outerSize: Long,
        val outerSha256: String,
        val dataBinSize: Long,
        val dataBinSha256: String,
        val payload: SavePayload,
        val dataInfName: String?,
        val dataPngSize: Long?,
        val copies: List<String>,
    ) {
        fun toPlanned(): PlannedSave = PlannedSave(
            slot = slot,
            sourcePath = sourcePath,
            targetName = slot.targetName,
            outerSize = outerSize,
            outerSha256 = outerSha256,
            dataBinSize = dataBinSize,
            dataBinSha256 = dataBinSha256,
            payload = payload,
            dataInfName = dataInfName,
            dataPngSize = dataPngSize,
            copies = copies,
        )
    }
}

private fun sha256(bytes: ByteArray): String =
    MessageDigest.getInstance("SHA-256").digest(bytes).toHex()

private fun sha256File(file: File): String {
    val digest = MessageDigest.getInstance("SHA-256")
    file.inputStream().use { input ->
        val buffer = ByteArray(64 * 1024)
        while (true) {
            val read = input.read(buffer)
            if (read <= 0) break
            digest.update(buffer, 0, read)
        }
    }
    return digest.digest().toHex()
}
