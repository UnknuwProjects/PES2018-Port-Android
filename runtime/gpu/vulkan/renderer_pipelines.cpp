// Translated shaders, the pipelines built from them, and the shader cache that
// rebuilds a previous run's pipelines before the title asks for them.
#include "renderer_state.h"
#include "primitive_restart.h"
#include "../internal.h"
#include "../../diagnostics.h"
#include "../../log.h"
#include "../../platform.h"
#include "../../report.h"
#include "pipeline.h"
#include "skipped_keys.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_set>
#ifdef PES17_ANDROID
#include <sys/resource.h>
#include "../../android/android.h"
#endif

#ifdef PES17_HAVE_VULKAN

namespace vk::renderer::detail
{
    std::mutex g_pipelinesMutex;
    namespace
    {
        std::mutex g_shadersMutex;

        // The last four pipelines FindPipeline answered with, so a run of
        // draws alternating between a few materials pays neither the mutex
        // nor the hash. FindPipeline's caller is the draw thread alone.
        // Only hits are kept -- a miss may be built a moment later -- and
        // the whole cache goes when an optimised link replaces a pipeline
        // (g.pipelinesOptimised moves, whoever ran TakeOptimisedPipelines)
        // or the device changes under it (a shutdown and a new run). A
        // handle handed out just before such a swap stays valid: replaced
        // pipelines are destroyed only at shutdown.
        struct PipelineCacheEntry
        {
            PipelineKey key;
            VkPipeline pipeline = VK_NULL_HANDLE;
            bool valid = false;
        };
        PipelineCacheEntry g_pipelineCache[4];
        uint32_t g_pipelineCursor = 0;
        uint64_t g_pipelineCacheOptimised = ~uint64_t(0);
        VkDevice g_pipelineCacheDevice = VK_NULL_HANDLE;

        // Four shaders a stage beside State::lastShader's one, on the same
        // terms: entries in g.shaders never move or leave until Shutdown
        // clears the map and lastShader with it, so a clear lastShader is
        // the epoch sentinel -- the widened cache goes with it.
        struct ShaderCacheEntry
        {
            uint64_t hash = 0;
            const Shader* shader = nullptr;
        };
        ShaderCacheEntry g_shaderCache[2][4];
        uint32_t g_shaderCursor[2]{};

        void RememberShader(uint32_t type, uint64_t hash, const Shader* shader)
        {
            ShaderCacheEntry* place = nullptr;
            for (ShaderCacheEntry& entry : g_shaderCache[type])
                if (!entry.shader || entry.hash == hash) { place = &entry; break; }
            if (!place) place = &g_shaderCache[type][g_shaderCursor[type]++ & 3];
            *place = { hash, shader };
        }

        struct PipelineCounters
        {
            uint64_t cacheHits = 0, mapHits = 0, misses = 0;
            uint64_t shaderHits = 0, shaderLookups = 0;
            uint64_t lastLogFrame = 0;
            bool primed = false;
        };
        PipelineCounters g_pipelineCounters;

        void MaybeLogPipelineCounters()
        {
            PipelineCounters& c = g_pipelineCounters;
            if (!c.primed)
            {
                c.primed = true;
                c.lastLogFrame = g.frames;
                return;
            }
            const uint64_t frames = g.frames - c.lastLogFrame;
            if (frames < 600) return;
            c.lastLogFrame = g.frames;
            const uint64_t lookups = c.cacheHits + c.mapHits + c.misses;
            if (lookups)
                LOGI("perf: pipeline lookups %llu a frame over %llu frames, last-key cache "
                     "%llu hits (%.0f%%), map %llu, misses %llu; shader cache %llu of %llu",
                     (unsigned long long)(lookups / frames),
                     (unsigned long long)frames,
                     (unsigned long long)c.cacheHits,
                     100.0 * double(c.cacheHits) / double(lookups),
                     (unsigned long long)c.mapHits,
                     (unsigned long long)c.misses,
                     (unsigned long long)c.shaderHits,
                     (unsigned long long)c.shaderLookups);
            c.cacheHits = c.mapHits = c.misses = 0;
            c.shaderHits = c.shaderLookups = 0;
        }
    }

    // A shader the title has not drawn with before here: taken from the ones
    // compiled when it was loaded (TakePrepared), or translated and compiled
    // now -- a stall, which is why the load-time path exists.
    const Shader* ShaderFor(shader::Type type, uint64_t hash, const uint32_t* code, size_t words)
    {
        if (!code || !words) return nullptr;
        const uint32_t stage = type == shader::Type::Pixel;
        auto& last = g.lastShader[stage];
        g_pipelineCounters.shaderLookups++;
        if (!last.shader)
            for (ShaderCacheEntry& entry : g_shaderCache[stage]) entry.shader = nullptr;
        if (last.shader && last.hash == hash)
        {
            g_pipelineCounters.shaderHits++;
            return last.shader;
        }
        for (const ShaderCacheEntry& entry : g_shaderCache[stage])
            if (entry.shader && entry.hash == hash)
            {
                last = { hash, entry.shader };
                g_pipelineCounters.shaderHits++;
                return entry.shader;
            }
        {
            std::lock_guard lock(g_shadersMutex);
            auto found = g.shaders.find(hash);
            if (found != g.shaders.end())
            {
                if (!found->second.module) return nullptr;
                last = { hash, &found->second };
                RememberShader(stage, hash, &found->second);
                return &found->second;
            }
        }

        Shader entry;
        if (!TakePrepared(hash, entry))
        {
            stutters::Timed timed(stutters::kShaders);
            const auto translateStart = std::chrono::steady_clock::now();
            entry = BuildShader(type, code, words);
            const uint64_t took = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - translateStart).count());
            g.translateMicroseconds += took;
            report::Add(report::kShader, took);
            g.shadersBuiltAtDraw++;
        }
        const bool ok = entry.module != VK_NULL_HANDLE;
        if (!ok)
            LOGW("renderer: %s shader %016llX not usable: %s",
                 type == shader::Type::Vertex ? "vertex" : "pixel",
                 (unsigned long long)hash,
                 entry.translation.ok ? "driver refused the module"
                                      : entry.translation.error.c_str());
        if (!ok && !entry.translation.ok)
        {
            // The microcode itself, so a rejected program can be decoded offline
            // (tools/xenos_shader.py): the control flow is at the front.
            std::string text;
            char word[12];
            for (size_t i = 0; i < words && i < 48; i++)
            {
                std::snprintf(word, sizeof word, "%08X ", uint32_t(code[i]));
                text += word;
            }
            LOGW("renderer: shader %016llX, %zu dwords: %s", (unsigned long long)hash, words, text.c_str());
        }
        std::lock_guard lock(g_shadersMutex);
        auto& stored = g.shaders.emplace(hash, std::move(entry)).first->second;
        if (ok)
        {
            last = { hash, &stored };
            RememberShader(stage, hash, &stored);
        }
        return ok ? &stored : nullptr;
    }

    VkCompareOp CompareOp(uint32_t function)
    {
        switch (function & 7)
        {
        case 0: return VK_COMPARE_OP_NEVER;
        case 1: return VK_COMPARE_OP_LESS;
        case 2: return VK_COMPARE_OP_EQUAL;
        case 3: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case 4: return VK_COMPARE_OP_GREATER;
        case 5: return VK_COMPARE_OP_NOT_EQUAL;
        case 6: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        default: return VK_COMPARE_OP_ALWAYS;
        }
    }

    // Xenos's stencil operations are Vulkan's, in the same order.
    VkStencilOp StencilOp(uint32_t op)
    {
        constexpr VkStencilOp kOps[8] = {
            VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE,
            VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP,
            VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP,
        };
        return kOps[op & 7];
    }

    VkBlendFactor BlendFactor(uint32_t factor)
    {
        switch (factor)
        {
        case 0:  return VK_BLEND_FACTOR_ZERO;
        case 1:  return VK_BLEND_FACTOR_ONE;
        case 4:  return VK_BLEND_FACTOR_SRC_COLOR;
        case 5:  return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 6:  return VK_BLEND_FACTOR_SRC_ALPHA;
        case 7:  return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 8:  return VK_BLEND_FACTOR_DST_COLOR;
        case 9:  return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 10: return VK_BLEND_FACTOR_DST_ALPHA;
        case 11: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 12: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case 13: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case 14: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case 15: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        case 16: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default: return VK_BLEND_FACTOR_ONE;
        }
    }

    VkBlendOp BlendOp(uint32_t op)
    {
        switch (op & 7)
        {
        case 1:  return VK_BLEND_OP_SUBTRACT;
        case 2:  return VK_BLEND_OP_MIN;
        case 3:  return VK_BLEND_OP_MAX;
        case 4:  return VK_BLEND_OP_REVERSE_SUBTRACT;
        default: return VK_BLEND_OP_ADD;
        }
    }

    VkPrimitiveTopology TopologyFor(uint32_t primitive)
    {
        switch (primitive)
        {
        case 1:  return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case 2:  return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case 3:  return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case 4:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case 5:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case 6:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        // A rectangle list is expanded into two triangles a rectangle before the
        // draw, so by here it is an ordinary triangle list.
        case 8:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case 12: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;      // line loop
        // A quad list is expanded into two triangles a quad, like a rectangle list.
        case 13: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        default: return VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
        }
    }

    DepthTests DepthTestsFor(uint32_t control)
    {
        const gpu::DepthControl depthControl{ control };
        DepthTests tests;
        tests.depthTest = depthControl.ZEnable();
        tests.depthWrite = depthControl.ZWrite();
        tests.depthCompare = CompareOp(depthControl.ZFunc());
        // The reference and the masks are set on their own. Back faces share
        // the front's operations unless the title gives them their own.
        tests.stencilTest = depthControl.StencilEnable();
        tests.front = { StencilOp(depthControl.StencilFail()), StencilOp(depthControl.StencilZPass()),
                        StencilOp(depthControl.StencilZFail()), CompareOp(depthControl.StencilFunc()),
                        0, 0, 0 };
        tests.back = tests.front;
        if (depthControl.BackfaceEnable())
            tests.back = { StencilOp(depthControl.StencilFailBack()),
                           StencilOp(depthControl.StencilZPassBack()),
                           StencilOp(depthControl.StencilZFailBack()),
                           CompareOp(depthControl.StencilFuncBack()), 0, 0, 0 };
        return tests;
    }

    void FacesFor(uint32_t modeCntl, VkCullModeFlags& cull, VkFrontFace& front)
    {
        const gpu::ModeCntl mode{ modeCntl };
        // A whole class of geometry missing and nothing else wrong is what a
        // winding read backwards looks like, so it is worth being able to take
        // the culling away in one run.
        static const bool noCull = diag::Flag("PES17_NO_CULL");
        cull = noCull ? 0u
                      : ((mode.CullFront() ? VK_CULL_MODE_FRONT_BIT : 0u) |
                         (mode.CullBack() ? VK_CULL_MODE_BACK_BIT : 0u));
        front = mode.FrontIsClockwise() ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    }

    PipelineState::PipelineState(const PipelineKey& key)
    {
        // Xenos has no fixed-function vertex input at all: the shader fetches its
        // own attributes out of set 2.
        assembly.topology = VkPrimitiveTopology(key.topology);
        // The guest's strip cut (primitive_restart.h). Without it the
        // restart index is fetched as a vertex past the copied window
        // and the strip joins to a garbage point -- long black
        // triangles across the match. Vulkan forbids the enable on
        // list topologies, so it is gated here as well as in the key.
        assembly.primitiveRestartEnable =
            (key.primitiveRestart && restart::TopologyCanRestart(key.topology))
                ? VK_TRUE : VK_FALSE;
        static constexpr VkViewport kDummyViewport{ 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
        static constexpr VkRect2D kDummyScissor{ {0, 0}, {1, 1} };
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        viewport.pViewports = &kDummyViewport;
        viewport.pScissors = &kDummyScissor;

        raster.polygonMode = VK_POLYGON_MODE_FILL;
        // Culling and winding are set per draw (FacesFor).
        raster.lineWidth = 1.0f;
        // Always on, and set per draw: a shadow map drawn without the title's
        // bias shadows the very surfaces it was rendered from.
        raster.depthBiasEnable = (key.depthFormat != VK_FORMAT_UNDEFINED) ? VK_TRUE : VK_FALSE;

        multisample.rasterizationSamples = VkSampleCountFlagBits(std::max(key.samples, 1u));
        // The tests themselves are set per draw (DepthTestsFor); `depth` stays empty.

        if (key.colourFormat != VK_FORMAT_UNDEFINED)
        {
            const gpu::BlendControl blend{ key.blendControl };
            attachment.blendEnable = !blend.IsPassThrough();
            attachment.srcColorBlendFactor = BlendFactor(blend.ColorSource());
            attachment.dstColorBlendFactor = BlendFactor(blend.ColorDestination());
            attachment.colorBlendOp = BlendOp(blend.ColorOp());
            attachment.srcAlphaBlendFactor = BlendFactor(blend.AlphaSource());
            attachment.dstAlphaBlendFactor = BlendFactor(blend.AlphaDestination());
            attachment.alphaBlendOp = BlendOp(blend.AlphaOp());
            // Four bits per target, ARGB on the console and RGBA here.
            const uint32_t mask = key.colourMask & 0xF;
            attachment.colorWriteMask =
                ((mask & 1) ? VK_COLOR_COMPONENT_R_BIT : 0u) |
                ((mask & 2) ? VK_COLOR_COMPONENT_G_BIT : 0u) |
                ((mask & 4) ? VK_COLOR_COMPONENT_B_BIT : 0u) |
                ((mask & 8) ? VK_COLOR_COMPONENT_A_BIT : 0u);
            blending.attachmentCount = 1;
            blending.pAttachments = &attachment;
        }
        else
        {
            blending.attachmentCount = 0;
            blending.pAttachments = nullptr;
        }

        static constexpr VkDynamicState kDynamicModern[] = {
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS,
            VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE_EXT,
            VK_DYNAMIC_STATE_FRONT_FACE_EXT, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT,
            VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT,
            VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT, VK_DYNAMIC_STATE_STENCIL_OP_EXT };
        static constexpr VkDynamicState kDynamicLegacy[] = {
            VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS,
            VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
            VK_DYNAMIC_STATE_STENCIL_REFERENCE };

        if (vk::pipeline::StaticStates())
        {
            dynamic.dynamicStateCount = uint32_t(std::size(kDynamicLegacy));
            dynamic.pDynamicStates = kDynamicLegacy;

            if (!vk::pipeline::LegacyMode())
            {
                // Dynamic rendering with the tests built in: the formats stand where a
                // render pass would.
                colourFormat = VkFormat(key.colourFormat);
                rendering.colorAttachmentCount = (key.colourFormat != VK_FORMAT_UNDEFINED) ? 1 : 0;
                rendering.pColorAttachmentFormats = (key.colourFormat != VK_FORMAT_UNDEFINED) ? &colourFormat : nullptr;
                rendering.depthAttachmentFormat = VkFormat(key.depthFormat);
                rendering.stencilAttachmentFormat = VkFormat(key.depthFormat);
            }

            FacesFor(key.modeCntl, raster.cullMode, raster.frontFace);

            if (key.depthFormat != VK_FORMAT_UNDEFINED)
            {
                const DepthTests tests = DepthTestsFor(key.depthControl);
                depth.depthTestEnable = tests.depthTest ? VK_TRUE : VK_FALSE;
                depth.depthWriteEnable = tests.depthWrite ? VK_TRUE : VK_FALSE;
                depth.depthCompareOp = tests.depthCompare;
                depth.stencilTestEnable = tests.stencilTest ? VK_TRUE : VK_FALSE;
                depth.front.failOp = tests.front.failOp;
                depth.front.passOp = tests.front.passOp;
                depth.front.depthFailOp = tests.front.depthFailOp;
                depth.front.compareOp = tests.front.compareOp;
                depth.back.failOp = tests.back.failOp;
                depth.back.passOp = tests.back.passOp;
                depth.back.depthFailOp = tests.back.depthFailOp;
                depth.back.compareOp = tests.back.compareOp;
            }
        }
        else
        {
            dynamic.dynamicStateCount = uint32_t(std::size(kDynamicModern));
            dynamic.pDynamicStates = kDynamicModern;

            // Dynamic rendering: the formats of the targets stand where a render
            // pass would.
            colourFormat = VkFormat(key.colourFormat);
            rendering.colorAttachmentCount = (key.colourFormat != VK_FORMAT_UNDEFINED) ? 1 : 0;
            rendering.pColorAttachmentFormats = (key.colourFormat != VK_FORMAT_UNDEFINED) ? &colourFormat : nullptr;
            rendering.depthAttachmentFormat = VkFormat(key.depthFormat);
            rendering.stencilAttachmentFormat = VkFormat(key.depthFormat);
        }
    }

    // The whole pipeline in one call, both shaders compiled for it: what a
    // device without pipeline libraries gets. `result`, where asked, is how
    // vkCreateGraphicsPipelines ended, so the sync experiment can tell a driver
    // out of memory (worth one retry) from a rejection (never again); a build
    // refused before the call leaves it VK_SUCCESS.
    VkPipeline BuildPipeline(const PipelineKey& key, const Shader& vertex, const Shader& pixel,
                             VkResult* result = nullptr)
    {
        if (result) *result = VK_SUCCESS;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex.module;
        stages[0].pName = "main";
        stages[1] = stages[0];
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = pixel.module;

        const PipelineState state(key);
        VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        info.pNext = vk::pipeline::LegacyMode() ? nullptr : &state.rendering;

        gpu::detail::SetCurrentDrawStage("Draw_EnsurePipeline_GetRenderPass");
        VkRenderPass renderPass = vk::pipeline::LegacyMode()
            ? GetRenderPass(VkFormat(key.colourFormat), VkFormat(key.depthFormat),
                            VkSampleCountFlagBits(std::max(key.samples, 1u)))
            : VK_NULL_HANDLE;

        if (vk::pipeline::LegacyMode() && !renderPass)
        {
            LOGE("renderer: legacy mode has no renderPass for pipeline %016llX/%016llX (c=%d, d=%d, s=%u)",
                 (unsigned long long)key.vertexShader, (unsigned long long)key.pixelShader,
                 key.colourFormat, key.depthFormat, key.samples);
            return VK_NULL_HANDLE;
        }

        info.renderPass = renderPass;
        info.subpass = 0;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &state.input;
        info.pInputAssemblyState = &state.assembly;
        info.pViewportState = &state.viewport;
        info.pRasterizationState = &state.raster;
        info.pMultisampleState = &state.multisample;
        info.pDepthStencilState = (key.depthFormat != VK_FORMAT_UNDEFINED) ? &state.depth : nullptr;
        info.pColorBlendState = (key.colourFormat != VK_FORMAT_UNDEFINED) ? &state.blending : nullptr;
        info.pDynamicState = &state.dynamic;
        info.layout = static_cast<VkPipelineLayout>(vk::pipeline::Layout());

        gpu::detail::SetCurrentDrawStage("Draw_EnsurePipeline_vkCreateGraphicsPipelines");
        const auto compileStart = std::chrono::steady_clock::now();
        LOGI("renderer: building pipeline %016llX/%016llX (c=%d, d=%d, topo=%u, s=%u, blend=%08X, mask=%X, depth=%08X, mode=%08X, pass=%p, cache=%p)...",
             (unsigned long long)key.vertexShader, (unsigned long long)key.pixelShader,
             key.colourFormat, key.depthFormat, key.topology, key.samples,
             key.blendControl, key.colourMask, key.depthControl, key.modeCntl,
             (void*)renderPass, vk::pipeline::Cache());

        VkPipeline built = VK_NULL_HANDLE;
        VkResult res = VK_SUCCESS;
        {
            std::lock_guard createLock(vk::pipeline::CreationMutex());
            void* pCache = vk::pipeline::Cache();
            if (pCache)
            {
                std::lock_guard cacheLock(vk::pipeline::CacheMutex());
                res = vkCreateGraphicsPipelines(g.device, static_cast<VkPipelineCache>(pCache),
                                                1, &info, nullptr, &built);
            }
            else
            {
                res = vkCreateGraphicsPipelines(g.device, VK_NULL_HANDLE,
                                                1, &info, nullptr, &built);
            }
        }
        const uint64_t tookMs = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - compileStart).count());
        gpu::detail::SetCurrentDrawStage("idle");
        if (res != VK_SUCCESS)
        {
            if (result) *result = res;
            LOGE("renderer: vkCreateGraphicsPipelines failed: %d (colour=%d, depth=%d, topo=%u, samples=%u) in %llu ms",
                 res, key.colourFormat, key.depthFormat, key.topology, key.samples, (unsigned long long)tookMs);
            return VK_NULL_HANDLE;
        }
        LOGI("renderer: built pipeline %016llX/%016llX in %llu ms (handle=%p)",
             (unsigned long long)key.vertexShader, (unsigned long long)key.pixelShader,
             (unsigned long long)tookMs, (void*)built);
        return built;
    }

    VkPipeline FindPipeline(const PipelineKey& key)
    {
        MaybeLogPipelineCounters();
        TakeOptimisedPipelines();
        if (g.device != g_pipelineCacheDevice ||
            g.pipelinesOptimised != g_pipelineCacheOptimised)
        {
            for (PipelineCacheEntry& entry : g_pipelineCache) entry.valid = false;
            g_pipelineCacheDevice = g.device;
            g_pipelineCacheOptimised = g.pipelinesOptimised;
        }
        for (const PipelineCacheEntry& entry : g_pipelineCache)
            if (entry.valid && entry.key == key)
            {
                g_pipelineCounters.cacheHits++;
                return entry.pipeline;
            }
        VkPipeline pipeline = VK_NULL_HANDLE;
        {
            std::lock_guard lock(g_pipelinesMutex);
            auto found = g.pipelines.find(key);
            if (found != g.pipelines.end()) pipeline = found->second;
        }
        if (!pipeline)
        {
            g_pipelineCounters.misses++;
            return VK_NULL_HANDLE;
        }
        g_pipelineCounters.mapHits++;
        PipelineCacheEntry* place = nullptr;
        for (PipelineCacheEntry& entry : g_pipelineCache)
            if (!entry.valid || entry.key == key) { place = &entry; break; }
        if (!place) place = &g_pipelineCache[g_pipelineCursor++ & 3];
        *place = { key, pipeline, true };
        return pipeline;
    }

    // One build of a key, with the two facts the sync experiment reads back: a
    // lost claim (`claimed`) and how the driver's call ended (`failure`). The
    // warmup and draw paths pass neither.
    namespace
    {
        VkPipeline EnsurePipelineBuild(const PipelineKey& key, const Shader& vertex, const Shader& pixel,
                                       bool* made, VkResult* failure, bool* claimed)
        {
            TakeOptimisedPipelines();
            {
                std::lock_guard lock(g_pipelinesMutex);
                auto found = g.pipelines.find(key);
                if (found != g.pipelines.end()) return found->second;
            }

            // One build of a key. If another thread already has it, this caller
            // skips: the draw that needed it skips this frame, as it would have
            // anyway, and the build in flight finishes it. The render thread never
            // waits here.
            if (!warmup::BeginBuild(key))
            {
                if (claimed) *claimed = false;
                return nullptr;
            }
            // Every way out of here releases the claim.
            struct Claim
            {
                const PipelineKey& key;
                explicit Claim(const PipelineKey& k) : key(k) {}
                ~Claim() { warmup::EndBuild(key); }
            } claim(key);

            if (made) *made = true;
            LOGI("renderer: pipeline miss for %016llX/%016llX (c=%d, d=%d, topo=%u, blend=%08X, mask=%X, depth=%08X, mode=%08X)",
                 (unsigned long long)key.vertexShader, (unsigned long long)key.pixelShader,
                 key.colourFormat, key.depthFormat, key.topology,
                 key.blendControl, key.colourMask, key.depthControl, key.modeCntl);

            const auto compileStart = std::chrono::steady_clock::now();
            stutters::Timed timed(stutters::kPipelines);
            // Linked from the two shaders' libraries, compiled when the title
            // loaded them, in well under a millisecond; or the whole pipeline
            // compiled here, on a device that cannot.
            VkResult res = VK_SUCCESS;
            VkPipeline built = vertex.library && pixel.library ? LinkPipeline(key, vertex, pixel, &res)
                                                               : BuildPipeline(key, vertex, pixel, &res);
            if (failure) *failure = res;
            const uint64_t took = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - compileStart).count());
            g.compileMicroseconds += took;
            report::Add(report::kPipeline, took);
            if (!built)
                LOGW("renderer: pipeline for %016llX/%016llX rejected",
                     (unsigned long long)key.vertexShader, (unsigned long long)key.pixelShader);

            {
                std::lock_guard lock(g_pipelinesMutex);
                if (built)
                    g.pipelines[key] = built;
            }
            return built;
        }
    }

    VkPipeline EnsurePipeline(const PipelineKey& key, const Shader& vertex, const Shader& pixel,
                              bool* made)
    {
        return EnsurePipelineBuild(key, vertex, pixel, made, nullptr, nullptr);
    }

    VkPipeline EnsurePipelineSync(const PipelineKey& key, const Shader& vertex, const Shader& pixel,
                                  bool* made, warmup::SyncFail* reason)
    {
        *reason = warmup::SyncFail::None;
        bool claimed = true;
        VkResult failure = VK_SUCCESS;
        VkPipeline built = EnsurePipelineBuild(key, vertex, pixel, made, &failure, &claimed);
        if (!built && !claimed) *reason = warmup::SyncFail::RaceLost;
        else if (!built)
            *reason = failure == VK_ERROR_OUT_OF_HOST_MEMORY || failure == VK_ERROR_OUT_OF_DEVICE_MEMORY
                          ? warmup::SyncFail::VkTransient
                          : warmup::SyncFail::VkDeterministic;
        return built;
    }

    namespace warmup
    {
        // Pipelines the worker built for draws, waiting for the render thread
        // to add them to g.recorded (TakeBuiltForDraws).
        std::vector<Recorded> g_builtForDraws;

        struct QueueItem
        {
            Recorded recorded;
            // Asked for by a draw that was skipped for want of it: compiled at
            // once, with no backpressure sleep after it.
            bool urgent = false;
            // Came from the skipped list. Its build is reported to the render
            // thread (g_builtForDraws) even when it waited behind backpressure,
            // so the entry that asked for it leaves the list the same way an
            // urgent one does.
            bool fromSkipped = false;
        };

        std::mutex g_warmupMutex;
        std::condition_variable g_warmupCv;
        std::deque<QueueItem> g_warmupQueue;
        std::thread g_warmupThread;
        std::atomic<bool> g_warmupRunning{ false };
        std::atomic<bool> g_warmupStopping{ false };
        std::atomic<bool> g_cutsceneActive{ false };

        std::atomic<uint32_t> g_statQueued{ 0 };
        std::atomic<uint32_t> g_statCompleted{ 0 };
        std::atomic<uint32_t> g_statMisses{ 0 };
        std::atomic<uint32_t> g_statLastCompileMs{ 0 };

        // Millisecond timestamp (steady_clock epoch) of the last render-thread
        // vkQueueSubmit. The warmup worker reads this to back off when the GPU
        // is busy serving render frames -- preventing the queue-saturation stalls
        // that trigger the device's ANR watchdog (Oppo Athena).
        std::atomic<int64_t> g_lastRenderSubmitMs{ 0 };

        // Records the render thread's submission time. Called from renderer_frame.cpp.
        void NoteRenderSubmit()
        {
            using namespace std::chrono;
            const int64_t ms = duration_cast<milliseconds>(
                steady_clock::now().time_since_epoch()).count();
            g_lastRenderSubmitMs.store(ms, std::memory_order_relaxed);
        }

        // ---- one build per key (EnsurePipeline) ----
        // A leaf mutex: held only to touch the set, never across a build, and
        // nothing else is locked while it is held. A thread that finds its key
        // here waits for that build; that is the one wait this set adds.
        std::mutex g_buildMutex;
        std::unordered_set<PipelineKey, WordsHash> g_building;

        bool BeginBuild(const PipelineKey& key)
        {
            std::lock_guard lock(g_buildMutex);
            return g_building.insert(key).second;
        }

        void EndBuild(const PipelineKey& key)
        {
            std::lock_guard lock(g_buildMutex);
            g_building.erase(key);
        }

        bool IsBuilding(const PipelineKey& key)
        {
            std::lock_guard lock(g_buildMutex);
            return g_building.find(key) != g_building.end();
        }



        // ---- the sync-compile experiment (PES17_SYNC_LARGE_PIPELINES) ----
        // Two paths build a missing pipeline on the frame that needs it, costed
        // differently. The experiment's switch path -- a large draw on a frame
        // already slow -- is a frame the player sees, so it is paced, capped,
        // and stops itself when one build is long enough to be a freeze in its
        // own right: the cooldown grows with the build that set it, a frame may
        // accumulate only so much, and the session spends 5000 ms or 100 builds
        // before it gives up. The first-draw path is the default, needs no
        // switch, and is not paced: no cooldown, no per-frame cap and no breaker
        // latch, only the session budget, the denylist and the retry wait.
        constexpr uint32_t kSyncBudgetMs = 5000, kSyncBudgetAttempts = 100;
        constexpr uint32_t kSyncBreakerMs = 150;
        // After a build, the next may start kSyncCooldownFactor times that
        // build's own time later, and never sooner than the floor. An empty
        // history (no successful build yet) paces nothing.
        constexpr uint32_t kSyncCooldownFactor = 8, kSyncCooldownFloorMs = 20;
        // A key whose build the driver ran out of memory for is not retried
        // until this many frames have passed.
        constexpr uint32_t kSyncRetryFrames = 30;
        // The most one frame may spend on sync builds before the rest of its
        // draws skip as usual (the breaker's worst case adds one build to this).
        constexpr uint32_t kSyncFrameCapMs = 40;

        namespace
        {
            struct FailInfo
            {
                SyncFail reason = SyncFail::None;
                uint64_t lastFailFrame = 0;
                uint32_t retries = 0;
            };
            // The session's spending, which the State counters cannot hold: those
            // are the 600-swap window's and are reset with lastDraws. Only the
            // render thread (renderer_draw.cpp's Draw) touches any of this.
            struct SyncBudget
            {
                std::chrono::steady_clock::time_point cooldownUntil{};   // the end of the last successful build
                uint32_t totalMs = 0, attempts = 0;             // of the session
                bool logged = false;                            // the first build
                // The frame whose sync builds are accumulating, and how long
                // they have taken so far.
                uint64_t accumFrame = UINT64_MAX;
                uint32_t accumMs = 0;
                // Not tried again (or not until the retry wait has passed). A
                // race lost is not here: the worker is building that key.
                std::map<PipelineKey, FailInfo> failed;
                // Each refusal is said once a session, not once a frame.
                bool loggedBudget = false, loggedDeny = false, loggedRetryWait = false,
                     loggedCooldown = false, loggedFrameCap = false;
            };
            SyncBudget g_sync;
        }

        // True once this frame has spent over the cap on sync builds. Also
        // checked by SyncCompileAllowed; the draw asks first, before taking the
        // build lock.
        bool SyncFrameCapped()
        {
            if (g_sync.accumFrame != g.frames || g_sync.accumMs <= kSyncFrameCapMs) return false;
            if (!g_sync.loggedFrameCap)
            {
                g_sync.loggedFrameCap = true;
                LOGI("renderer: sync build denied: this frame already spent %u ms on them (cap %u ms)",
                     g_sync.accumMs, kSyncFrameCapMs);
            }
            return true;
        }

        // A read of the pacing; the attempt is charged by NoteSyncCompile once
        // it has been made, so asking twice costs nothing. firstDraw is the
        // first draw into a target: the cooldown and the frame cap pace a run
        // of builds and are not asked about it; the denylist, the retry wait
        // and the session budget still are. A refusal is logged once a
        // session, which is the only thing this writes.
        bool SyncCompileAllowed(const PipelineKey& key, bool firstDraw)
        {
            const auto failed = g_sync.failed.find(key);
            if (failed != g_sync.failed.end())
            {
                const FailInfo& info = failed->second;
                if (info.reason == SyncFail::VkDeterministic)
                {
                    if (!g_sync.loggedDeny)
                    {
                        g_sync.loggedDeny = true;
                        LOGI("renderer: sync build denied for the rest of the session:"
                             " %016llX/%016llX is not tried again",
                             (unsigned long long)key.vertexShader,
                             (unsigned long long)key.pixelShader);
                    }
                    return false;
                }
                // A driver out of memory may have it back: one retry, not
                // before kSyncRetryFrames frames have passed.
                if (g.frames - info.lastFailFrame < kSyncRetryFrames)
                {
                    if (!g_sync.loggedRetryWait)
                    {
                        g_sync.loggedRetryWait = true;
                        LOGI("renderer: sync build waits %u frames after a driver out-of-memory failure",
                             kSyncRetryFrames);
                    }
                    return false;
                }
            }
            if (g_sync.attempts >= kSyncBudgetAttempts || g_sync.totalMs >= kSyncBudgetMs)
            {
                if (!g_sync.loggedBudget)
                {
                    g_sync.loggedBudget = true;
                    LOGI("renderer: sync build denied for the rest of the session: budget exhausted"
                         " (%u ms / %u attempts)", kSyncBudgetMs, kSyncBudgetAttempts);
                }
                return false;
            }
            if (!firstDraw && std::chrono::steady_clock::now() < g_sync.cooldownUntil)
            {
                if (!g_sync.loggedCooldown)
                {
                    g_sync.loggedCooldown = true;
                    LOGI("renderer: sync build paced: the cooldown after the last build has not passed");
                }
                return false;
            }
            return firstDraw || !SyncFrameCapped();
        }

        void NoteSyncCompile(const PipelineKey& key, uint32_t targetWidth, bool built,
                             uint32_t elapsedMs, SyncFail reason, bool firstDraw)
        {
            // A lost race spent nothing: another thread is building this key,
            // and the draw skips this frame as it would have.
            if (reason == SyncFail::RaceLost) return;

            g.syncAttempts++;
            g.syncTotalMs += elapsedMs;
            if (elapsedMs > g.syncMaxMs) g.syncMaxMs = elapsedMs;
            g_sync.attempts++;
            g_sync.totalMs += elapsedMs;
            if (g_sync.accumFrame != g.frames)
            {
                g_sync.accumFrame = g.frames;
                g_sync.accumMs = 0;
            }
            g_sync.accumMs += elapsedMs;
            if (built)
            {
                // The draw goes on to use it. One sync build a frame is the
                // switch path's rule; a first-draw build is bounded by the
                // session budget, the denylist and the retry wait instead, with
                // no per-frame cap, no cooldown and no breaker, so a frame may
                // hold more than one.
                g.syncOk++;
                g.lastSyncFrame = g.frames;
                g_sync.failed.erase(key);
                g_sync.cooldownUntil = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(std::max(kSyncCooldownFactor * elapsedMs, kSyncCooldownFloorMs));
                // The first draw's build is rare enough (about one a match) to
                // report every time: the once-a-session line below may have gone
                // to another build, hiding the one the kit needed.
                if (firstDraw)
                {
                    LOGI("renderer: first-draw pipeline built: %016llX/%016llX into a %u px"
                         " surface in %u ms",
                         (unsigned long long)key.vertexShader,
                         (unsigned long long)key.pixelShader, targetWidth, elapsedMs);
                }
                if (!g_sync.logged)
                {
                    g_sync.logged = true;
                    LOGI("renderer: built a missing pipeline on the frame that needed it:"
                         " %016llX/%016llX into a %u px surface in %u ms",
                         (unsigned long long)key.vertexShader,
                         (unsigned long long)key.pixelShader, targetWidth, elapsedMs);
                }
            }
            else if (reason == SyncFail::VkTransient)
            {
                // One retry after the wait; failing that again is permanent.
                FailInfo& info = g_sync.failed[key];
                info.lastFailFrame = g.frames;
                info.retries++;
                info.reason = info.retries > 1 ? SyncFail::VkDeterministic : SyncFail::VkTransient;
            }
            else
            {
                // Not tried again this session: the draw below skips as it would
                // have, and the warmup worker builds it in the background.
                FailInfo& info = g_sync.failed[key];
                info.reason = SyncFail::VkDeterministic;
                info.lastFailFrame = g.frames;
                info.retries++;
                // A later run would be refused the same way, so the record that
                // asked for this key is not worth keeping: drop it rather than
                // retry it once per session.
                const Recorded refused{ key.vertexShader, key.pixelShader, key.colourFormat,
                                        key.depthFormat, key.topology, key.depthControl,
                                        key.blendControl, key.colourMask, key.modeCntl, key.samples };
                ForgetSkipped(refused);
            }
            // A first-draw build that is slow still charges the budget and sets
            // its cooldown; only the latch is withheld. A composition the title
            // never repeats matters more than the session-wide latch, and the
            // 5000 ms budget already bounds it.
            if (elapsedMs > kSyncBreakerMs && !g.syncBroken && !firstDraw)
            {
                // The frame is finished normally and the pipeline, if it was made,
                // is drawn; nothing more is compiled on the render thread.
                g.syncBroken = true;
                LOGI("renderer: a sync pipeline build took %u ms; the rest of this session"
                     " builds them in the background", elapsedMs);
            }
        }

        void SyncCompileSpend(uint32_t& totalMs, uint32_t& attempts)
        {
            totalMs = g_sync.totalMs;
            attempts = g_sync.attempts;
        }

        // A new run starts with none of the last one's spending, denials, frame
        // memory or latch. State is static and survives Shutdown, so this is
        // called from there.
        void ResetSyncCompile()
        {
            g_sync = SyncBudget{};
            g.syncBroken = false;
            g.lastSyncFrame = UINT64_MAX;
        }

        // True if the render thread has submitted a frame recently enough that the
        // GPU is likely still busy with rendering work.
        bool RenderActive()
        {
            using namespace std::chrono;
            const int64_t nowMs = duration_cast<milliseconds>(
                steady_clock::now().time_since_epoch()).count();
            const int64_t lastMs = g_lastRenderSubmitMs.load(std::memory_order_relaxed);
            // 150 ms: about 9 frames at 60 FPS. If we haven't heard from the
            // render thread in that window, assume it is idling (cutscene load).
            return (nowMs - lastMs) < 150;
        }

        void Worker()
        {
            platform::LowerThreadPriority();
            platform::SetThreadAffinity(platform::ThreadAffinityRole::WorkerCore);
            LOGI("warmup: scheduler worker thread started");
            while (!g_warmupStopping.load(std::memory_order_relaxed))
            {
                QueueItem item{};
                {
                    std::unique_lock lock(g_warmupMutex);
                    g_warmupCv.wait(lock, [] {
                        return g_warmupStopping.load(std::memory_order_relaxed) ||
                               !g_warmupQueue.empty();
                    });

                    if (g_warmupStopping.load(std::memory_order_relaxed))
                        break;

                    if (g_warmupQueue.empty())
                        continue;

                    item = g_warmupQueue.front();
                    g_warmupQueue.pop_front();
                }

                PipelineKey key;
                key.vertexShader = item.recorded.vertexShader;
                key.pixelShader = item.recorded.pixelShader;
                key.colourFormat = item.recorded.colourFormat;
                key.depthFormat = item.recorded.depthFormat;
                key.topology = item.recorded.topology;
                key.blendControl = item.recorded.blendControl;
                key.colourMask = item.recorded.colourMask;
                key.samples = item.recorded.samples;
                key.primitiveRestart = restart::EnabledForTopology(
                    item.recorded.modeCntl, key.topology) ? 1 : 0;
                if (vk::pipeline::StaticStates())
                {
                    key.depthControl = item.recorded.depthControl;
                    key.modeCntl = item.recorded.modeCntl;
                }

                // Check if already created
                {
                    std::lock_guard lock(g_pipelinesMutex);
                    if (g.pipelines.find(key) != g.pipelines.end())
                        continue;
                }

                Shader vertexCopy{};
                Shader pixelCopy{};
                bool foundShaders = false;
                {
                    std::lock_guard lock(g_shadersMutex);
                    auto vIt = g.shaders.find(key.vertexShader);
                    auto pIt = g.shaders.find(key.pixelShader);
                    if (vIt != g.shaders.end() && vIt->second.module &&
                        pIt != g.shaders.end() && pIt->second.module)
                    {
                        vertexCopy = vIt->second;
                        pixelCopy = pIt->second;
                        foundShaders = true;
                    }
                }

                if (!foundShaders)
                    continue;

                const auto start = std::chrono::steady_clock::now();
                bool made = false;
                VkPipeline built = EnsurePipeline(key, vertexCopy, pixelCopy, &made);
                const uint32_t tookMs = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start).count());

                if (built && made && (item.urgent || item.fromSkipped))
                {
                    // Built because a draw asked, or because the skipped list
                    // did: it belongs in the shader cache, so the next run
                    // prewarms it (the render thread adds it).
                    std::lock_guard lock(g_warmupMutex);
                    g_builtForDraws.push_back(item.recorded);
                }
                if (built && made)
                {
                    const uint32_t c = g_statCompleted.fetch_add(1, std::memory_order_relaxed) + 1;
                    g_statLastCompileMs.store(tookMs, std::memory_order_relaxed);
                    LOGI("warmup: precompiled pipeline %016llX/%016llX in %u ms (%u of %u ready)",
                         (unsigned long long)key.vertexShader, (unsigned long long)key.pixelShader,
                         tookMs, c, g_statQueued.load(std::memory_order_relaxed));

                    vk::pipeline::SaveCacheThrottled();
                }

                // Backpressure: when the render thread is actively submitting
                // frames the GPU command queue is shared and can saturate,
                // causing vkQueueSubmit on the render thread to block for 100-
                // 700 ms -- which trips the OS ANR watchdog on this device.
                //
                // Strategy:
                //  - Cutscene / loading (no render submissions): compile fast,
                //    sleep only 10 ms between pipelines.
                //  - Active gameplay (render submitting within last 150 ms):
                //    sleep at least 200 ms regardless of compile time, to give
                //    the GPU time to drain its render work between compilations.
                //    If the last compilation was especially heavy (>150 ms on
                //    the CPU side -- a sign the GPU was busy too), add an extra
                //    cooldown proportional to that time.
                //  - Default (render not recently active but not in cutscene):
                //    sleep 35 ms.
                // A pipeline a draw is waiting for is not warmup: every 200 ms
                // spent sleeping after one is 200 ms of that draw missing. A goal
                // celebration needing thirty new pipelines left its players
                // invisible for six seconds. The next urgent one follows at once;
                // only speculative prewarming backs off.
                if (item.urgent) continue;
                int sleepMs;
                if (warmup::g_cutsceneActive.load(std::memory_order_relaxed))
                {
                    sleepMs = 10;
                }
                else if (RenderActive())
                {
                    // Base 200 ms + half the compile time so a 500 ms compile
                    // gives 450 ms of recovery rather than hammering immediately.
                    // 25 ms: about 245 saved PES pipelines then compile in the
                    // minute of menus before a match, where 200 ms each left
                    // most of the intro to compile on demand (players missing,
                    // effects popping in). MW2's 200 ms guarded a device whose
                    // vkQueueSubmit blocked while compiling; the Snapdragon 865's does not.
                    sleepMs = 25 + int(tookMs / 4);
                }
                else
                {
#ifdef PES17_ANDROID
                    // On mobile SoCs, allow 120 ms thermal dissipation between cold compilations
                    // to prevent aggressive OS thermal throttling (e.g. MediaTek/Realme horae at 44C+).
                    sleepMs = 15;
#else
                    sleepMs = 35;
#endif
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
                if (sleepMs >= 200)
                    LOGI("warmup: render-active backpressure -- slept %d ms after %u ms compile",
                         sleepMs, tookMs);
            }
            LOGI("warmup: scheduler worker thread exiting");
        }
    }

    void StartWarmupScheduler()
    {
        std::lock_guard lock(warmup::g_warmupMutex);
        if (warmup::g_warmupRunning.load()) return;
        warmup::g_warmupStopping.store(false);
        warmup::g_warmupRunning.store(true);
        warmup::g_warmupThread = std::thread(warmup::Worker);
    }

    std::vector<Recorded> TakeBuiltForDraws()
    {
        std::lock_guard lock(warmup::g_warmupMutex);
        std::vector<Recorded> out;
        out.swap(warmup::g_builtForDraws);
        return out;
    }

    PipelineKey KeyOfRecorded(const Recorded& rec)
    {
        PipelineKey key;
        key.vertexShader = rec.vertexShader;
        key.pixelShader = rec.pixelShader;
        key.colourFormat = rec.colourFormat;
        key.depthFormat = rec.depthFormat;
        key.topology = rec.topology;
        key.blendControl = rec.blendControl;
        key.colourMask = rec.colourMask;
        key.samples = rec.samples;
        key.primitiveRestart =
            restart::EnabledForTopology(rec.modeCntl, key.topology) ? 1 : 0;
        if (vk::pipeline::StaticStates())
        {
            key.depthControl = rec.depthControl;
            key.modeCntl = rec.modeCntl;
        }
        return key;
    }

    uint32_t WarmupQueueLength()
    {
        std::lock_guard lock(warmup::g_warmupMutex);
        return uint32_t(warmup::g_warmupQueue.size());
    }

    void EnqueuePipelineWarmup(const Recorded& rec, bool highPriority)
    {
        {
            std::lock_guard lock(warmup::g_warmupMutex);
            for (auto it = warmup::g_warmupQueue.begin(); it != warmup::g_warmupQueue.end(); ++it)
            {
                const auto& item = *it;
                if (item.recorded.vertexShader == rec.vertexShader &&
                    item.recorded.pixelShader == rec.pixelShader &&
                    item.recorded.colourFormat == rec.colourFormat &&
                    item.recorded.depthFormat == rec.depthFormat &&
                    item.recorded.topology == rec.topology &&
                    item.recorded.blendControl == rec.blendControl &&
                    item.recorded.colourMask == rec.colourMask &&
                    item.recorded.modeCntl == rec.modeCntl &&
                    item.recorded.depthControl == rec.depthControl &&
                    item.recorded.samples == rec.samples)
                {
                    // Already queued as prewarm: a draw now wants it, so it goes
                    // to the front as urgent.
                    if (highPriority && !item.urgent)
                    {
                        warmup::QueueItem promoted{ item.recorded, true };
                        warmup::g_warmupQueue.erase(it);
                        warmup::g_warmupQueue.push_front(promoted);
                        warmup::g_warmupCv.notify_all();
                    }
                    return;
                }
            }
            if (highPriority)
                warmup::g_warmupQueue.push_front({ rec, true });
            else
                warmup::g_warmupQueue.push_back({ rec, false });
            warmup::g_statQueued.fetch_add(1, std::memory_order_relaxed);
        }
        StartWarmupScheduler();
        warmup::g_warmupCv.notify_all();
    }

    void StopWarmupScheduler()
    {
        {
            std::lock_guard lock(warmup::g_warmupMutex);
            if (!warmup::g_warmupRunning.load()) return;
            warmup::g_warmupStopping.store(true);
            warmup::g_warmupCv.notify_all();
        }
        if (warmup::g_warmupThread.joinable())
            warmup::g_warmupThread.join();
        warmup::g_warmupRunning.store(false);
    }

    void SetCutsceneActive(bool active)
    {
        warmup::g_cutsceneActive.store(active, std::memory_order_relaxed);
    }

    void NoteRenderSubmit()
    {
        warmup::NoteRenderSubmit();
    }

    WarmupStats GetWarmupStats()
    {
        WarmupStats s;
        s.queued = warmup::g_statQueued.load(std::memory_order_relaxed);
        s.completed = warmup::g_statCompleted.load(std::memory_order_relaxed);
        s.misses = warmup::g_statMisses.load(std::memory_order_relaxed);
        s.lastCompileMs = warmup::g_statLastCompileMs.load(std::memory_order_relaxed);
        s.cutsceneActive = warmup::g_cutsceneActive.load(std::memory_order_relaxed);
        return s;
    }

    // PES17_SHADER_CACHE=<file> records every pipeline a run needed and rebuilds
    // them at start-up on the next -- the "compiling shaders" pass the console
    // never needed. It cannot be built from the shaders alone: a pipeline is a
    // shader pair *and* the state it is drawn with, and a previous run is the only
    // place that state exists.
    const char* ShaderCachePath()
    {
        static const char* path = env::Text("PES17_SHADER_CACHE");
        return path;
    }

    constexpr uint32_t kCacheMagic = 0x32574D53;   // 'SMW2'
    constexpr uint32_t kCacheVersion = 11;   // 3: a vertex program ends by turning
                                            // window coordinates into clip space
                                            // 5: pixel programs load the param gen register
                                            // 7: (6 reverted)

    // The render thread asks for this after every few new pipelines, and each
    // write is the whole file: with a warmup running that was a dozen writes in
    // a few seconds on the thread that draws. At most one in 30 s now; the rest
    // wait (g_shaderCacheDirty) for the pause flush or the shutdown's.
    namespace { bool g_shaderCacheDirty = false; }

    void WriteShaderCache(bool force)
    {
        const char* path = ShaderCachePath();
        if (!path || g.recorded.empty()) return;
        static auto lastWrite = std::chrono::steady_clock::now() - std::chrono::seconds(60);
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - lastWrite < std::chrono::seconds(30)) { g_shaderCacheDirty = true; return; }
        lastWrite = now;
        g_shaderCacheDirty = false;
        const std::string tmpPath = std::string(path) + ".tmp";
        std::FILE* file = std::fopen(tmpPath.c_str(), "wb");
        if (!file) return;

        bool writeOk = true;
        const uint32_t header[4] = { kCacheMagic, kCacheVersion,
                                     uint32_t(g.shaders.size()), uint32_t(g.recorded.size()) };
        if (std::fwrite(header, sizeof header, 1, file) != 1) writeOk = false;
        for (const auto& [hash, shader] : g.shaders)
        {
            if (!writeOk) break;
            const uint32_t entry[2] = { uint32_t(shader.type == shader::Type::Pixel),
                                        uint32_t(shader.code.size()) };
            if (std::fwrite(&hash, sizeof hash, 1, file) != 1 ||
                std::fwrite(entry, sizeof entry, 1, file) != 1 ||
                (shader.code.size() && std::fwrite(shader.code.data(), 4, shader.code.size(), file) != shader.code.size()))
            {
                writeOk = false;
                break;
            }
        }
        if (writeOk && !g.recorded.empty())
        {
            if (std::fwrite(g.recorded.data(), sizeof(Recorded), g.recorded.size(), file) != g.recorded.size())
                writeOk = false;
        }

        if (std::fclose(file) != 0) writeOk = false;

        if (writeOk)
        {
            if (std::rename(tmpPath.c_str(), path) == 0)
            {
                LOGI("renderer: wrote %zu shaders and %zu pipelines to %s",
                     g.shaders.size(), g.recorded.size(), path);
            }
            else
            {
                LOGW("renderer: failed to commit shader cache to %s", path);
                std::remove(tmpPath.c_str());
            }
        }
        else
        {
            LOGW("renderer: failed writing shader cache, removing temporary file");
            std::remove(tmpPath.c_str());
        }

        // Commit driver's persistent pipeline cache alongside recipes
        vk::pipeline::SaveCache();
    }

    void FlushShaderCache()
    {
        if (g_shaderCacheDirty) WriteShaderCache(true);
        warmup::FlushSkippedRecords();
        vk::pipeline::FlushCache();
    }

    // ---- the pipelines a run skipped for want of, kept for the next ----
    // The shader cache records the pipelines a run built. This records the ones
    // the asynchronous skip path wanted and did not have: a frame-sized surface
    // skipped while its pipeline compiles is a hole in one frame. A small
    // surface is built on the frame that needs it, and a refused pipeline is
    // refused the same way every session, so neither is recorded -- a retry per
    // run would buy nothing. The list sits beside the shader cache and is
    // rebuilt at the next load, before the title asks for any of it.
    namespace warmup
    {
        namespace
        {
            // Beside the shader cache, which the app points at its files folder;
            // the app's files folder when no shader cache is named (a desktop run
            // has none, and persists nothing).
            const char* SkipCachePath()
            {
                static const std::string path = [] {
                    std::string folder;
                    if (const char* cache = ShaderCachePath())
                    {
                        const std::string text(cache);
                        const size_t slash = text.find_last_of("/\\");
                        // The directory with its separator kept, so a bare file
                        // name means the working directory and a root-relative
                        // one keeps its root.
                        folder = slash == std::string::npos ? std::string(".") : text.substr(0, slash + 1);
                    }
#ifdef PES17_ANDROID
                    if (folder.empty())
                    {
                        // An app whose files folder is not known yet persists
                        // nothing rather than a path rooted at "/".
                        const std::string& files = android::GetPaths().files;
                        if (!files.empty()) folder = files + "/";
                    }
#endif
                    return folder.empty() ? std::string() : folder + "skipped_pipelines.bin";
                }();
                return path.empty() ? nullptr : path.c_str();
            }

            // The two state registers a pipeline bakes only where StaticStates()
            // bakes them. Elsewhere KeyOfRecorded ignores them, so two records
            // that differ only there are one pipeline and the list keeps one
            // entry: otherwise the same pipeline could sit in the file twice and
            // ForgetSkipped would never remove it.
            void NormalizeIdentity(skipped::Record& record)
            {
                if (vk::pipeline::StaticStates()) return;
                record.depthControl = 0;
                record.modeCntl = 0;
            }

            // A recipe in the module's shape (skipped_keys.h), which does not
            // see Recorded. Field for field, in the same order.
            skipped::Record ToSkipped(const Recorded& rec)
            {
                skipped::Record record;
                record.vertexShader = rec.vertexShader;
                record.pixelShader = rec.pixelShader;
                record.colourFormat = rec.colourFormat;
                record.depthFormat = rec.depthFormat;
                record.topology = rec.topology;
                record.depthControl = rec.depthControl;
                record.blendControl = rec.blendControl;
                record.colourMask = rec.colourMask;
                record.modeCntl = rec.modeCntl;
                record.samples = rec.samples;
                NormalizeIdentity(record);
                return record;
            }

            Recorded FromSkipped(const skipped::Record& record)
            {
                Recorded rec;
                rec.vertexShader = record.vertexShader;
                rec.pixelShader = record.pixelShader;
                rec.colourFormat = record.colourFormat;
                rec.depthFormat = record.depthFormat;
                rec.topology = record.topology;
                rec.depthControl = record.depthControl;
                rec.blendControl = record.blendControl;
                rec.colourMask = record.colourMask;
                rec.modeCntl = record.modeCntl;
                rec.samples = record.samples;
                return rec;
            }

            // The two shapes are copied field for field, so a byte count that
            // differs means a field was added to one and not the other -- and a
            // file written by this build would then not read as the same record.
            static_assert(sizeof(skipped::Record) == sizeof(Recorded),
                          "a skipped record mirrors a recorded pipeline");

            // The render thread's list. A skipped draw's key repeats every frame,
            // and the dedupe means a repeat is not a change. Changes are only
            // counted here: the file is written at the pause flush and at
            // shutdown, never on the draw that changed it.
            skipped::List g_skipped;
            uint32_t g_skippedChanges = 0;

            // At most this many of the load's records go to the worker as urgent,
            // which skips its backpressure sleep: the rest wait behind it like
            // any prewarm, so a long list cannot push the GPU queue into the
            // stall that trips the device's ANR watchdog.
            constexpr size_t kSkippedUrgent = 16;

            void MarkSkippedChanged() { ++g_skippedChanges; }

            // The load hands its remainder over at once: one lock and one lookup
            // per record, rather than EnqueuePipelineWarmup's walk of the queue
            // for each of them (which makes the insert O(n x queue)). The first
            // `urgent` go to the front as urgent and the rest to the back; both
            // are flagged as the skipped list's, so the worker reports their
            // builds like a draw's.
            void EnqueueSkipped(const std::vector<Recorded>& records, size_t urgent)
            {
                if (records.empty()) return;
                size_t added = 0;
                {
                    std::lock_guard lock(g_warmupMutex);
                    // A record already waiting is the same pipeline: the shader
                    // cache's own prewarm queued it, and g.recordedKeys would
                    // have pruned it before this. KeyOfRecorded is the identity
                    // the worker builds with.
                    std::unordered_set<PipelineKey, WordsHash> waiting;
                    waiting.reserve(g_warmupQueue.size() + records.size());
                    for (const QueueItem& item : g_warmupQueue)
                        waiting.insert(KeyOfRecorded(item.recorded));
                    for (size_t i = 0; i < records.size(); i++)
                    {
                        if (!waiting.insert(KeyOfRecorded(records[i])).second) continue;
                        if (i < urgent)
                            g_warmupQueue.push_front({ records[i], true, true });
                        else
                            g_warmupQueue.push_back({ records[i], false, true });
                        ++added;
                    }
                    g_statQueued.fetch_add(uint32_t(added), std::memory_order_relaxed);
                }
                g_warmupCv.notify_all();
                if (added) StartWarmupScheduler();
            }
        }

        void FlushSkippedRecords()
        {
            const char* path = SkipCachePath();
            if (!path)
            {
                // Nowhere to write: not a debt to retry.
                g_skippedChanges = 0;
                return;
            }
            if (!g_skippedChanges) return;
            // A write that fails is retried by the next flush: the previous
            // file is still whole and is not replaced by a part one.
            if (!skipped::Save(path, g_skipped)) return;
            g_skippedChanges = 0;
            LOGI("renderer: skipped pipelines: wrote %zu keys", g_skipped.records.size());
        }

        void NoteSkippedRecord(const Recorded& rec)
        {
            const PipelineKey key = KeyOfRecorded(rec);
            // A key this session's sync path refused deterministically will be
            // refused again -- recording it would only buy a retry every run.
            const auto denied = g_sync.failed.find(key);
            if (denied != g_sync.failed.end() &&
                denied->second.reason == SyncFail::VkDeterministic)
                return;
            // Already a pipeline the shader cache holds: prewarming it again is
            // that cache's job, and the skip report's `rec 1` says why the build
            // did not happen. Keeping it here would only grow the file.
            if (g.recordedKeys.find(key) != g.recordedKeys.end()) return;
            if (!g_skipped.Add(ToSkipped(rec))) return;   // the same key again: no change
            MarkSkippedChanged();
        }

        void ForgetSkipped(const Recorded& rec)
        {
            if (g_skipped.Remove(ToSkipped(rec))) MarkSkippedChanged();
        }

        // The load's last step, with every shader the cache holds already in
        // g.shaders: an entry whose pair is there can be built now, and one
        // whose pair is not is kept for a run that loads it. The synchronous
        // part is bounded by attempts -- not successes -- and by the deadline,
        // which applies whichever pipeline path built them (libraries or not),
        // and runs while the title starts, not in a match. The rest goes to the
        // warmup worker, the first few urgent and the rest behind its
        // backpressure.
        void LoadSkippedRecords()
        {
            const auto loadStarted = std::chrono::steady_clock::now();
            g_skipped = skipped::List{};
            g_skippedChanges = 0;
            const char* path = SkipCachePath();
            if (!path) return;

            skipped::List loaded;
            switch (skipped::Load(path, loaded))
            {
            case skipped::LoadResult::Ok: break;
            case skipped::LoadResult::Missing: return;    // the first run
            case skipped::LoadResult::Invalid:
                // Cut short by a write that did not finish, or not this build's:
                // nothing from it is trusted. The next change overwrites it.
                LOGW("renderer: skipped pipeline list is not one this build wrote, ignoring it");
                return;
            }

            // A file another build wrote may carry the state registers that this
            // one does not bake: identity is normalised the way NoteSkippedRecord
            // normalises a recipe, so ForgetSkipped can still find these.
            for (skipped::Record& record : loaded.records) NormalizeIdentity(record);

            const size_t stored = loaded.records.size();
            // This run's shader cache already holds them: that is PrewarmFromCache's
            // job, and the file is rewritten below without them, so a key leaves
            // the list once its pipeline exists.
            const size_t alreadyRecorded = loaded.Prune([](const skipped::Record& record) {
                return g.recordedKeys.find(KeyOfRecorded(FromSkipped(record))) != g.recordedKeys.end();
            });

            // The instant-boot budget this device is sized for, overridden by the
            // skipped list's own switches and clamped: a value past these bounds
            // would turn the load into the freeze the budget exists to prevent.
            uint32_t maxSync = 15, deadlineMs = 250;
#ifdef PES17_ANDROID
            android::perf::PrewarmBudget(maxSync, deadlineMs);
#endif
            maxSync = uint32_t(std::min<uint64_t>(env::Number("PES17_SKIPPED_PREWARM_MAX", maxSync), 5000));
            deadlineMs = uint32_t(std::min<uint64_t>(
                env::Number("PES17_SKIPPED_PREWARM_MS", deadlineMs), 60000));
            maxSync = std::min(maxSync, skipped::kMaxRecords);

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadlineMs);
            uint32_t tried = 0, built = 0, noShader = 0;
            std::vector<Recorded> warm;    // for the worker, once the walk is done
            std::vector<skipped::Record> keep;
            keep.reserve(loaded.records.size());
            for (const skipped::Record& record : loaded.records)
            {
                auto vertex = g.shaders.find(record.vertexShader);
                auto pixel = g.shaders.find(record.pixelShader);
                if (vertex == g.shaders.end() || pixel == g.shaders.end() ||
                    !vertex->second.module || !pixel->second.module)
                {
                    // The title has not loaded this pair yet: keep it for a run
                    // that has.
                    ++noShader;
                    keep.push_back(record);
                    continue;
                }
                const Recorded rec = FromSkipped(record);
                const PipelineKey key = KeyOfRecorded(rec);
                // An attempt, not a build: a pair that fails here still spends
                // the bound, and a rejection cannot make the load run long.
                if (tried < maxSync && std::chrono::steady_clock::now() < deadline)
                {
                    ++tried;
                    if (EnsurePipeline(key, vertex->second, pixel->second))
                    {
                        // Built now, it belongs in the shader cache the way
                        // PrewarmFromCache's own synchronous builds do.
                        ++built;
                        g.recorded.push_back(rec);
                        g.recordedKeys.insert(key);
                        continue;
                    }
                }
                warm.push_back(rec);
                keep.push_back(record);
            }
            loaded.records = std::move(keep);
            g_skipped = std::move(loaded);
            EnqueueSkipped(warm, std::min(kSkippedUrgent, warm.size()));
            if (built)
            {
                // Killed before the next Draw drains g_builtForDraws, these
                // would be built all over again: write the cache now, at load,
                // not on the render thread, and without waiting for the
                // throttle.
                WriteShaderCache(/*force=*/true);
            }
            if (built || alreadyRecorded)
            {
                g_skippedChanges = 1;
                FlushSkippedRecords();
            }
            const uint64_t tookMs = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - loadStarted).count());
            LOGI("renderer: skipped pipelines: %zu stored, %zu already recorded, %u tried, "
                 "%u built now, %zu queued, %u without shaders (list now %zu) in %llu ms",
                 stored, alreadyRecorded, tried, built, warm.size(), noShader,
                 g_skipped.records.size(), (unsigned long long)tookMs);
        }
    }

    // Work the draw path would otherwise do mid-frame, which is where a hitch
    // comes from -- the total is small, the moment it is paid is the problem.
    void PrewarmFromCache()
    {
        // The skipped list is read last, whichever way this returns: it wants
        // every shader the cache holds in g.shaders, and the title not drawing.
        struct LoadSkippedAtExit
        {
            ~LoadSkippedAtExit() { warmup::LoadSkippedRecords(); }
        } loadSkippedAtExit;

        const char* path = ShaderCachePath();
        if (!path) return;
        std::FILE* file = std::fopen(path, "rb");
        if (!file) return;

        std::fseek(file, 0, SEEK_END);
        const long fileSize = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (fileSize < 16) { std::fclose(file); return; }

        uint32_t header[4]{};
        if (std::fread(header, sizeof header, 1, file) != 1 ||
            header[0] != kCacheMagic || header[1] != kCacheVersion)
        {
            std::fclose(file);
            LOGW("renderer: %s is not a shader cache for this build, ignoring it", path);
            return;
        }

        // Sanity bound: max 50,000 shaders or pipelines
        if (header[2] > 50000 || header[3] > 50000)
        {
            std::fclose(file);
            LOGW("renderer: %s has invalid header counts (%u, %u), ignoring it", path, header[2], header[3]);
            return;
        }

        const auto start = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < header[2]; i++)
        {
            const long curPos = std::ftell(file);
            if (curPos < 0 || curPos + (long)(sizeof(uint64_t) + sizeof(uint32_t) * 2) > fileSize)
            {
                std::fclose(file);
                LOGW("renderer: %s truncated while reading shader header %u", path, i);
                return;
            }
            uint64_t hash = 0;
            uint32_t entry[2]{};
            if (std::fread(&hash, sizeof hash, 1, file) != 1 ||
                std::fread(entry, sizeof entry, 1, file) != 1) { std::fclose(file); return; }
            if (entry[1] > 256 * 1024) { std::fclose(file); return; } // Max 1 MB shader
            const long dataBytes = (long)entry[1] * 4;
            if (std::ftell(file) + dataBytes > fileSize)
            {
                std::fclose(file);
                LOGW("renderer: %s truncated payload for shader %u", path, i);
                return;
            }
            std::vector<uint32_t> code(entry[1]);
            if (entry[1] && std::fread(code.data(), 4, code.size(), file) != code.size())
            { std::fclose(file); return; }
            ShaderFor(entry[0] ? shader::Type::Pixel : shader::Type::Vertex,
                      hash, code.data(), code.size());
        }

        const long recBytes = (long)header[3] * (long)sizeof(Recorded);
        if (std::ftell(file) + recBytes > fileSize)
        {
            std::fclose(file);
            LOGW("renderer: %s truncated recorded pipeline records", path);
            return;
        }

        std::vector<Recorded> wanted(header[3]);
        if (header[3] && std::fread(wanted.data(), sizeof(Recorded), wanted.size(), file)
                             != wanted.size())
        { std::fclose(file); return; }
        std::fclose(file);

        g.prewarmWanted = uint32_t(wanted.size());
        // The cache's keys in one set, once: a skip asks whether its pipeline was
        // recorded without walking the list. Added to as this run records more
        // (renderer_draw.cpp).
        for (const Recorded& want : wanted) g.recordedKeys.insert(KeyOfRecorded(want));
        const bool hasFastLibraries = vk::pipeline::PipelineLibraries();
        // The whole recorded set, synchronously, when the player asked for it
        // in Settings (PES17_SHADER_PREWARM_ALL): slow boot, no warmup debt
        // afterwards. Otherwise the instant-boot budget, sized for this
        // device (android::perf::PrewarmBudget).
        const bool prewarmAll = env::Flag("PES17_SHADER_PREWARM_ALL");
        uint32_t maxSync = 15, deadlineMs = 250;
#ifdef PES17_ANDROID
        if (!prewarmAll) android::perf::PrewarmBudget(maxSync, deadlineMs);
#endif
        const auto syncDeadline = start + std::chrono::milliseconds(deadlineMs);
        uint32_t last = 0;
        LOGI("renderer: prewarming %u recorded pipelines%s", uint32_t(wanted.size()),
             prewarmAll ? ", all of them synchronously" : "");

        for (size_t i = 0; i < wanted.size(); i++)
        {
            const Recorded& want = wanted[i];
            auto vertex = g.shaders.find(want.vertexShader);
            auto pixel = g.shaders.find(want.pixelShader);
            if (vertex == g.shaders.end() || pixel == g.shaders.end() ||
                !vertex->second.module || !pixel->second.module)
                continue;
            PipelineKey key;
            key.vertexShader = want.vertexShader;
            key.pixelShader = want.pixelShader;
            key.colourFormat = want.colourFormat;
            key.depthFormat = want.depthFormat;
            key.topology = want.topology;
            key.blendControl = want.blendControl;
            key.colourMask = want.colourMask;
            key.samples = want.samples;
            key.primitiveRestart = restart::EnabledForTopology(
                want.modeCntl, key.topology) ? 1 : 0;
            if (vk::pipeline::StaticStates())
            {
                key.depthControl = want.depthControl;
                key.modeCntl = want.modeCntl;
            }

            g.recorded.push_back(want);

            const bool syncCandidate = prewarmAll || ((i < maxSync) &&
                                       (hasFastLibraries || std::chrono::steady_clock::now() < syncDeadline));
            if (syncCandidate)
            {
                if (EnsurePipeline(key, vertex->second, pixel->second)) g.prewarmed++;
                const uint32_t percent = 100 * uint32_t(i + 1) / uint32_t(wanted.size());
                const uint32_t step = prewarmAll ? 10 : 25;
                if (percent >= last + step) { LOGI("compiling shaders: %u%%", percent); last = percent; }
            }
            else
            {
                // Enqueue for background warmup scheduler
                std::lock_guard lock(warmup::g_warmupMutex);
                warmup::g_warmupQueue.push_back({ want });
                warmup::g_statQueued.fetch_add(1, std::memory_order_relaxed);
            }
        }

        if (!warmup::g_warmupQueue.empty())
        {
            LOGI("warmup: queued %u pipelines for background warmup during menus/cutscenes",
                 warmup::g_statQueued.load(std::memory_order_relaxed));
            StartWarmupScheduler();
            warmup::g_warmupCv.notify_all();
        }

        warmup::g_statCompleted.store(g.prewarmed, std::memory_order_relaxed);

        g.prewarmMicroseconds = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count());
        LOGI("renderer: prewarmed %u of %u pipelines over %zu shaders in %llu us",
             g.prewarmed, g.prewarmWanted, g.shaders.size(),
             (unsigned long long)g.prewarmMicroseconds);
    }
}

#endif  // PES17_HAVE_VULKAN
