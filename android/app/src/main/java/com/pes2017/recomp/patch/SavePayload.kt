package com.pes2017.recomp.patch

/**
 * The first 0x24 bytes of a PES 2018 save's data.bin.
 *
 * Layout: u32 LE version at 0x00, u32 BE header size at 0x04, u32 BE payload
 * size at 0x08, three u32 BE counts at 0x0C/0x10/0x14, u8 kind at 0x20.
 *
 * Verified saves have 10,502 players; the team capacity depends on the
 * patch installed on the console: 300 in the base game, 401 in
 * ONFIRE/FL/SIMPLE, 700 in KING and 740 in GEMBOX. The parser accepts sane
 * ranges around those values rather than the exact counts of the patches
 * seen so far, so a capacity-expanded patch is not refused for being new.
 * EDIT saves are version 14 and SYSTEM saves version 16 in every package
 * seen; other versions in a sane range are accepted and reported.
 */
data class SavePayload(
    val version: Int,
    val headerSize: Int,
    val payloadSize: Long,
    val players: Int,
    val teams: Int,
    val field0x14: Int,
    val kindByte: Int,
)

object SavePayloadParser {

    const val HEADER_SIZE: Int = 80
    const val PLAYERS: Int = 10_502
    const val PLAYERS_MIN: Int = 1_000
    const val PLAYERS_MAX: Int = 40_000
    const val TEAMS_MIN: Int = 100
    const val TEAMS_MAX: Int = 2_000
    const val MIN_HEADER_BYTES: Int = 0x24

    private val VERSIONS = 1..64

    fun parse(header: ByteArray, fileSize: Long): SavePayload {
        if (header.size < MIN_HEADER_BYTES) {
            throw StfsException(
                "save data.bin is ${header.size} bytes, need at least " +
                    "$MIN_HEADER_BYTES to read its header",
                StfsErrorKind.TRUNCATED,
            )
        }
        val version = le32(header, 0).toInt()
        if (version !in VERSIONS) {
            throw StfsException(
                "unsupported save data.bin version $version",
                StfsErrorKind.MALFORMED,
            )
        }
        val headerSize = be32(header, 4)
        if (headerSize < MIN_HEADER_BYTES || headerSize > 4096) {
            throw StfsException(
                "save data.bin header size $headerSize is not sane",
                StfsErrorKind.MALFORMED,
            )
        }
        val payloadSize = be32(header, 8)
        if (fileSize < headerSize) {
            throw StfsException(
                "save data.bin is $fileSize bytes, shorter than its $headerSize-byte header",
                StfsErrorKind.TRUNCATED,
            )
        }
        // Trailing padding after the payload is tolerated; a payload that
        // claims more than the file holds is not.
        if (payloadSize > fileSize - headerSize) {
            throw StfsException(
                "save data.bin payload size $payloadSize exceeds " +
                    "$fileSize - $headerSize = ${fileSize - headerSize}",
                StfsErrorKind.MALFORMED,
            )
        }
        val players = be32(header, 0x0C).toInt()
        val teams = be32(header, 0x10).toInt()
        val field0x14 = be32(header, 0x14).toInt()
        if (players !in PLAYERS_MIN..PLAYERS_MAX) {
            throw StfsException(
                "save data.bin players $players, expected $PLAYERS_MIN..$PLAYERS_MAX",
                StfsErrorKind.MALFORMED,
            )
        }
        if (teams !in TEAMS_MIN..TEAMS_MAX) {
            throw StfsException(
                "save data.bin teams $teams, expected $TEAMS_MIN..$TEAMS_MAX " +
                    "(team capacity varies by patch: 300 base, 401 ONFIRE, 700 KING, 740 GEMBOX)",
                StfsErrorKind.MALFORMED,
            )
        }
        // 0x14 repeats the capacity in the patches seen so far, but it is
        // not proof of anything on its own; a mismatch is reported in the
        // payload, not refused.
        return SavePayload(
            version = version,
            headerSize = headerSize.toInt(),
            payloadSize = payloadSize,
            players = players,
            teams = teams,
            field0x14 = field0x14,
            kindByte = header[0x20].toInt() and 0xFF,
        )
    }
}
