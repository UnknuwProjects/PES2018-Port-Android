package com.pes2017.recomp.patch

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.security.MessageDigest
import java.util.Locale

/** One loose file to place inside a newly built CPK. */
data class CpkWriteEntry(
    val path: String,
    val size: Long,
    val open: () -> InputStream,
)

/**
 * Builds a small, uncompressed CRI CPK from loose files.
 *
 * This is the write side of the layout [CpkToc] reads and the layout the
 * disc's own packs use: a masked @UTF header packet, a masked @UTF TOC
 * packet, then each payload 2048-aligned. Payloads are stored, never
 * compressed (FileSize == ExtractSize, Codec 0), so a DDS/BIN the player
 * supplies lands byte for byte. Filler between packets and payloads is
 * zero; every extent is reached through the header/TOC offsets, so no
 * reader depends on filler contents.
 */
object CpkWriter {

    const val ALIGN = 2048L
    const val MAX_FILES = 10_000
    const val MAX_TOTAL_BYTES = 512L * 1024 * 1024

    private val EXTENSIONS = setOf(
        "dds", "bin", "model", "mtl", "png", "xml", "txt", "str",
        "gani", "anm", "usm", "awb", "acb", "hca", "wav", "mp3",
    )

    /** Normalises and validates an inner path, or throws with the reason. */
    fun validatePath(raw: String): String {
        val path = raw.replace('\\', '/').trim().trim('/')
        require(path.isNotEmpty()) { "empty inner path" }
        require(!path.contains("//")) { "bad inner path: $raw" }
        val parts = path.split('/')
        require(parts.size >= 2) {
            "inner path must include its folder, for example " +
                "common/character0/model/character/ball/ball000/ball.dds: $raw"
        }
        require(parts[0].equals("common", ignoreCase = true)) {
            "inner path must start with common/: $raw"
        }
        for (part in parts) {
            require(part.isNotEmpty() && part != "." && part != "..") {
                "bad inner path: $raw"
            }
            require(part.all { it.code in 0x21..0x7E }) {
                "inner path must use plain ASCII letters: $raw"
            }
        }
        val ext = parts.last().substringAfterLast('.', "").lowercase(Locale.US)
        require(ext in EXTENSIONS) { "unsupported file type .$ext: $raw" }
        return "common/" + parts.drop(1).joinToString("/")
    }

    /** Validates the whole set before anything is written. */
    fun validate(entries: List<CpkWriteEntry>): List<CpkWriteEntry> {
        require(entries.isNotEmpty()) { "no files selected" }
        require(entries.size <= MAX_FILES) { "too many files: ${entries.size}" }
        val seen = HashSet<String>()
        var total = 0L
        val checked = entries.map { entry ->
            val path = validatePath(entry.path)
            require(seen.add(path.lowercase(Locale.US))) {
                "duplicate inner path: $path"
            }
            require(entry.size in 1..0xFFFF_FFFFL) {
                "bad file size ${entry.size}: $path"
            }
            total += entry.size
            require(total <= MAX_TOTAL_BYTES) {
                "custom patch is over ${MAX_TOTAL_BYTES / 1024 / 1024} MB"
            }
            if (path.endsWith(".dds", ignoreCase = true)) {
                val magic = entry.open().use { input ->
                    val head = ByteArray(4)
                    var read = 0
                    while (read < 4) {
                        val n = input.read(head, read, 4 - read)
                        if (n <= 0) break
                        read += n
                    }
                    if (read == 4) String(head, Charsets.ISO_8859_1) else ""
                }
                require(magic == "DDS ") { "not a DDS file: $path" }
            }
            entry.copy(path = path)
        }
        return checked.sortedBy { it.path.lowercase(Locale.US) }
    }

    /**
     * Writes [entries] to [target] (a temp file the caller renames) and
     * verifies the result by reading its TOC back and hashing every
     * payload against a fresh read of the source.
     */
    fun write(entries: List<CpkWriteEntry>, target: File) {
        val files = validate(entries)
        val header = headerTable(files)
        val headerPacket = packet("CPK ", buildUtf(header))
        val tocOffset = align(headerPacket.size.toLong())
        // TOC size depends on offsets only through fixed-width fields,
        // so one pass with provisional offsets gives the true size.
        val tocPacket = packet("TOC ", buildUtf(tocTable(files, tocOffset, 0)))
        val contentOffset = align(tocOffset + tocPacket.size)
        val finalHeader = headerTable(files, tocOffset, tocPacket.size.toLong(), contentOffset)
        val finalHeaderPacket = packet("CPK ", buildUtf(finalHeader))
        require(finalHeaderPacket.size <= tocOffset) { "header overruns TOC" }
        val finalTocPacket = packet(
            "TOC ",
            buildUtf(tocTable(files, tocOffset, contentOffset)),
        )
        require(finalTocPacket.size == tocPacket.size) { "TOC size changed" }

        target.parentFile?.mkdirs()
        FileOutputStream(target).use { out ->
            out.write(finalHeaderPacket)
            out.pad(tocOffset - finalHeaderPacket.size)
            out.write(finalTocPacket)
            out.pad(contentOffset - tocOffset - finalTocPacket.size)
            var pos = contentOffset
            files.forEachIndexed { index, entry ->
                val written = entry.open().use { it.copyTo(out) }
                require(written == entry.size) {
                    "${entry.path}: source changed while building " +
                        "($written of ${entry.size} bytes)"
                }
                pos += written
                if (index != files.lastIndex) {
                    val next = align(pos)
                    out.pad(next - pos)
                    pos = next
                }
            }
            out.fd.sync()
        }
        verify(files, target)
    }

    /** Reads the built CPK back: TOC paths, sizes and payload hashes. */
    fun verify(entries: List<CpkWriteEntry>, file: File) {
        val files = validate(entries)
        val sampled = CpkToc.sample(file)
            ?: throw IllegalStateException("built CPK table cannot be read back")
        require(sampled.map { it.path } == files.map { it.path }) {
            "built CPK table does not match the selected files"
        }
        require(sampled.map { it.size } == files.map { it.size }) {
            "built CPK sizes do not match the selected files"
        }
        // Hash each payload at its TOC offset against the source.
        val head = ByteArray(0x8000)
        file.inputStream().use { it.read(head) }
        val info = CpkToc.headerInfo(head)
            ?: throw IllegalStateException("built CPK header cannot be read back")
        val base = minOf(info.tocOffset, info.contentOffset)
        var pos = info.contentOffset
        java.io.RandomAccessFile(file, "r").use { raf ->
            for (entry in files) {
                require(pos - base >= 0) { "bad payload offset" }
                raf.seek(pos)
                val digest = MessageDigest.getInstance("SHA-256")
                var left = entry.size
                val buffer = ByteArray(64 * 1024)
                while (left > 0) {
                    val n = raf.read(buffer, 0, minOf(buffer.size.toLong(), left).toInt())
                    require(n > 0) { "${entry.path}: short read in built CPK" }
                    digest.update(buffer, 0, n)
                    left -= n
                }
                val source = MessageDigest.getInstance("SHA-256")
                entry.open().use { input ->
                    while (true) {
                        val n = input.read(buffer)
                        if (n <= 0) break
                        source.update(buffer, 0, n)
                    }
                }
                require(digest.digest().contentEquals(source.digest())) {
                    "${entry.path}: payload differs in built CPK"
                }
                pos = align(pos + entry.size)
            }
        }
    }

    private fun align(value: Long): Long =
        ((value + ALIGN - 1) / ALIGN) * ALIGN

    private fun OutputStream.pad(count: Long) {
        val zeros = ByteArray(8192)
        var left = count
        while (left > 0) {
            val n = minOf(left, zeros.size.toLong()).toInt()
            write(zeros, 0, n)
            left -= n
        }
    }

    private fun headerTable(
        files: List<CpkWriteEntry>,
        tocOffset: Long = ALIGN,
        tocSize: Long = 0,
        contentOffset: Long = 2 * ALIGN,
    ): UtfTable {
        var pos = contentOffset
        for (entry in files) pos = align(pos + entry.size)
        val contentSize = pos - contentOffset
        val total = files.sumOf { it.size }
        fun col(name: String, type: Int, store: Int, const: Any? = null) =
            UtfColumn(name, type, store, const)
        val columns = listOf(
            col("UpdateDateTime", 6, STORE_ROW),
            col("FileSize", 6, STORE_NONE),
            col("ContentOffset", 6, STORE_ROW),
            col("ContentSize", 6, STORE_ROW),
            col("TocOffset", 6, STORE_ROW),
            col("TocSize", 6, STORE_ROW),
            col("TocCrc", 4, STORE_NONE),
            col("EtocOffset", 6, STORE_NONE),
            col("EtocSize", 6, STORE_NONE),
            col("ItocOffset", 6, STORE_NONE),
            col("ItocSize", 6, STORE_NONE),
            col("ItocCrc", 4, STORE_NONE),
            col("GtocOffset", 6, STORE_NONE),
            col("GtocSize", 6, STORE_NONE),
            col("GtocCrc", 4, STORE_NONE),
            col("EnabledPackedSize", 6, STORE_ROW),
            col("EnabledDataSize", 6, STORE_ROW),
            col("TotalDataSize", 6, STORE_NONE),
            col("Tocs", 4, STORE_NONE),
            col("Files", 4, STORE_ROW),
            col("Groups", 4, STORE_ROW),
            col("Attrs", 4, STORE_ROW),
            col("TotalFiles", 4, STORE_NONE),
            col("Directories", 4, STORE_NONE),
            col("Updates", 4, STORE_NONE),
            col("Version", 2, STORE_ROW),
            col("Revision", 2, STORE_ROW),
            col("Align", 2, STORE_ROW),
            col("Sorted", 2, STORE_ROW),
            col("EID", 2, STORE_NONE),
            col("CpkMode", 4, STORE_ROW),
            col("Tvers", 0xA, STORE_ROW),
            col("Comment", 0xA, STORE_NONE),
            col("Codec", 4, STORE_ROW),
            col("DpkItoc", 4, STORE_ROW),
        )
        val row = mapOf<String, Any>(
            "UpdateDateTime" to 0L,
            "ContentOffset" to contentOffset,
            "ContentSize" to contentSize,
            "TocOffset" to tocOffset,
            "TocSize" to tocSize,
            "EnabledPackedSize" to 2 * total,
            "EnabledDataSize" to 2 * total,
            "Files" to files.size.toLong(),
            "Groups" to 0L,
            "Attrs" to 0L,
            "Version" to 7L,
            "Revision" to 0L,
            "Align" to ALIGN,
            "Sorted" to 1L,
            "CpkMode" to 1L,
            "Tvers" to "CPKMC2.21.10, DLL3.00.00",
            "Codec" to 0L,
            "DpkItoc" to 0L,
        )
        return UtfTable("CpkHeader", columns, listOf(row))
    }

    private fun tocTable(
        files: List<CpkWriteEntry>,
        tocOffset: Long,
        contentOffset: Long,
    ): UtfTable {
        val base = minOf(tocOffset, contentOffset)
        var pos = contentOffset
        val rows = files.mapIndexed { index, entry ->
            val dir = entry.path.substringBeforeLast('/')
            val name = entry.path.substringAfterLast('/')
            val row = mapOf<String, Any>(
                "DirName" to dir,
                "FileName" to name,
                "FileSize" to entry.size,
                "ExtractSize" to entry.size,
                "FileOffset" to (pos - base),
                "ID" to index.toLong(),
                "UserString" to "<NULL>",
            )
            pos = align(pos + entry.size)
            row
        }
        return UtfTable(
            "CpkTocInfo",
            listOf(
                UtfColumn("DirName", 0xA, STORE_ROW),
                UtfColumn("FileName", 0xA, STORE_ROW),
                UtfColumn("FileSize", 4, STORE_ROW),
                UtfColumn("ExtractSize", 4, STORE_ROW),
                UtfColumn("FileOffset", 6, STORE_ROW),
                UtfColumn("ID", 4, STORE_ROW),
                UtfColumn("UserString", 0xA, STORE_CONST, "<NULL>"),
            ),
            rows,
        )
    }

    private fun packet(magic: String, table: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        out.write(magic.toByteArray(Charsets.ISO_8859_1))
        out.writeLe32(0)
        out.writeLe32(table.size.toLong())
        out.writeLe32(0)
        out.write(mask(table))
        return out.toByteArray()
    }

    private fun mask(data: ByteArray): ByteArray {
        var m = 0x655F
        return ByteArray(data.size) { i ->
            val value = (data[i].toInt() xor (m and 0xFF)).toByte()
            m = (m * 0x4115) and 0xFFFF
            value
        }
    }

    private data class UtfColumn(
        val name: String,
        val type: Int,
        val store: Int,
        val const: Any? = null,
    )

    private data class UtfTable(
        val name: String,
        val columns: List<UtfColumn>,
        val rows: List<Map<String, Any>>,
    )

    private const val STORE_NONE = 0x10
    private const val STORE_CONST = 0x30
    private const val STORE_ROW = 0x50

    private fun buildUtf(table: UtfTable): ByteArray {
        val pool = ByteArrayOutputStream()
        val offsets = HashMap<String, Int>()
        fun intern(value: String): Int = offsets.getOrPut(value) {
            val at = pool.size()
            pool.write(value.toByteArray(Charsets.UTF_8))
            pool.write(0)
            at
        }
        intern("<NULL>")
        val nameOffset = intern(table.name)
        val schema = ByteArrayOutputStream()
        for (column in table.columns) {
            schema.write(column.store or column.type)
            schema.writeBe32(intern(column.name).toLong())
            if (column.store == STORE_CONST) {
                writeValue(schema, column.type, column.const, ::intern)
            }
        }
        val rowChunks = table.rows.map { row ->
            val chunk = ByteArrayOutputStream()
            for (column in table.columns) {
                if (column.store != STORE_ROW) continue
                writeValue(chunk, column.type, row[column.name], ::intern)
            }
            chunk.toByteArray()
        }
        val rowLength = rowChunks.firstOrNull()?.size ?: 0
        require(rowChunks.all { it.size == rowLength }) { "ragged @UTF rows" }
        val rowsOffset = 24 + schema.size()
        val stringOffset = rowsOffset + rowChunks.sumOf { it.size }
        val poolBytes = pool.toByteArray()
        val dataOffset = stringOffset + poolBytes.size
        val pad = (-dataOffset) % 8
        val size = dataOffset + pad
        val out = ByteArrayOutputStream()
        out.write("@UTF".toByteArray(Charsets.ISO_8859_1))
        out.writeBe32(size.toLong())
        out.write(0)
        out.write(0)
        out.writeBe16(rowsOffset)
        out.writeBe32(stringOffset.toLong())
        out.writeBe32((dataOffset + pad).toLong())
        out.writeBe32(nameOffset.toLong())
        out.writeBe16(table.columns.size)
        out.writeBe16(rowLength)
        out.writeBe32(table.rows.size.toLong())
        out.write(schema.toByteArray())
        rowChunks.forEach { out.write(it) }
        out.write(poolBytes)
        repeat(pad) { out.write(0) }
        return out.toByteArray()
    }

    private fun writeValue(
        out: ByteArrayOutputStream,
        type: Int,
        value: Any?,
        intern: (String) -> Int,
    ) {
        when (type) {
            0, 1 -> out.write((value as Number).toInt())
            2, 3 -> out.writeBe16((value as Number).toInt())
            4, 5 -> out.writeBe32((value as Number).toLong())
            6, 7 -> out.writeBe64((value as Number).toLong())
            0xA -> out.writeBe32(intern(value as String).toLong())
            else -> throw IllegalArgumentException("unsupported @UTF type $type")
        }
    }

    private fun ByteArrayOutputStream.writeBe16(value: Int) {
        write(value ushr 8)
        write(value)
    }

    private fun ByteArrayOutputStream.writeBe32(value: Long) {
        write((value ushr 24).toInt())
        write((value ushr 16).toInt())
        write((value ushr 8).toInt())
        write(value.toInt())
    }

    private fun ByteArrayOutputStream.writeBe64(value: Long) {
        for (shift in 56 downTo 0 step 8) write((value ushr shift).toInt())
    }

    private fun ByteArrayOutputStream.writeLe32(value: Long) {
        write(value.toInt())
        write((value ushr 8).toInt())
        write((value ushr 16).toInt())
        write((value ushr 24).toInt())
    }
}
