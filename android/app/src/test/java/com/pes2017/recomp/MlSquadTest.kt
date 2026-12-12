package com.pes2017.recomp

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.util.zip.Deflater

/** The Master League squad database, on a synthetic save shaped like the real ones. */
class MlSquadTest {

    private fun put(data: ByteArray, offset: Int, value: Int) {
        data[offset] = (value ushr 24).toByte()
        data[offset + 1] = (value ushr 16).toByte()
        data[offset + 2] = (value ushr 8).toByte()
        data[offset + 3] = value.toByte()
    }

    private fun put(out: ByteArrayOutputStream, value: Int) {
        out.write((value ushr 24) and 0xFF)
        out.write((value ushr 16) and 0xFF)
        out.write((value ushr 8) and 0xFF)
        out.write(value and 0xFF)
    }

    /**
     * A save with one named team whose squad is players 1..5, over a
     * player table of 1,200 records in eighteen zlib chunks.
     */
    private fun save(): ByteArray {
        val head = ByteArray(336 + 1312)
        "TEST FC".toByteArray().copyInto(head, 84)
        for (slot in 0 until 5) {
            put(head, 336 + slot * 8 + 4, slot + 1)
        }
        val players = ByteArray(18 * 262_144)
        for (index in 0 until 1_200) {
            val pos = index * 224 + 44
            put(players, pos, index + 1)
            put(players, pos + 4, index + 1)
            "PLAYER $index".toByteArray().copyInto(players, pos + 8)
        }
        val out = ByteArrayOutputStream()
        out.write(head)
        var cumulative = 0
        val bodies = (0 until 18).map { chunk ->
            val raw = players.copyOfRange(chunk * 262_144, (chunk + 1) * 262_144)
            val deflater = Deflater(Deflater.BEST_COMPRESSION)
            deflater.setInput(raw)
            deflater.finish()
            val body = ByteArrayOutputStream()
            val buffer = ByteArray(64 * 1024)
            while (!deflater.finished()) {
                body.write(buffer, 0, deflater.deflate(buffer))
            }
            deflater.end()
            body.toByteArray()
        }
        for ((index, body) in bodies.withIndex()) {
            cumulative += 12 + body.size
            put(out, 262_144)
            put(out, body.size)
            put(out, if (index == 17) 0 else cumulative + 16)
            out.write(body)
        }
        return out.toByteArray()
    }

    @Test
    fun readsTheTeamAndItsSquad() {
        val teams = MlSquad.teams(save())
        assertNotNull(teams)
        assertEquals("TEST FC", teams!![0].name)
        assertEquals(5, teams[0].resolved)
    }

    @Test
    fun maxYoungAndFormWriteAndReadBack() {
        val data = save()
        val maxed = MlSquad.apply(data, 0, MlSquad.Action.MAX)
        assertNotNull(maxed)
        assertEquals(5, maxed!!.edited)
        assertEquals(0, maxed.skipped)
        // The written save still parses, and a second edit chains on it.
        val young = MlSquad.apply(maxed.data, 0, MlSquad.Action.YOUNG)
        assertNotNull(young)
        assertEquals(5, young!!.edited)
        val form = MlSquad.apply(young.data, 0, MlSquad.Action.FORM)
        assertNotNull(form)
        assertEquals(5, form!!.edited)
        assertTrue(MlSquad.teams(form.data)!!.isNotEmpty())
    }

    @Test
    fun onePlayerEveryFigureOnItsOwn() {
        val data = save()
        val players = MlSquad.players(data, 0)
        assertNotNull(players)
        assertEquals(5, players!!.size)
        assertEquals("PLAYER 0", players[0].name)
        assertEquals(26, players[0].values.size)
        // Speed alone to 99 and age to 17; the rest stays as read.
        val values = players[0].values.mapIndexed { field, value ->
            value.coerceIn(MlSquad.RANGES[field])
        }.toMutableList()
        values[12] = 99
        values[25] = 17
        val edited = MlSquad.applyPlayer(data, players[0].id, values)
        assertNotNull(edited)
        assertEquals(1, edited!!.edited)
        val after = MlSquad.players(edited.data, 0)!!
        assertEquals(values, after[0].values)
        assertEquals(players[1].values, after[1].values)
        // Every figure at its top also writes and reads back.
        val topped = MlSquad.RANGES.map { it.last }
        val maxed = MlSquad.applyPlayer(edited.data, players[0].id, topped)
        assertNotNull(maxed)
        assertEquals(topped, MlSquad.players(maxed!!.data, 0)!![0].values)
        // Out of range and short lists are refused whole.
        assertNull(MlSquad.applyPlayer(data, players[0].id, values.dropLast(1)))
        assertNull(
            MlSquad.applyPlayer(
                data, players[0].id,
                values.toMutableList().also { it[12] = 100 },
            ),
        )
    }

    @Test
    fun refusesGarbage() {
        assertNull(MlSquad.teams(ByteArray(1024)))
        assertNull(MlSquad.apply(ByteArray(1024), 0, MlSquad.Action.MAX))
    }
}
