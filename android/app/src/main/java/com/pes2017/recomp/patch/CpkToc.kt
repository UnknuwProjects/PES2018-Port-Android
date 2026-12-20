package com.pes2017.recomp.patch

import java.io.File
import java.io.RandomAccessFile

/** One file inside a CPK, from its table of contents. */
data class CpkInnerFile(
    val path: String,
    val size: Long,
    /** Stored bytes in the CPK; smaller than [extractSize] when compressed. */
    val storedSize: Long = size,
    val extractSize: Long = size,
    /** FileOffset column, relative to min(TocOffset, ContentOffset). */
    val offset: Long = -1,
)

/** Where a CPK's tables sit, from its header packet. */
data class CpkHeaderInfo(
    val tocOffset: Long,
    val tocSize: Long,
    val etocOffset: Long,
    val etocSize: Long,
    val files: Long,
    val contentOffset: Long,
)

/**
 * Reads a CPK's table of contents — the inner file paths and sizes — from
 * the head bytes alone.
 *
 * Patch packs often name their CPKs by number (`01-ELITTEE_SOOCCER.cpk`),
 * which says nothing about what is inside. The TOC does: a kit pack lists
 * `.../uniform/team/...`, a menu pack `common/menu/...`. CRI puts the TOC
 * right after the header packet, so the prefix the scanner already reads
 * usually covers it; when it does not, [tocEnd] says how much more would
 * be needed and the caller decides whether that is worth reading. Nothing
 * here extracts payload, and every offset is bounds-checked: a malformed
 * or truncated table reads as null, never as a guess.
 */
object CpkToc {

    /** Largest TOC worth sampling; a face pack's is the biggest real one. */
    const val MAX_TOC_BYTES = 16L * 1024 * 1024

    private const val MAX_COLUMNS = 64
    private const val MAX_ROWS = 300_000

    /**
     * The end offset of the TOC, when [head] holds a readable CPK header.
     * Null when the header is absent, malformed, or claims a TOC larger
     * than [MAX_TOC_BYTES] (not worth sampling).
     */
    fun tocEnd(head: ByteArray): Long? {
        val (tocOffset, tocSize) = tocLocation(head) ?: return null
        return tocOffset + tocSize
    }

    /**
     * Where the TOC sits and how large it is, when the header reads.
     * Community builders often write the TOC last, after the content,
     * so the offset can sit near the end of a multi-gigabyte pack while
     * the table itself is small; the two numbers must not be confused
     * (an end offset reported as a table size reads as gigabytes).
     */
    fun tocLocation(head: ByteArray): Pair<Long, Long>? {
        val (tocOffset, tocSize) = header(head) ?: return null
        if (tocOffset < 0 || tocSize <= 0 || tocSize > MAX_TOC_BYTES) return null
        return tocOffset to tocSize
    }

    /**
     * The inner files, when [head] covers the whole TOC. Null when the
     * TOC sits past the sampled bytes or does not parse.
     */
    fun sample(head: ByteArray): List<CpkInnerFile>? {
        val info = headerInfo(head) ?: return null
        val (tocOffset, tocSize) = info.tocOffset to info.tocSize
        if (tocSize in 1..MAX_TOC_BYTES && tocOffset + tocSize <= head.size) {
            parseTocPacket(head.copyOfRange(tocOffset.toInt(), (tocOffset + tocSize).toInt()))
                ?.let { return it }
        }
        // Some builders zero TocOffset, point it at the content, or
        // write the packet at an unaligned offset. Find the packet by
        // its magic instead of trusting the offset blindly.
        searchPacket(head, "TOC ")?.let { return it }
        // The TOC is written after the content, but the extended table
        // is not always with it: when ETOC sits in the sampled head its
        // directory rows name the same inner paths, one row per file.
        return etocSample(head, info) ?: searchPacket(head, "ETOC")
    }

    /** Directory rows of an ETOC packet inside [head], if it is there. */
    private fun etocSample(
        head: ByteArray,
        info: CpkHeaderInfo,
    ): List<CpkInnerFile>? {
        val offset = info.etocOffset
        val size = info.etocSize
        if (offset <= 0 || size <= 0 || size > MAX_TOC_BYTES) return null
        if (offset + size > head.size) return null
        return parseEtoc(
            head.copyOfRange(offset.toInt(), (offset + size).toInt()),
        )
    }

    /** One ETOC packet: `ETOC` plus twelve bytes, then its @UTF. */
    fun parseEtoc(packet: ByteArray): List<CpkInnerFile>? {
        if (packet.size < 0x20) return null
        if (String(packet, 0, 4, Charsets.ISO_8859_1) != "ETOC") return null
        val rows = packetRows(packet) ?: return null
        // ETOC carries no file sizes, so each row votes by count: a
        // directory repeated per file weighs as its file count.
        val files = rows.mapNotNull { row ->
            val dir = (text(row, "LocalDir") ?: text(row, "DirName"))
                ?.trim('/') ?: return@mapNotNull null
            if (dir.isEmpty()) null else CpkInnerFile("$dir/", 1L)
        }
        return files.ifEmpty { null }
    }

    /**
     * Finds a `TOC `/`ETOC` packet anywhere in [bytes] and parses the
     * first candidate whose rows look like inner files. Builders place
     * these packets at unaligned offsets, after the content, and with
     * header fields that do not point at them; the magic plus a table
     * that parses is stronger evidence than the offset. A candidate
     * whose rows carry control characters or no file name is payload
     * that happens to contain the magic, and is passed over.
     */
    fun searchPacket(bytes: ByteArray, magic: String): List<CpkInnerFile>? {
        if (bytes.size < 0x20) return null
        val needle = magic.toByteArray(Charsets.ISO_8859_1)
        var at = 0
        while (at + 4 <= bytes.size) {
            if (bytes[at] == needle[0] && bytes[at + 1] == needle[1] &&
                bytes[at + 2] == needle[2] && bytes[at + 3] == needle[3]
            ) {
                val end = minOf(bytes.size.toLong(), at + MAX_TOC_BYTES + 0x20)
                val packet = bytes.copyOfRange(at, end.toInt())
                val files = if (magic == "ETOC") {
                    parseEtoc(packet)
                } else {
                    parseTocPacket(packet)
                }
                if (files != null && files.all { file ->
                        file.path.isNotEmpty() &&
                            file.path.none { it.code < 0x20 }
                    }
                ) {
                    return files
                }
            }
            at++
        }
        return null
    }

    /**
     * The inner files of an installed CPK, by seeking straight to its TOC.
     * Only the header and the TOC are read, however large the pack is.
     */
    fun sample(file: File): List<CpkInnerFile>? {
        return try {
            RandomAccessFile(file, "r").use { raf ->
                val head = ByteArray(minOf(raf.length(), HEAD_BYTES.toLong()).toInt())
                raf.readFully(head)
                val info = headerInfo(head) ?: return null
                fun seekPacket(offset: Long, size: Long): ByteArray? {
                    if (size <= 0 || size > MAX_TOC_BYTES) return null
                    if (offset < 0 || offset + size > raf.length()) return null
                    val packet = ByteArray(size.toInt())
                    raf.seek(offset)
                    raf.readFully(packet)
                    return packet
                }
                seekPacket(info.tocOffset, info.tocSize)
                    ?.let { parseTocPacket(it) }?.let { return it }
                seekPacket(info.etocOffset, info.etocSize)
                    ?.let { parseEtoc(it) }?.let { return it }
                searchPacket(head, "TOC ") ?: searchPacket(head, "ETOC")
            }
        } catch (_: Exception) {
            null
        }
    }

    private const val HEAD_BYTES = 0x8000

    /** TocOffset and TocSize from the header packet's @UTF table. */
    private fun header(head: ByteArray): Pair<Long, Long>? =
        headerInfo(head)?.let { it.tocOffset to it.tocSize }

    /**
     * The header packet's table locations. Besides the TOC, builders
     * write an extended table (ETOC, directory rows) and sometimes an
     * ID table; the ETOC does not always sit with a TOC written last,
     * so it is worth knowing where each one is.
     */
    fun headerInfo(head: ByteArray): CpkHeaderInfo? {
        if (head.size < 0x20) return null
        if (String(head, 0, 4, Charsets.ISO_8859_1) != "CPK ") return null
        // The packet header is sixteen bytes in CRI's layout; some
        // builders pad it differently, so try the plausible @UTF
        // placements and take the first that names a TOC.
        for (base in UTF_BASES) {
            val row = utfRows(head, base)?.firstOrNull() ?: continue
            val tocOffset = number(row, "TocOffset") ?: continue
            val tocSize = number(row, "TocSize") ?: continue
            if (tocOffset < 0 || tocSize <= 0) continue
            return CpkHeaderInfo(
                tocOffset = tocOffset,
                tocSize = tocSize,
                etocOffset = number(row, "EtocOffset") ?: 0L,
                etocSize = number(row, "EtocSize") ?: 0L,
                files = number(row, "Files") ?: 0L,
                contentOffset = number(row, "ContentOffset") ?: 0L,
            )
        }
        return null
    }

    private val UTF_BASES = intArrayOf(0x10, 0x20, 0x08, 0x18, 0x28, 0x30, 0x38)

    private const val HEADER_UTF_OFFSET = 0x10

    /** Rows of the TOC packet: `TOC ` plus twelve bytes, then its @UTF. */
    fun parseTocPacket(packet: ByteArray): List<CpkInnerFile>? {
        if (packet.size < 0x20) return null
        if (String(packet, 0, 4, Charsets.ISO_8859_1) != "TOC ") return null
        val rows = packetRows(packet) ?: return null
        val files = ArrayList<CpkInnerFile>(rows.size)
        for (row in rows) {
            val name = text(row, "FileName") ?: text(row, "Filename")
                ?: text(row, "Name") ?: continue
            if (name.isEmpty()) continue
            val dir = (text(row, "DirName") ?: text(row, "LocalDir"))
                ?.trim('/') ?: ""
            val stored = number(row, "FileSize") ?: 0L
            val extract = number(row, "ExtractSize") ?: 0L
            files.add(
                CpkInnerFile(
                    path = if (dir.isEmpty()) name else "$dir/$name",
                    size = maxOf(stored, extract, 0L),
                    storedSize = stored,
                    extractSize = extract,
                    offset = number(row, "FileOffset") ?: -1L,
                ),
            )
        }
        return files.ifEmpty { null }
    }

    /** A numeric column, whatever integer width the builder used. */
    private fun number(row: Map<String, Any>, name: String): Long? {
        val value = row.entries.firstOrNull {
            it.key.equals(name, ignoreCase = true)
        }?.value ?: return null
        return when (value) {
            is Long -> value
            is Double -> value.toLong()
            else -> null
        }
    }

    private fun text(row: Map<String, Any>, name: String): String? =
        row.entries.firstOrNull {
            it.key.equals(name, ignoreCase = true)
        }?.value as? String

    /**
     * Rows of a packet's @UTF table, wherever in the first bytes the
     * builder put it. The standard placement is sixteen bytes in;
     * variants pad the packet header differently, so the plain or
     * masked @UTF magic is located first and only that base is parsed.
     */
    private fun packetRows(packet: ByteArray): List<Map<String, Any>>? {
        for (base in UTF_BASES) {
            utfRows(packet, base)?.let { return it }
        }
        val limit = minOf(packet.size - 4, 0x80)
        for (base in 4..limit) {
            if (isUtfMagic(packet, base) || isMaskedUtfMagic(packet, base)) {
                utfRows(packet, base)?.let { return it }
            }
        }
        return null
    }

    /** The @UTF magic under CRI's mask, as it sits in the packet. */
    private fun isMaskedUtfMagic(data: ByteArray, base: Int): Boolean {
        if (base + 4 > data.size) return false
        var m = 0x655F
        for (i in 0 until 4) {
            val plain = "@UTF"[i].code xor (m and 0xFF)
            if (data[base + i].toInt() and 0xFF != plain) return false
            m = (m * 0x4115) and 0xFFFF
        }
        return true
    }

    /**
     * Parses one @UTF table at [base], masked or plain. Values come back
     * as Long, Double or String; anything out of bounds is null.
     */
    private fun utfRows(data: ByteArray, base: Int): List<Map<String, Any>>? {
        if (base < 0 || base + 8 > data.size) return null
        var table = data
        if (!isUtfMagic(table, base)) {
            table = data.copyOf()
            unmask(table, base)
            if (!isUtfMagic(table, base)) return null
        }
        val declared = be32(table, base + 4) ?: return null
        // The table body follows the size field. Some builders count
        // the magic and size fields in the declared size, overshooting
        // the packet by a few bytes; clamp to what was sampled and let
        // the column/row bounds below judge the rest.
        val t = base + 8
        if (declared < 24) return null
        // Builders disagree on whether the declared size counts the
        // magic and size fields; allow those eight bytes either way
        // instead of cutting the string pool short.
        val size = minOf(declared + 8, (table.size - t).toLong())
        if (size < 24) return null
        val rowsOff = be16(table, t + 2) ?: return null
        val strOff = be32(table, t + 4) ?: return null
        val dataOff = be32(table, t + 8) ?: return null
        val columnCount = be16(table, t + 16) ?: return null
        val rowLength = be16(table, t + 18) ?: return null
        val rowCount = be32(table, t + 20) ?: return null
        if (columnCount > MAX_COLUMNS || rowCount > MAX_ROWS) return null
        if (rowsOff > size || strOff > size || dataOff > size) return null

        val utf16 = (table[t + 1].toInt() and 0xFF) == 1
        fun string(offset: Long): String? {
            val start = t + strOff + offset
            if (offset < 0 || start < t || start >= t + size) return null
            if (utf16) {
                var end = start.toInt()
                while (end + 1 < t + size &&
                    !(table[end] == 0.toByte() && table[end + 1] == 0.toByte())
                ) {
                    end += 2
                }
                if (end + 1 >= t + size) return null
                return String(
                    table, start.toInt(), end - start.toInt(),
                    Charsets.UTF_16BE,
                )
            }
            var end = start.toInt()
            while (end < t + size && table[end] != 0.toByte()) end++
            if (end >= t + size) return null
            return String(table, start.toInt(), end - start.toInt(), Charsets.UTF_8)
        }

        // Column descriptors: a flags byte, a name, and for constant
        // columns the value itself.
        data class Column(val name: String, val type: Int, val store: Int, val const: Any?)
        val columns = ArrayList<Column>(columnCount)
        var p = t + 24
        repeat(columnCount) {
            if (p + 5 > t + size) return null
            val flags = table[p].toInt() and 0xFF
            p++
            val nameOffset = be32(table, p) ?: return null
            p += 4
            val name = string(nameOffset) ?: return null
            val type = flags and 0x0F
            val store = flags and 0xF0
            var const: Any? = null
            if (store == STORE_CONST) {
                val (value, next) = readValue(table, p, type, t, size, ::string)
                    ?: return null
                const = value
                p = next
            }
            columns.add(Column(name, type, store, const))
        }

        // Some builders leave the row length zero or short; the
        // per-row columns' own widths are the floor either way.
        val rowWidth = columns.filter { it.store == STORE_ROW }
            .sumOf { valueWidth(it.type) ?: return null }
        val stride = maxOf(rowLength, rowWidth)
        if (stride <= 0 && rowCount > 0) return null
        val rows = ArrayList<Map<String, Any>>(rowCount.toInt())
        for (r in 0 until rowCount.toInt()) {
            var q = t + rowsOff.toInt() + r * stride
            if (q < t || q + stride > t + size) return null
            val row = HashMap<String, Any>()
            for (column in columns) {
                when (column.store) {
                    STORE_ROW -> {
                        val (value, next) = readValue(table, q, column.type, t, size, ::string)
                            ?: return null
                        if (value != null) row[column.name] = value
                        q = next
                    }
                    STORE_CONST -> column.const?.let { row[column.name] = it }
                    else -> Unit // zero/absent storage: no value
                }
            }
            rows.add(row)
        }
        return rows
    }

    private const val STORE_CONST = 0x30
    private const val STORE_ROW = 0x50

    private fun valueWidth(type: Int): Int? = when (type) {
        0, 1 -> 1
        2, 3 -> 2
        4, 5, 8, 0xA -> 4
        6, 7, 9, 0xB -> 8
        else -> null
    }

    /** One typed value at [at]; returns it and the offset after it. */
    private fun readValue(
        table: ByteArray,
        at: Int,
        type: Int,
        t: Int,
        size: Long,
        string: (Long) -> String?,
    ): Pair<Any?, Int>? {
        fun bytes(count: Int): Long? {
            if (at < t || at + count > t + size) return null
            var value = 0L
            for (i in 0 until count) {
                value = (value shl 8) or (table[at + i].toLong() and 0xFF)
            }
            return value
        }
        return when (type) {
            0, 1 -> bytes(1)?.let { it to at + 1 }
            2, 3 -> bytes(2)?.let { it to at + 2 }
            4, 5 -> bytes(4)?.let { it to at + 4 }
            6, 7 -> bytes(8)?.let { it to at + 8 }
            8 -> bytes(4)?.let {
                java.lang.Float.intBitsToFloat(it.toInt()).toDouble() to at + 4
            }
            9 -> bytes(8)?.let {
                java.lang.Double.longBitsToDouble(it) to at + 8
            }
            0xA -> {
                val offset = bytes(4) ?: return null
                val value = string(offset) ?: return null
                value to at + 4
            }
            0xB -> bytes(8)?.let { null to at + 8 } // blob: skipped, not read
            else -> null
        }
    }

    private fun isUtfMagic(data: ByteArray, base: Int): Boolean =
        base + 4 <= data.size &&
            String(data, base, 4, Charsets.ISO_8859_1) == "@UTF"

    /** CRI's @UTF obfuscation: a running multiplier keystream. */
    private fun unmask(data: ByteArray, base: Int) {
        var m = 0x655F
        for (i in base until data.size) {
            data[i] = (data[i].toInt() xor (m and 0xFF)).toByte()
            m = (m * 0x4115) and 0xFFFF
        }
    }

    private fun be16(data: ByteArray, at: Int): Int? {
        if (at < 0 || at + 2 > data.size) return null
        return ((data[at].toInt() and 0xFF) shl 8) or (data[at + 1].toInt() and 0xFF)
    }

    private fun be32(data: ByteArray, at: Int): Long? {
        if (at < 0 || at + 4 > data.size) return null
        var value = 0L
        for (i in 0 until 4) {
            value = (value shl 8) or (data[at + i].toLong() and 0xFF)
        }
        return value
    }
}
