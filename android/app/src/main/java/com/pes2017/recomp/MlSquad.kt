package com.pes2017.recomp

import java.io.ByteArrayOutputStream
import java.util.zip.Adler32
import java.util.zip.Deflater
import java.util.zip.Inflater

/**
 * The Master League squad database inside an ML save's data.bin, and the
 * save cheats that write to it.
 *
 * The save carries its own copy of the player database: eighteen zlib
 * chunks at the end of the file, each behind a twelve-byte header of
 * big-endian words (uncompressed size, compressed size, and the offset
 * of the next chunk relative to the table, plus sixteen; zero on the
 * last). Inflated together they are one player table. A player record
 * is anchored by its id written twice, then the shirt name; the
 * abilities are bit fields scattered through the bytes before that
 * anchor, seven bits each for the twenty-three abilities, three for
 * form (stored one less), two for injury tolerance (also one less)
 * and six for age. The bit positions below were read off a sampled
 * save and checked against it: the ages, the goalkeepers' high GK
 * figures and a winger's 95 speed all land where the game shows them.
 *
 * The teams sit near the head of the file: eighty records of 1,312
 * bytes, the team name at +84 of each and its squad's player ids as
 * big-endian words from +252, one every eight bytes. A few ids (new
 * faces the database copy does not hold yet) resolve to nothing and
 * are skipped, never guessed at.
 *
 * Writing goes chunk by chunk. A chunk that recompresses into its old
 * size is padded with an empty stored block so every offset in the
 * file stays put. One that does not fit is allowed to change size:
 * the table is rewritten with the new compressed sizes and cumulative
 * offsets and the tail of the file shifts with it, which is the same
 * shape the game itself writes. The result is re-read and checked
 * before it is handed back; anything that does not parse cleanly is
 * refused and nothing is written.
 */
object MlSquad {

    enum class Action { MAX, YOUNG, FORM }

    data class Team(val index: Int, val name: String, val squadIds: List<Int>, val resolved: Int)

    /** One player and every editable figure, in [BITS] order. */
    data class Player(val id: Int, val name: String, val values: List<Int>)

    /** The range each of the twenty-six figures may be set to. */
    val RANGES: List<IntRange> =
        List(ABILITIES) { 1..99 } + listOf(1..8, 1..3, 15..50)

    data class Result(val data: ByteArray, val edited: Int, val skipped: Int)

    private const val CHUNKS = 18
    private const val CHUNK_ULEN = 262_144
    private const val TEAMS = 80
    private const val TEAM_STRIDE = 1312
    private const val TEAM_NAME_AT = 84
    private const val TEAM_SQUAD_AT = 336
    private const val SQUAD_SLOTS = 34
    private const val RECORD_BACK = 96
    private const val ABILITIES = 23
    private const val F_FORM = 23
    private const val F_INJURY = 24
    private const val F_AGE = 25

    // Bit positions of each field inside a player record, most
    // significant bit first, counted from RECORD_BACK bytes before the
    // id anchor. Abilities in the game's own order: attacking prowess,
    // ball control, dribbling, low pass, lofted pass, finishing, place
    // kicking, swerve, header, defensive prowess, ball winning,
    // kicking power, speed, explosive power, body control, physical
    // contact, jump, stamina, then the five GK figures, form, injury
    // tolerance and age.
    private val BITS = arrayOf(
        intArrayOf(439, 438, 437, 436, 435, 434, 433),
        intArrayOf(457, 456, 471, 470, 469, 468, 467),
        intArrayOf(448, 463, 462, 461, 460, 459, 458),
        intArrayOf(487, 486, 485, 484, 483, 482, 481),
        intArrayOf(480, 495, 494, 493, 492, 491, 490),
        intArrayOf(466, 465, 464, 479, 478, 477, 476),
        intArrayOf(519, 518, 517, 516, 515, 514, 513),
        intArrayOf(512, 527, 526, 525, 524, 523, 522),
        intArrayOf(489, 488, 503, 502, 501, 500, 499),
        intArrayOf(432, 447, 446, 445, 444, 443, 442),
        intArrayOf(498, 497, 496, 511, 510, 509, 508),
        intArrayOf(576, 591, 590, 589, 588, 587, 586),
        intArrayOf(553, 552, 567, 566, 565, 564, 563),
        intArrayOf(585, 584, 599, 598, 597, 596, 595),
        intArrayOf(583, 582, 581, 580, 579, 578, 577),
        intArrayOf(562, 561, 560, 575, 574, 573, 572),
        intArrayOf(594, 593, 592, 607, 606, 605, 604),
        intArrayOf(615, 614, 613, 612, 611, 610, 609),
        intArrayOf(455, 454, 453, 452, 451, 450, 449),
        intArrayOf(521, 520, 535, 534, 533, 532, 531),
        intArrayOf(530, 529, 528, 543, 542, 541, 540),
        intArrayOf(551, 550, 549, 548, 547, 546, 545),
        intArrayOf(544, 559, 558, 557, 556, 555, 554),
        intArrayOf(539, 538, 537),
        intArrayOf(679, 678),
        intArrayOf(626, 625, 624, 639, 638, 637),
    )
    private val ADD = IntArray(26) { if (it == F_FORM || it == F_INJURY) 1 else 0 }

    private class Chunk(val headerAt: Int, val ulen: Int, val csz: Int)

    /** The teams in [data], or null when the save shape is not recognised. */
    fun teams(data: ByteArray): List<Team>? {
        val save = try {
            Save(data)
        } catch (_: Throwable) {
            return null
        }
        return save.teams()
    }

    /**
     * [action] applied to [team]'s squad in [data]. Returns the new
     * file bytes, or null when the save cannot be trusted. The input
     * is not modified.
     */
    fun apply(data: ByteArray, team: Int, action: Action): Result? {
        val save = try {
            Save(data)
        } catch (_: Throwable) {
            return null
        }
        return try {
            save.apply(team, action)
        } catch (_: Throwable) {
            null
        }
    }

    /** [team]'s players the database holds, or null when unreadable. */
    fun players(data: ByteArray, team: Int): List<Player>? {
        val save = try {
            Save(data)
        } catch (_: Throwable) {
            return null
        }
        return try {
            save.players(team)
        } catch (_: Throwable) {
            null
        }
    }

    /**
     * Every figure of one player set at once, so a single ability can
     * be raised on its own -- speed to 99, the rest left as read.
     * Refused whole when any figure is outside its range.
     */
    fun applyPlayer(data: ByteArray, playerId: Int, values: List<Int>): Result? {
        if (values.size != RANGES.size) return null
        if (values.indices.any { values[it] !in RANGES[it] }) return null
        val save = try {
            Save(data)
        } catch (_: Throwable) {
            return null
        }
        return try {
            save.applyPlayer(playerId, values)
        } catch (_: Throwable) {
            null
        }
    }

    private class Save(private val data: ByteArray) {
        private val chunks: List<Chunk>
        private val tableAt: Int
        private val players: ByteArray
        private val byId: Map<Int, List<Int>>

        init {
            val found = locateTable(data)
                ?: throw IllegalStateException("player database not found")
            tableAt = found.first
            chunks = found.second
            val out = ByteArrayOutputStream()
            for (chunk in chunks) {
                val raw = inflate(data, chunk.headerAt + 12, chunk.csz, chunk.ulen)
                    ?: throw IllegalStateException("player database chunk unreadable")
                out.write(raw)
            }
            players = out.toByteArray()
            byId = indexPlayers(players)
            if (byId.size < 1_000) throw IllegalStateException("player database too small")
        }

        fun teams(): List<Team> {
            val teams = ArrayList<Team>(TEAMS)
            for (index in 0 until TEAMS) {
                val nameAt = TEAM_NAME_AT + index * TEAM_STRIDE
                if (nameAt + 48 > data.size) break
                val name = cString(data, nameAt, 48)
                if (name.isEmpty()) continue
                val ids = squadIds(index)
                if (ids.isEmpty()) continue
                teams.add(Team(index, name, ids, ids.count { byId.containsKey(it) }))
            }
            return teams
        }

        fun players(team: Int): List<Player> =
            squadIds(team).mapNotNull { id ->
                val pos = byId[id]?.firstOrNull() ?: return@mapNotNull null
                Player(
                    id,
                    cString(players, pos + 8, 32),
                    BITS.indices.map { get(players, pos, it) },
                )
            }

        fun applyPlayer(playerId: Int, values: List<Int>): Result? {
            val positions = byId[playerId] ?: return null
            val editedPlayers = players.copyOf()
            for (pos in positions) {
                for (field in values.indices) set(editedPlayers, pos, field, values[field])
            }
            val rebuilt = rebuild(editedPlayers) ?: return null
            val check = Save(rebuilt)
            for (pos in check.byId[playerId] ?: return null) {
                if (values.indices.any { get(check.players, pos, it) != values[it] }) {
                    return null
                }
            }
            return Result(rebuilt, 1, 0)
        }

        fun apply(team: Int, action: Action): Result? {
            val ids = squadIds(team)
            if (ids.isEmpty()) return null
            val editedPlayers = players.copyOf()
            var edited = 0
            var skipped = 0
            for (id in ids) {
                val positions = byId[id]
                if (positions == null) {
                    skipped++
                    continue
                }
                for (pos in positions) {
                    when (action) {
                        Action.MAX -> {
                            for (field in 0 until ABILITIES) set(editedPlayers, pos, field, 99)
                            set(editedPlayers, pos, F_FORM, 8)
                            set(editedPlayers, pos, F_INJURY, 3)
                        }
                        Action.YOUNG -> set(editedPlayers, pos, F_AGE, 17)
                        Action.FORM -> {
                            set(editedPlayers, pos, F_FORM, 8)
                            set(editedPlayers, pos, F_INJURY, 3)
                        }
                    }
                }
                edited++
            }
            if (edited == 0) return null
            val rebuilt = rebuild(editedPlayers) ?: return null
            // The written file must read back as the same database with
            // the edit in it; anything else is refused whole.
            val check = Save(rebuilt)
            for (id in ids) {
                val positions = check.byId[id] ?: continue
                for (pos in positions) {
                    val ok = when (action) {
                        Action.MAX -> (0 until ABILITIES).all { get(check.players, pos, it) == 99 } &&
                            get(check.players, pos, F_FORM) == 8 &&
                            get(check.players, pos, F_INJURY) == 3
                        Action.YOUNG -> get(check.players, pos, F_AGE) == 17
                        Action.FORM -> get(check.players, pos, F_FORM) == 8 &&
                            get(check.players, pos, F_INJURY) == 3
                    }
                    if (!ok) return null
                }
            }
            return Result(rebuilt, edited, skipped)
        }

        private fun squadIds(team: Int): List<Int> {
            val base = TEAM_SQUAD_AT + team * TEAM_STRIDE
            val ids = ArrayList<Int>()
            for (slot in -1 until SQUAD_SLOTS - 1) {
                val at = base + slot * 8 + 4
                if (at < 0 || at + 4 > data.size) continue
                val id = u32(data, at)
                if (id != 0 && (id ushr 16) != 0xFFFF) ids.add(id)
            }
            return ids
        }

        /** The file with [editedPlayers] written back into its chunks. */
        private fun rebuild(editedPlayers: ByteArray): ByteArray? {
            val out = ByteArrayOutputStream()
            out.write(data, 0, tableAt)
            var start = 0
            var cumulative = 0
            val bodies = ArrayList<ByteArray>(chunks.size)
            for (chunk in chunks) {
                val raw = editedPlayers.copyOfRange(start, start + chunk.ulen)
                start += chunk.ulen
                val original = data.copyOfRange(chunk.headerAt + 12, chunk.headerAt + 12 + chunk.csz)
                val unchanged = inflate(data, chunk.headerAt + 12, chunk.csz, chunk.ulen)
                    ?.contentEquals(raw) == true
                bodies.add(if (unchanged) original else deflateExact(raw, chunk.csz) ?: deflate(raw))
            }
            for ((index, chunk) in chunks.withIndex()) {
                val body = bodies[index]
                cumulative += 12 + body.size
                val third = if (index == chunks.lastIndex) 0 else cumulative + 16
                put32(out, chunk.ulen)
                put32(out, body.size)
                put32(out, third)
                out.write(body)
            }
            return out.toByteArray()
        }

        private fun get(table: ByteArray, pos: Int, field: Int): Int {
            var value = 0
            for (bit in BITS[field]) {
                val at = (pos - RECORD_BACK) * 8 + bit
                value = (value shl 1) or ((table[at / 8].toInt() shr (at % 8)) and 1)
            }
            return value + ADD[field]
        }

        private fun set(table: ByteArray, pos: Int, field: Int, value: Int) {
            val raw = value - ADD[field]
            val bits = BITS[field]
            for ((index, bit) in bits.withIndex()) {
                val at = (pos - RECORD_BACK) * 8 + bit
                val mask = 1 shl (at % 8)
                val on = (raw shr (bits.size - 1 - index)) and 1 == 1
                table[at / 8] = if (on) {
                    (table[at / 8].toInt() or mask).toByte()
                } else {
                    (table[at / 8].toInt() and mask.inv()).toByte()
                }
            }
        }
    }

    /**
     * The chunk table: eighteen headers chaining exactly to the end of
     * the file, found by shape rather than by a fixed offset so a save
     * whose layout moved is still read -- and only when the whole
     * chain validates.
     */
    private fun locateTable(data: ByteArray): Pair<Int, List<Chunk>>? {
        var at = 0
        while (at + 12 <= data.size) {
            val ulen = u32(data, at)
            val csz = u32(data, at + 4)
            val third = u32(data, at + 8)
            if (ulen == CHUNK_ULEN && csz in 1 until CHUNK_ULEN && third == csz + 28 &&
                at + 12 < data.size && data[at + 12] == 0x78.toByte()
            ) {
                val chunks = ArrayList<Chunk>(CHUNKS)
                var cursor = at
                var valid = true
                for (index in 0 until CHUNKS) {
                    if (cursor + 12 > data.size) { valid = false; break }
                    val u = u32(data, cursor)
                    val c = u32(data, cursor + 4)
                    if (u !in 1..CHUNK_ULEN || c <= 0 || cursor + 12 + c > data.size) {
                        valid = false; break
                    }
                    if (index < CHUNKS - 1 && u != CHUNK_ULEN) { valid = false; break }
                    chunks.add(Chunk(cursor, u, c))
                    cursor += 12 + c
                }
                if (valid && cursor == data.size) return at to chunks
            }
            at += 4
        }
        return null
    }

    private fun indexPlayers(players: ByteArray): Map<Int, List<Int>> {
        val byId = HashMap<Int, MutableList<Int>>()
        var pos = 0
        while (pos + 40 <= players.size) {
            val id = u32(players, pos)
            if (id != 0 && id == u32(players, pos + 4)) {
                val name = cString(players, pos + 8, 32)
                if (name.isNotEmpty() && name.all { it.code >= 32 }) {
                    byId.getOrPut(id) { ArrayList() }.add(pos)
                }
            }
            pos += 4
        }
        return byId
    }

    private fun inflate(data: ByteArray, at: Int, size: Int, ulen: Int): ByteArray? {
        val inflater = Inflater()
        return try {
            inflater.setInput(data, at, size)
            val out = ByteArray(ulen)
            var done = 0
            while (done < ulen) {
                val read = inflater.inflate(out, done, ulen - done)
                if (read == 0) return null
                done += read
            }
            if (inflater.finished() || inflater.remaining == 0) out else out
        } catch (_: Throwable) {
            null
        } finally {
            inflater.end()
        }
    }

    /** A plain zlib stream for [raw], whatever size it lands at. */
    private fun deflate(raw: ByteArray): ByteArray {
        val deflater = Deflater(Deflater.BEST_COMPRESSION)
        return try {
            deflater.setInput(raw)
            deflater.finish()
            val out = ByteArrayOutputStream()
            val buffer = ByteArray(64 * 1024)
            while (!deflater.finished()) {
                val written = deflater.deflate(buffer)
                out.write(buffer, 0, written)
            }
            out.toByteArray()
        } finally {
            deflater.end()
        }
    }

    /**
     * A zlib stream for [raw] of exactly [target] bytes, or null when
     * it cannot be made to fit. The deflate body is sync-flushed so it
     * ends on a byte boundary, then one final empty stored block pads
     * it out to the size the chunk already occupies.
     */
    private fun deflateExact(raw: ByteArray, target: Int): ByteArray? {
        val deflater = Deflater(Deflater.BEST_COMPRESSION, true)
        val body = try {
            deflater.setInput(raw)
            val out = ByteArrayOutputStream()
            val buffer = ByteArray(64 * 1024)
            var written: Int
            do {
                written = deflater.deflate(buffer, 0, buffer.size, Deflater.SYNC_FLUSH)
                out.write(buffer, 0, written)
            } while (written == buffer.size)
            out.toByteArray()
        } finally {
            deflater.end()
        }
        val pad = target - (2 + body.size + 4)
        if (pad < 5) return null
        val out = ByteArrayOutputStream(target)
        out.write(0x78)
        out.write(0xDA)
        out.write(body)
        val stored = pad - 5
        out.write(1)
        out.write(stored and 0xFF)
        out.write((stored shr 8) and 0xFF)
        val inverse = stored xor 0xFFFF
        out.write(inverse and 0xFF)
        out.write((inverse shr 8) and 0xFF)
        repeat(stored) { out.write(0) }
        val adler = Adler32().apply { update(raw) }.value
        put32(out, adler.toInt())
        val bytes = out.toByteArray()
        return if (bytes.size == target) bytes else null
    }

    private fun cString(data: ByteArray, at: Int, max: Int): String {
        var end = at
        while (end < at + max && end < data.size && data[end] != 0.toByte()) end++
        return String(data, at, end - at, Charsets.UTF_8)
    }

    private fun u32(data: ByteArray, at: Int): Int =
        ((data[at].toInt() and 0xFF) shl 24) or
            ((data[at + 1].toInt() and 0xFF) shl 16) or
            ((data[at + 2].toInt() and 0xFF) shl 8) or
            (data[at + 3].toInt() and 0xFF)

    private fun put32(out: ByteArrayOutputStream, value: Int) {
        out.write((value ushr 24) and 0xFF)
        out.write((value ushr 16) and 0xFF)
        out.write((value ushr 8) and 0xFF)
        out.write(value and 0xFF)
    }
}
