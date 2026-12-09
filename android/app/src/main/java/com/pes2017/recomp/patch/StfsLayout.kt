package com.pes2017.recomp.patch

import java.io.IOException

/** STFS block size. */
const val STFS_BLOCK_SIZE: Int = 0x1000

/** Data blocks covered by one level-0 hash table. */
const val STFS_PER_TABLE: Int = 0xAA

/** Data blocks covered by one level-1 hash table. */
const val STFS_PER_LEVEL1: Int = 0x70E4

/** Largest 24-bit data block number. */
const val STFS_MAX_BLOCK: Int = 0xFFFFFF

/**
 * Why a package could not be read.
 *
 * [UNKNOWN_LAYOUT] and [TRUNCATED] are detection failures; [HASH_MISMATCH]
 * means the file is corrupt or the layout does not match the bytes.
 */
enum class StfsErrorKind {
    UNKNOWN_LAYOUT,
    TRUNCATED,
    HASH_MISMATCH,
    MALFORMED,
    UNSUPPORTED_LIMIT,
}

class StfsException(
    message: String,
    val kind: StfsErrorKind = StfsErrorKind.MALFORMED,
    cause: Throwable? = null,
) : IOException(message, cause)

/**
 * An STFS hash-table layout.
 *
 * Data block 0 sits after the header blocks plus the top hash tables. Hash
 * tables are inserted between data blocks and are not part of the block
 * numbering, so the file offset of a data block depends on how many group
 * boundaries it has crossed and on how many copies of each table the package
 * carries (the volume descriptor's block-separation byte: 1 for the DLC
 * packages this title produces, 2 for saves, which keep a backup table).
 *
 * The two layouts PES 2018 itself produces are [PERSISTENT] (header 0xAD0E,
 * one table copy) and [SAVE] (header 0x971A, two copies). Packages rebuilt
 * by console tools can carry other header sizes, so [forHeader] derives the
 * layout from the header size and separation byte instead of refusing
 * anything that is not one of the two stock shapes.
 */
data class StfsLayout(
    val headerSize: Int,
    val headerBlocks: Int,
    val topTables: Int,
    val duplicateTables: Int,
) {
    /** First data block (block 0) offset. */
    val dataBase: Long
        get() = (headerBlocks + topTables).toLong() * STFS_BLOCK_SIZE

    /**
     * Hash-table blocks inserted between data block 0 and [block]: one
     * level-0 term per 0xAA group and one level-1 term per 0x70E4
     * supergroup, each scaled by [duplicateTables].
     */
    fun tablesBefore(block: Int): Long {
        if (block < 0 || block > STFS_MAX_BLOCK) {
            throw StfsException(
                "data block ${block.toString(16)} is outside the 24-bit range",
                StfsErrorKind.MALFORMED,
            )
        }
        var tables = 0L
        if (block >= STFS_PER_TABLE) {
            tables += (block / STFS_PER_TABLE + 1).toLong() * duplicateTables
        }
        if (block >= STFS_PER_LEVEL1) {
            tables += (block / STFS_PER_LEVEL1 + 1).toLong() * duplicateTables
        }
        return tables
    }

    /** File offset of data block [block]. */
    fun offset(block: Int): Long =
        dataBase + (block + tablesBefore(block)) * STFS_BLOCK_SIZE

    /**
     * File offset of the level-0 table that hashes [block].
     *
     * Group 0's primary table is the last top table. Later groups are
     * immediately preceded by their L0 tables; the primary is the first of
     * [duplicateTables] tables before the group's data.
     */
    fun l0Offset(block: Int): Long {
        if (block < 0 || block > STFS_MAX_BLOCK) {
            throw StfsException(
                "data block ${block.toString(16)} is outside the 24-bit range",
                StfsErrorKind.MALFORMED,
            )
        }
        val group = block / STFS_PER_TABLE
        return if (group == 0) {
            headerBlocks.toLong() * STFS_BLOCK_SIZE
        } else {
            offset(group * STFS_PER_TABLE) - duplicateTables.toLong() * STFS_BLOCK_SIZE
        }
    }

    companion object {
        val PERSISTENT = StfsLayout(0xAD0E, 11, 1, 1)
        val SAVE = StfsLayout(0x971A, 10, 2, 2)

        /**
         * Derives the layout for [headerSize] and the volume descriptor's
         * block-[separation] byte (the table copy count). A separation
         * outside 1..2 falls back to the stock shape for the header size;
         * anything else is refused rather than guessed.
         */
        fun forHeader(headerSize: Int, separation: Int = 0): StfsLayout {
            if (headerSize == PERSISTENT.headerSize && separation <= 1) return PERSISTENT
            if (headerSize == SAVE.headerSize && separation == 2) return SAVE
            if (separation !in 1..2 || headerSize <= 0x400 || headerSize > 0x100000) {
                throw StfsException(
                    "unknown STFS hash layout header 0x${headerSize.toString(16)} " +
                        "separation $separation; refusing to guess a table structure",
                    StfsErrorKind.UNKNOWN_LAYOUT,
                )
            }
            val headerBlocks = (headerSize + STFS_BLOCK_SIZE - 1) / STFS_BLOCK_SIZE
            return StfsLayout(headerSize, headerBlocks, separation, separation)
        }
    }
}

internal fun dataBlockOffset(reader: StfsReader, layout: StfsLayout, block: Int): Long {
    val offset = layout.offset(block)
    if (offset < 0 || offset + STFS_BLOCK_SIZE > reader.size) {
        throw StfsException(
            "data block ${block.toString(16)} at 0x${offset.toString(16)} is past " +
                "the end of the package (0x${reader.size.toString(16)})",
            StfsErrorKind.TRUNCATED,
        )
    }
    return offset
}
