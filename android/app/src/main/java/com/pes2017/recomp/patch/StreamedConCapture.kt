package com.pes2017.recomp.patch

import java.io.InputStream

/**
 * Captures exact logical byte ranges of one CPK inside a CON while the
 * CON streams past once, however large the CON is.
 *
 * Spooling a bounded CON to scratch and seeking in it names most
 * components, but a multi-gigabyte component's contents list sits at
 * its end and spooling gigabytes to read a few kilobytes of table is
 * not a scan, it is an extraction. The table's logical range is known
 * from the CPK header, though, and STFS says where every data block
 * sits physically: a consecutive component's table blocks are at
 * computable offsets, and a chained component's chain can be followed
 * as it streams, because the level-0 table holding a block's next
 * pointer sits before that block's group, so the pointer is in hand
 * before the block itself passes.
 *
 * Only the wanted ranges are kept, so memory stays at the table size.
 * A chain that jumps back to a block already past cannot be captured
 * this way; that returns null and the component stays honestly
 * unnamed until installed, where seeking names it.
 */
internal object StreamedConCapture {

    /**
     * Reads [head] (entry bytes already consumed) plus [stream] and
     * returns the assembled bytes for each logical [ranges] entry of
     * [inner], or null when a wanted block was already past, the
     * chain broke, or the entry ended early. Reading stops as soon
     * as every range is captured; the caller skips the rest of the
     * entry as it would have anyway.
     */
    fun capture(
        layout: StfsLayout,
        allocatedBlocks: Long,
        entrySize: Long,
        inner: StfsEntry,
        ranges: List<LongRange>,
        head: ByteArray,
        stream: InputStream,
        shouldContinue: () -> Boolean = { true },
    ): List<ByteArray>? {
        if (ranges.isEmpty() || inner.blocks <= 0) return null
        val wanted = ranges.map { range ->
            if (range.first < 0 || range.last >= inner.size ||
                range.last < range.first
            ) {
                return null
            }
            ByteArray((range.last - range.first + 1).toInt())
        }
        // Logical blocks that carry wanted bytes, and how much of
        // each range is still missing.
        val blockRanges = HashMap<Int, MutableList<Int>>()
        ranges.forEachIndexed { index, range ->
            val firstBlock = (range.first / STFS_BLOCK_SIZE).toInt()
            val lastBlock = (range.last / STFS_BLOCK_SIZE).toInt()
            for (block in firstBlock..lastBlock) {
                blockRanges.getOrPut(block) { ArrayList() }.add(index)
            }
        }
        var missing = wanted.sumOf { it.size }

        // Next-block pointers parsed from level-0 tables as they
        // pass. Arrays, not maps: a multi-gigabyte component has
        // hundreds of thousands of blocks, and hashing every one of
        // them costs more than the capture itself.
        val pointerCount = maxOf(
            allocatedBlocks,
            inner.start.toLong() + inner.blocks,
        ).coerceIn(0, STFS_MAX_BLOCK + 1L)
        val pointers = IntArray(pointerCount.toInt()) { -1 }
        val tableRanges = ArrayList<Pair<Long, Int>>() // offset to first block
        if (!inner.consecutive) {
            var groupStart = 0L
            while (groupStart < allocatedBlocks &&
                groupStart <= STFS_MAX_BLOCK
            ) {
                val offset = layout.l0Offset(groupStart.toInt())
                if (entrySize > 0 && offset >= entrySize) break
                tableRanges.add(offset to groupStart.toInt())
                groupStart += STFS_PER_TABLE
            }
            tableRanges.sortBy { it.first }
        }
        var nextTable = 0

        // Chain state: the logical block expected next and the
        // physical block it must be. Logical blocks before the first
        // wanted one still have to be walked to learn the chain.
        var logical = 0
        var physical = inner.start
        // Wanted blocks in logical order; the chain walk passes them
        // in that order, so a pointer replaces a hash lookup (with
        // boxing) for every one of a multi-gigabyte component's
        // hundreds of thousands of blocks.
        val wantedBlocks = blockRanges.keys.sorted()
        var nextWanted = 0
        val seen = BooleanArray(pointers.size)

        var position = 0L
        val buffer = ByteArray(1024 * 1024)

        // Feeds one chunk at [position]; returns false when capture
        // has become impossible.
        fun feed(
            chunk: ByteArray,
            offset: Int,
            length: Int,
        ): Boolean {
            val chunkStart = position
            val chunkEnd = position + length

            // Level-0 tables inside this chunk: record their pointers
            // before any data block they describe is judged. A table
            // split across chunks is reassembled from the chunk tail
            // kept by the caller loop below, so tables here are whole.
            while (nextTable < tableRanges.size) {
                val (tableOffset, firstBlock) = tableRanges[nextTable]
                if (tableOffset + STFS_BLOCK_SIZE > chunkEnd) break
                if (tableOffset >= chunkStart) {
                    val at = offset + (tableOffset - chunkStart).toInt()
                    for (i in 0 until STFS_PER_TABLE) {
                        val entryAt = at + i * 0x18
                        if (entryAt + 0x18 > offset + length) break
                        val block = firstBlock + i
                        if (block < pointers.size) {
                            pointers[block] = be24(chunk, entryAt + 0x15)
                        }
                    }
                }
                nextTable++
            }

            // Walk the chain as far as this chunk allows.
            while (logical < inner.blocks) {
                val blockOffset = layout.offset(physical)
                if (blockOffset + STFS_BLOCK_SIZE <= chunkStart) {
                    // The block the chain needs is already past: a
                    // backward jump this pass cannot recover.
                    return false
                }
                if (blockOffset >= chunkEnd) break
                if (physical !in seen.indices || seen[physical]) {
                    return false
                }
                seen[physical] = true
                while (nextWanted < wantedBlocks.size &&
                    wantedBlocks[nextWanted] < logical
                ) {
                    nextWanted++
                }
                val rangeIndexes = if (
                    nextWanted < wantedBlocks.size &&
                    wantedBlocks[nextWanted] == logical
                ) {
                    blockRanges[logical]
                } else {
                    null
                }
                if (rangeIndexes != null) {
                    val inChunk = offset + (blockOffset - chunkStart).toInt()
                    for (index in rangeIndexes) {
                        val range = ranges[index]
                        val from = maxOf(
                            range.first,
                            logical.toLong() * STFS_BLOCK_SIZE,
                        )
                        val to = minOf(
                            range.last,
                            (logical + 1).toLong() * STFS_BLOCK_SIZE - 1,
                        )
                        val src = inChunk + (from % STFS_BLOCK_SIZE).toInt()
                        val dst = (from - range.first).toInt()
                        val count = (to - from + 1).toInt()
                        if (src < offset || src + count > offset + length) {
                            return false
                        }
                        chunk.copyInto(wanted[index], dst, src, src + count)
                        missing -= count
                    }
                }
                logical++
                if (logical >= inner.blocks) break
                physical = if (inner.consecutive) {
                    physical + 1
                } else {
                    val next = pointers.getOrElse(physical) { -1 }
                    if (next == STFS_MAX_BLOCK || next < 0 ||
                        next > STFS_MAX_BLOCK
                    ) {
                        return false
                    }
                    next
                }
                if (missing == 0) return true
            }
            return true
        }

        // Chunks are fed block-aligned from the entry start, with a
        // one-block carry so a level-0 table or data block split by a
        // short read is still judged whole. head is replayed through
        // the same path: it is the entry's first bytes.
        var carry = ByteArray(0)
        fun feedAll(bytes: ByteArray, length: Int): Boolean {
            var offset = 0
            var left = length
            if (carry.isNotEmpty()) {
                val fill = minOf(STFS_BLOCK_SIZE - carry.size, left)
                carry += bytes.copyOfRange(0, fill)
                offset += fill
                left -= fill
                if (carry.size == STFS_BLOCK_SIZE) {
                    if (!feed(carry, 0, carry.size)) return false
                    position += carry.size
                    carry = ByteArray(0)
                    if (missing == 0) return true
                }
            }
            val whole = left / STFS_BLOCK_SIZE * STFS_BLOCK_SIZE
            if (whole > 0) {
                if (!feed(bytes, offset, whole)) return false
                position += whole
                offset += whole
                left -= whole
                if (missing == 0) return true
            }
            if (left > 0) {
                carry = bytes.copyOfRange(offset, offset + left)
            }
            return true
        }

        if (!feedAll(head, head.size)) return null
        while (missing > 0) {
            if (!shouldContinue()) return null
            val read = stream.read(buffer)
            if (read <= 0) break
            if (!feedAll(buffer, read)) return null
        }
        // A final partial block still carries the component's tail
        // bytes when the entry ends inside it.
        if (missing > 0 && carry.isNotEmpty()) {
            if (!feed(carry, 0, carry.size)) return null
        }
        return if (missing == 0) wanted else null
    }
}
