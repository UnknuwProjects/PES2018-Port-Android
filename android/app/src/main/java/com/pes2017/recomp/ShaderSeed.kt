package com.pes2017.recomp

import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The bundled shader seed and the player's own shader cache, merged.
 *
 * The APK ships a recorded seed (assets/shader_cache.bin): SPIR-V modules
 * plus the pipeline recipes a recorded playthrough needed, in the runtime's
 * own cache format. A fresh install starts from the seed instead of paying
 * shader compilation through its first matches. On later launches the seed
 * is merged into the player's cache as a union -- shaders by hash, pipeline
 * recipes by identity -- so a richer cache the player grew themselves is
 * never replaced or thinned by an update, and a fuller seed shipped later
 * still reaches them.
 *
 * Pure byte logic, no Android types, so it is unit-tested on the host.
 * Format: header (magic, version, shader count, pipeline count), then per
 * shader (u64 hash, u32 is-pixel, u32 word count, SPIR-V words), then the
 * recorded pipeline recipes at 48 bytes each. See WriteShaderCache and
 * PrewarmFromCache in runtime/gpu/vulkan/renderer_pipelines.cpp.
 */
object ShaderSeed {

    /** 'SMW2', the runtime's kCacheMagic. */
    const val MAGIC = 0x32574D53

    /** The runtime's kCacheVersion; a seed of any other version is ignored. */
    const val SUPPORTED_VERSION = 11

    private const val HEADER_BYTES = 16
    private const val SHADER_ENTRY_BYTES = 16
    private const val RECORD_BYTES = 48
    private const val MAX_ENTRIES = 50_000
    private const val MAX_SHADER_WORDS = 256 * 1024

    /** One parsed cache: shader entries keyed by hash, recipes as raw records. */
    class Cache(
        val version: Int,
        val shaders: LinkedHashMap<Long, ByteArray>,
        val pipelines: LinkedHashSet<Record>,
    )

    /** A recorded pipeline recipe, compared by content. */
    class Record(val bytes: ByteArray) {
        override fun equals(other: Any?): Boolean =
            other is Record && bytes.contentEquals(other.bytes)

        override fun hashCode(): Int = bytes.contentHashCode()
    }

    sealed interface Decision {
        /** Leave the player's cache exactly as it is. */
        data class Keep(val reason: String) : Decision

        /** Write these bytes as the player's cache. */
        data class Write(
            val bytes: ByteArray,
            val shaders: Int,
            val pipelines: Int,
            val addedShaders: Int,
            val addedPipelines: Int,
        ) : Decision
    }

    /** Parses a cache, or null when it is foreign, truncated, or implausible. */
    fun parse(bytes: ByteArray): Cache? {
        if (bytes.size < HEADER_BYTES) return null
        val head = ByteBuffer.wrap(bytes, 0, HEADER_BYTES)
            .order(ByteOrder.LITTLE_ENDIAN).asIntBuffer()
        if (head[0] != MAGIC) return null
        val version = head[1]
        val shaderCount = head[2]
        val pipelineCount = head[3]
        if (shaderCount < 0 || pipelineCount < 0 ||
            shaderCount > MAX_ENTRIES || pipelineCount > MAX_ENTRIES
        ) return null

        var offset = HEADER_BYTES
        val shaders = LinkedHashMap<Long, ByteArray>()
        repeat(shaderCount) {
            if (offset + SHADER_ENTRY_BYTES > bytes.size) return null
            val entry = ByteBuffer.wrap(bytes, offset, SHADER_ENTRY_BYTES)
                .order(ByteOrder.LITTLE_ENDIAN)
            val hash = entry.long
            entry.int // is-pixel flag, kept inside the raw entry below
            val words = entry.int
            if (words < 0 || words > MAX_SHADER_WORDS) return null
            val entryBytes = SHADER_ENTRY_BYTES + words * 4
            if (offset + entryBytes > bytes.size) return null
            // The whole entry, header included, so writing it back is exact.
            shaders[hash] = bytes.copyOfRange(offset, offset + entryBytes)
            offset += entryBytes
        }
        if (offset + pipelineCount * RECORD_BYTES > bytes.size) return null
        val pipelines = LinkedHashSet<Record>()
        repeat(pipelineCount) {
            pipelines.add(Record(bytes.copyOfRange(offset, offset + RECORD_BYTES)))
            offset += RECORD_BYTES
        }
        return Cache(version, shaders, pipelines)
    }

    private fun serialize(cache: Cache): ByteArray {
        var size = HEADER_BYTES + cache.pipelines.size * RECORD_BYTES
        for (entry in cache.shaders.values) size += entry.size
        val out = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)
        out.putInt(MAGIC)
        out.putInt(cache.version)
        out.putInt(cache.shaders.size)
        out.putInt(cache.pipelines.size)
        for (entry in cache.shaders.values) out.put(entry)
        for (record in cache.pipelines) out.put(record.bytes)
        return out.array()
    }

    /**
     * What to do with the player's cache ([userBytes], null when there is
     * none) given the bundled [seedBytes]. The player's entries always win;
     * the seed only ever adds.
     */
    fun decide(seedBytes: ByteArray, userBytes: ByteArray?): Decision {
        val seed = parse(seedBytes) ?: return Decision.Keep("bundled seed does not parse")
        if (seed.version != SUPPORTED_VERSION) {
            return Decision.Keep("bundled seed is version ${seed.version}, runtime wants $SUPPORTED_VERSION")
        }
        if (userBytes == null || userBytes.isEmpty()) {
            return Decision.Write(seedBytes, seed.shaders.size, seed.pipelines.size,
                seed.shaders.size, seed.pipelines.size)
        }
        val user = parse(userBytes)
            ?: return Decision.Write(seedBytes, seed.shaders.size, seed.pipelines.size,
                seed.shaders.size, seed.pipelines.size)
        // A newer cache belongs to a newer runtime; never downgrade it. An
        // older one is ignored by this runtime and would be overwritten by
        // its first write anyway, so the seed loses nothing by taking over.
        if (user.version > seed.version) return Decision.Keep("player cache is newer")
        if (user.version < seed.version) {
            return Decision.Write(seedBytes, seed.shaders.size, seed.pipelines.size,
                seed.shaders.size, seed.pipelines.size)
        }

        var addedShaders = 0
        for ((hash, entry) in seed.shaders) {
            if (hash !in user.shaders) {
                user.shaders[hash] = entry
                addedShaders++
            }
        }
        var addedPipelines = 0
        for (record in seed.pipelines) {
            if (user.pipelines.add(record)) addedPipelines++
        }
        if (addedShaders == 0 && addedPipelines == 0) {
            return Decision.Keep("player cache already covers the seed")
        }
        return Decision.Write(
            serialize(user), user.shaders.size, user.pipelines.size,
            addedShaders, addedPipelines,
        )
    }
}
