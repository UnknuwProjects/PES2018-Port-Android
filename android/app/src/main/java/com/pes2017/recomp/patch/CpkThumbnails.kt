package com.pes2017.recomp.patch

import java.io.File
import java.io.RandomAccessFile
import java.util.Locale

/** One preview image lifted from inside a CPK, before install/enable. */
data class CpkThumbnail(
    val path: String,
    val bytes: ByteArray,
) {
    override fun equals(other: Any?): Boolean =
        other is CpkThumbnail && path == other.path && bytes.contentEquals(other.bytes)
    override fun hashCode(): Int = 31 * path.hashCode() + bytes.contentHashCode()
}

/**
 * Preview thumbnails from a CPK's own contents.
 *
 * Candidates are the images a player recognises: the game's thumbnail
 * trees first, then emblems, ball/kit/face/menu textures. Only stored
 * (uncompressed) entries are lifted — a CRI-compressed entry is skipped
 * rather than guessed at — and each image is capped, so previewing a
 * multi-gigabyte pack reads a few hundred kilobytes by seeking.
 */
object CpkThumbnails {

    const val MAX_THUMBNAILS = 4
    const val MAX_IMAGE_BYTES = 512 * 1024

    /** Kept candidates: enough spares when a payload is not in hand. */
    const val MAX_CANDIDATES = 16

    private val IMAGE_EXTENSIONS = setOf("png", "jpg", "jpeg", "dds")
    private val EMBLEM_NAMES = setOf("64.png", "128.png", "256.png")

    /**
     * Candidate inner files, best preview first, capped at
     * [MAX_CANDIDATES]. One pass keeping only the best few: a pack's
     * contents list can name tens of thousands of images, and sorting
     * them all — ranking each one again per comparison — cost more
     * scan time than reading the pack did (beta-929c8b5: the naming
     * budget expired with 20 of 36 components still unknown).
     */
    fun candidates(files: List<CpkInnerFile>): List<CpkInnerFile> {
        val best = ArrayList<Pair<Int, CpkInnerFile>>(MAX_CANDIDATES + 1)
        for (file in files) {
            if (file.offset < 0 ||
                file.storedSize !in 1..MAX_IMAGE_BYTES ||
                file.storedSize != file.extractSize
            ) {
                continue
            }
            val ext = file.path.substringAfterLast('.', "")
                .lowercase(Locale.US)
            if (ext !in IMAGE_EXTENSIONS || isNormalMap(file.path)) {
                continue
            }
            val ranked = rank(file.path) to file
            var at = best.size
            while (at > 0 && isBetter(ranked, best[at - 1])) at--
            if (at < MAX_CANDIDATES) {
                best.add(at, ranked)
                if (best.size > MAX_CANDIDATES) {
                    best.removeAt(best.lastIndex)
                }
            }
        }
        return best.map { it.second }
    }

    private fun isBetter(
        a: Pair<Int, CpkInnerFile>,
        b: Pair<Int, CpkInnerFile>,
    ): Boolean =
        a.first < b.first ||
            (a.first == b.first &&
                a.second.path.lowercase(Locale.US) <
                b.second.path.lowercase(Locale.US))

    private fun isNormalMap(path: String): Boolean {
        val name = path.substringAfterLast('/').lowercase(Locale.US)
        return "_n.dds" in name || "_nrm" in name || "_normal" in name ||
            "_sr.dds" in name || "_spec" in name || "_rough" in name
    }

    private fun rank(path: String): Int {
        val p = path.lowercase(Locale.US)
        return when {
            "/thumbnail/" in p -> 0
            p.substringAfterLast('/') in EMBLEM_NAMES -> 1
            "/emblem" in p || "/badge/" in p || "/render/symbol/" in p -> 2
            "/model/ball/" in p && "_c.dds" in p -> 3
            "/uniform/" in p -> 4
            "/face/" in p -> 5
            "/menu/" in p -> 6
            "/bg/" in p -> 7
            else -> 8
        }
    }

    /** Thumbnails from an installed/loose CPK file, by seeking. */
    fun fromFile(file: File, limit: Int = MAX_THUMBNAILS): List<CpkThumbnail> {
        if (!file.isFile) return emptyList()
        val inner = CpkToc.sample(file) ?: return emptyList()
        val head = ByteArray(0x8000)
        val headSize = file.inputStream().use { it.read(head) }
        if (headSize <= 0) return emptyList()
        val info = CpkToc.headerInfo(head.copyOf(headSize)) ?: return emptyList()
        val base = minOf(info.tocOffset, info.contentOffset)
        val out = ArrayList<CpkThumbnail>()
        RandomAccessFile(file, "r").use { raf ->
            for (candidate in candidates(inner)) {
                if (out.size >= limit) break
                val at = base + candidate.offset
                if (at < 0 || at + candidate.storedSize > raf.length()) continue
                val bytes = ByteArray(candidate.storedSize.toInt())
                raf.seek(at)
                raf.readFully(bytes)
                if (looksLikeImage(candidate.path, bytes)) {
                    out.add(CpkThumbnail(candidate.path, bytes))
                }
            }
        }
        return out
    }

    /**
     * Thumbnails from CPK bytes already in hand (a scan sample). Only
     * candidates whose payload sits inside [bytes] come back.
     */
    fun fromBytes(
        bytes: ByteArray,
        limit: Int = MAX_THUMBNAILS,
        knownInner: List<CpkInnerFile>? = null,
    ): List<CpkThumbnail> {
        // The scanner already parsed this sample's contents list to
        // name the component; parsing it again per component was
        // pure scan time.
        val inner = knownInner ?: CpkToc.sample(bytes) ?: return emptyList()
        val info = CpkToc.headerInfo(bytes) ?: return emptyList()
        val base = minOf(info.tocOffset, info.contentOffset)
        val out = ArrayList<CpkThumbnail>()
        for (candidate in candidates(inner)) {
            if (out.size >= limit) break
            val at = base + candidate.offset
            val end = at + candidate.storedSize
            if (at < 0 || end > bytes.size) continue
            val payload = bytes.copyOfRange(at.toInt(), end.toInt())
            if (looksLikeImage(candidate.path, payload)) {
                out.add(CpkThumbnail(candidate.path, payload))
            }
        }
        return out
    }

    private fun looksLikeImage(path: String, bytes: ByteArray): Boolean {
        if (bytes.size < 8) return false
        return when (path.substringAfterLast('.', "").lowercase(Locale.US)) {
            "png" -> bytes[0] == 0x89.toByte() && bytes[1] == 'P'.code.toByte()
            "jpg", "jpeg" -> bytes[0] == 0xFF.toByte() && bytes[1] == 0xD8.toByte()
            "dds" -> String(bytes, 0, 4, Charsets.ISO_8859_1) == "DDS "
            else -> false
        }
    }
}

/** Decoded DDS pixels, ARGB, row-major. */
data class DdsImage(val width: Int, val height: Int, val argb: IntArray) {
    override fun equals(other: Any?): Boolean =
        other is DdsImage && width == other.width && height == other.height &&
            argb.contentEquals(other.argb)
    override fun hashCode(): Int =
        31 * (31 * width + height) + argb.contentHashCode()
}

/**
 * Small DDS decoder for previews: uncompressed BGRA/RGBA and the
 * block-compressed DXT1/DXT3/DXT5 (BC1/BC2/BC3) the game's textures
 * use. Anything else reads as null and the preview simply omits it.
 * Output is capped at [MAX_EDGE] by nearest sampling, so a 2048px kit
 * texture never becomes a full-size bitmap for a 72dp preview.
 */
object DdsDecoder {

    const val MAX_EDGE = 160

    fun decode(bytes: ByteArray): DdsImage? {
        if (bytes.size < 128) return null
        if (String(bytes, 0, 4, Charsets.ISO_8859_1) != "DDS ") return null
        fun le32(at: Int): Int =
            (bytes[at].toInt() and 0xFF) or
                ((bytes[at + 1].toInt() and 0xFF) shl 8) or
                ((bytes[at + 2].toInt() and 0xFF) shl 16) or
                ((bytes[at + 3].toInt() and 0xFF) shl 24)
        val height = le32(12)
        val width = le32(16)
        if (width !in 1..8192 || height !in 1..8192) return null
        val pfFlags = le32(80)
        val fourCc = String(bytes, 84, 4, Charsets.ISO_8859_1)
        val rgbBits = le32(88)
        val rMask = le32(92)
        val gMask = le32(96)
        val bMask = le32(100)
        val aMask = le32(104)
        var dataAt = 128
        if (fourCc == "DX10") return null // BC7 etc: not a preview format here
        val pixels = IntArray(width * height)
        when {
            pfFlags and 0x4 != 0 -> { // DDPF_FOURCC
                val blockSize = when (fourCc) {
                    "DXT1" -> 8
                    "DXT3", "DXT5" -> 16
                    else -> return null
                }
                val blocksX = (width + 3) / 4
                val blocksY = (height + 3) / 4
                if (dataAt + blocksX * blocksY * blockSize > bytes.size) return null
                for (by in 0 until blocksY) {
                    for (bx in 0 until blocksX) {
                        decodeBlock(
                            bytes, dataAt, fourCc, pixels, width, height, bx * 4, by * 4,
                        )
                        dataAt += blockSize
                    }
                }
            }
            rgbBits == 32 -> {
                if (dataAt + width * height * 4 > bytes.size) return null
                fun channel(value: Int, mask: Int): Int {
                    if (mask == 0) return 0xFF
                    val shift = Integer.numberOfTrailingZeros(mask)
                    val bits = Integer.bitCount(mask)
                    val raw = (value and mask) ushr shift
                    return if (bits == 8) raw else raw * 255 / ((1 shl bits) - 1)
                }
                for (i in pixels.indices) {
                    val value = le32(dataAt + i * 4)
                    pixels[i] = (channel(value, aMask) shl 24) or
                        (channel(value, rMask) shl 16) or
                        (channel(value, gMask) shl 8) or
                        channel(value, bMask)
                }
            }
            else -> return null
        }
        return downsample(width, height, pixels)
    }

    private fun downsample(width: Int, height: Int, pixels: IntArray): DdsImage {
        if (width <= MAX_EDGE && height <= MAX_EDGE) {
            return DdsImage(width, height, pixels)
        }
        val scale = MAX_EDGE.toDouble() / maxOf(width, height)
        val outW = maxOf(1, (width * scale).toInt())
        val outH = maxOf(1, (height * scale).toInt())
        val out = IntArray(outW * outH)
        for (y in 0 until outH) {
            val srcY = y * height / outH
            for (x in 0 until outW) {
                out[y * outW + x] = pixels[srcY * width + x * width / outW]
            }
        }
        return DdsImage(outW, outH, out)
    }

    private fun rgb565(value: Int): Int {
        val r = (value ushr 11) and 0x1F
        val g = (value ushr 5) and 0x3F
        val b = value and 0x1F
        return ((r * 255 / 31) shl 16) or ((g * 255 / 63) shl 8) or (b * 255 / 31)
    }

    private fun decodeBlock(
        bytes: ByteArray,
        at: Int,
        fourCc: String,
        pixels: IntArray,
        width: Int,
        height: Int,
        originX: Int,
        originY: Int,
    ) {
        fun le16(offset: Int): Int =
            (bytes[offset].toInt() and 0xFF) or
                ((bytes[offset + 1].toInt() and 0xFF) shl 8)
        val alphas = IntArray(16) { 0xFF }
        var colorAt = at
        when (fourCc) {
            "DXT3" -> {
                for (i in 0 until 16) {
                    val byte = bytes[at + i / 2].toInt() and 0xFF
                    val nibble = if (i % 2 == 0) byte and 0xF else byte ushr 4
                    alphas[i] = nibble * 17
                }
                colorAt = at + 8
            }
            "DXT5" -> {
                val a0 = bytes[at].toInt() and 0xFF
                val a1 = bytes[at + 1].toInt() and 0xFF
                val table = IntArray(8)
                table[0] = a0
                table[1] = a1
                if (a0 > a1) {
                    for (i in 1..6) table[1 + i] = ((7 - i) * a0 + i * a1) / 7
                } else {
                    for (i in 1..4) table[1 + i] = ((5 - i) * a0 + i * a1) / 5
                    table[6] = 0
                    table[7] = 0xFF
                }
                var bits = 0L
                for (i in 0 until 6) {
                    bits = bits or ((bytes[at + 2 + i].toLong() and 0xFF) shl (8 * i))
                }
                for (i in 0 until 16) {
                    alphas[i] = table[((bits ushr (3 * i)) and 7).toInt()]
                }
                colorAt = at + 8
            }
        }
        val c0 = le16(colorAt)
        val c1 = le16(colorAt + 2)
        val rgb0 = rgb565(c0)
        val rgb1 = rgb565(c1)
        val colors = IntArray(4)
        colors[0] = rgb0
        colors[1] = rgb1
        if (c0 > c1 || fourCc != "DXT1") {
            colors[2] = mix(rgb0, rgb1, 2, 1)
            colors[3] = mix(rgb0, rgb1, 1, 2)
        } else {
            colors[2] = mix(rgb0, rgb1, 1, 1)
            colors[3] = 0
        }
        val indices = (bytes[colorAt + 4].toInt() and 0xFF) or
            ((bytes[colorAt + 5].toInt() and 0xFF) shl 8) or
            ((bytes[colorAt + 6].toInt() and 0xFF) shl 16) or
            ((bytes[colorAt + 7].toInt() and 0xFF) shl 24)
        for (i in 0 until 16) {
            val x = originX + i % 4
            val y = originY + i / 4
            if (x >= width || y >= height) continue
            val index = (indices ushr (2 * i)) and 3
            val alpha = if (fourCc == "DXT1" && c0 <= c1 && index == 3) {
                0
            } else {
                alphas[i]
            }
            pixels[y * width + x] = (alpha shl 24) or colors[index]
        }
    }

    private fun mix(a: Int, b: Int, weightA: Int, weightB: Int): Int {
        val total = weightA + weightB
        fun channel(shift: Int): Int =
            (((a ushr shift) and 0xFF) * weightA +
                ((b ushr shift) and 0xFF) * weightB) / total
        return (channel(16) shl 16) or (channel(8) shl 8) or channel(0)
    }
}
