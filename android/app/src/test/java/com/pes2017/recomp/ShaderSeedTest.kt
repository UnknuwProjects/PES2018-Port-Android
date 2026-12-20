package com.pes2017.recomp

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** The bundled shader seed merging into the player's cache: union, never replace. */
class ShaderSeedTest {

    /** Builds a cache file the way the runtime writes one. */
    private fun cache(
        version: Int = ShaderSeed.SUPPORTED_VERSION,
        shaders: Map<Long, Int> = emptyMap(),
        pipelines: List<Long> = emptyList(),
    ): ByteArray {
        var size = 16 + pipelines.size * 48
        for (words in shaders.values) size += 16 + words * 4
        val out = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)
        out.putInt(ShaderSeed.MAGIC)
        out.putInt(version)
        out.putInt(shaders.size)
        out.putInt(pipelines.size)
        for ((hash, words) in shaders) {
            out.putLong(hash)
            out.putInt(1)
            out.putInt(words)
            repeat(words) { out.putInt(0x07230203) }
        }
        for (id in pipelines) {
            out.putLong(id)
            out.putLong(id + 1)
            repeat(8) { out.putInt(0) }
        }
        return out.array()
    }

    private val seed = cache(shaders = mapOf(1L to 4, 2L to 4), pipelines = listOf(10L, 20L))

    @Test
    fun aFreshInstallTakesTheSeed() {
        val decision = ShaderSeed.decide(seed, null)
        assertTrue(decision is ShaderSeed.Decision.Write)
        decision as ShaderSeed.Decision.Write
        assertEquals(2, decision.shaders)
        assertEquals(2, decision.pipelines)
    }

    @Test
    fun mergingIsAUnionAndThePlayerWins() {
        val user = cache(shaders = mapOf(2L to 9, 3L to 4), pipelines = listOf(20L, 30L))
        val decision = ShaderSeed.decide(seed, user)
        assertTrue(decision is ShaderSeed.Decision.Write)
        decision as ShaderSeed.Decision.Write
        assertEquals(3, decision.shaders)
        assertEquals(3, decision.pipelines)
        assertEquals(1, decision.addedShaders)
        assertEquals(1, decision.addedPipelines)
        // The player's own entry for a shared hash survives untouched.
        val merged = ShaderSeed.parse(decision.bytes)!!
        assertEquals(16 + 9 * 4, merged.shaders[2L]!!.size)
    }

    @Test
    fun aCacheThatAlreadyCoversTheSeedIsLeftAlone() {
        val user = cache(
            shaders = mapOf(1L to 4, 2L to 4, 3L to 4),
            pipelines = listOf(10L, 20L, 30L),
        )
        assertTrue(ShaderSeed.decide(seed, user) is ShaderSeed.Decision.Keep)
    }

    @Test
    fun aNewerPlayerCacheIsNeverDowngraded() {
        val user = cache(version = ShaderSeed.SUPPORTED_VERSION + 1, shaders = mapOf(9L to 4))
        assertTrue(ShaderSeed.decide(seed, user) is ShaderSeed.Decision.Keep)
    }

    @Test
    fun anOlderPlayerCacheGivesWayToTheSeed() {
        val user = cache(version = ShaderSeed.SUPPORTED_VERSION - 1, shaders = mapOf(9L to 4))
        val decision = ShaderSeed.decide(seed, user)
        assertTrue(decision is ShaderSeed.Decision.Write)
        assertEquals(2, (decision as ShaderSeed.Decision.Write).pipelines)
    }

    @Test
    fun aCorruptPlayerCacheGivesWayToTheSeed() {
        val decision = ShaderSeed.decide(seed, byteArrayOf(1, 2, 3, 4, 5))
        assertTrue(decision is ShaderSeed.Decision.Write)
    }

    @Test
    fun aStaleOrCorruptSeedChangesNothing() {
        val user = cache(shaders = mapOf(3L to 4), pipelines = listOf(30L))
        val stale = cache(version = ShaderSeed.SUPPORTED_VERSION - 1, shaders = mapOf(1L to 4))
        assertTrue(ShaderSeed.decide(stale, user) is ShaderSeed.Decision.Keep)
        assertTrue(ShaderSeed.decide(byteArrayOf(9, 9, 9), user) is ShaderSeed.Decision.Keep)
        assertTrue(ShaderSeed.decide(seed.copyOf(20), user) is ShaderSeed.Decision.Keep)
    }
}
