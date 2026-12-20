// EDRAM surfaces as Vulkan images: making them, reading them back, the
// rendering instances they are drawn in, and clearing them.
#include "renderer_state.h"
#include "upscaler.h"
#include "../../log.h"
#include "../../env.h"

#include <algorithm>
#include <atomic>

#ifdef PES17_HAVE_VULKAN

namespace vk::renderer::detail
{
    // Deferred clears and dead twin resolves (pass_trim.h): the pending
    // clear and the twin fill of each target image, kept here rather than
    // in Target so the economy is one file's business. Keyed by image and
    // erased in DestroyTarget, so a reused handle starts empty. Touched
    // only on the consumer thread, where g.targets itself is touched; the
    // recorded lambdas capture values, never this map.
    namespace
    {
        struct Economy
        {
            passtrim::PendingClear pending;
            passtrim::TwinFill twin;
            // Bumped by every write to this image alone -- a pass opened
            // over it, a clear of it deferred or landed (pass_trim.h).
            // Work on other targets, however much of it, leaves it standing:
            // the twin's contents answer for this image, not for the frame.
            uint64_t writes = 0;
        };
        std::unordered_map<VkImage, Economy> economy;
        struct EconomyCounts
        {
            uint64_t deferred = 0, inPass = 0, transfer = 0;
            uint64_t twinReads = 0, twinReused = 0, passKept = 0;
        };
        EconomyCounts economyCounts;

        // PES17_NO_DEFERRED_CLEAR=1 / PES17_NO_TWIN_REUSE=1: the old work,
        // exactly. Live, so a flip lands on the next clear or read; a
        // clear already pending still materialises either way.
        bool DeferClears()
        {
            static env::LiveValue& off = env::Live("PES17_NO_DEFERRED_CLEAR");
            return !env::LiveFlag(off);
        }
        bool ReuseTwins()
        {
            static env::LiveValue& off = env::Live("PES17_NO_TWIN_REUSE");
            return !env::LiveFlag(off);
        }

        Economy& EconomyOf(const Target& target) { return economy[target.image]; }

        // One write to `target`'s image, or the promise of one (a deferred
        // clear): its twin no longer answers for it. Every site that opens
        // a pass over a target or clears one calls this; nothing else
        // writes a target image -- resolves write their own destinations,
        // and a draw into an aliased surface writes that surface's image,
        // whose clears are propagated here target by target already.
        void NoteWrite(const Target& target)
        {
            if (target.image) economy[target.image].writes++;
        }

        passtrim::PendingClear* PendingOf(const Target& target)
        {
            auto found = economy.find(target.image);
            return found == economy.end() ? nullptr : &found->second.pending;
        }

        // A clear of a target the open pass binds ends the pass first: it
        // has already LOADed what the clear replaces. Any other target's
        // clear leaves the pass running (the merge).
        bool EndPassIfBound(const Target& target)
        {
            if (!target.view || (target.view != g.currentColour && target.view != g.currentDepth))
                return false;
            EndPass();
            return true;
        }

        // The pending clear lands as the transfer clear it always was,
        // barriers and all. For a read, a partial pass, an undefined
        // layout, and a switch flipped off with a clear still pending.
        void MaterialiseClear(const Target& target)
        {
            passtrim::PendingClear* pending = PendingOf(target);
            if (!pending || !pending->Any() || !target.image) return;
            EndPassIfBound(target);
            const passtrim::PendingClear clear = *pending;
            passtrim::ConsumeClear(*pending);
            NoteWrite(target);
            economyCounts.transfer++;
            const VkImageAspectFlags aspect = target.depth
                ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT);
            const VkImageLayout attachment = target.depth
                ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            RecordBarrier(target.image, aspect,
                          clear.undefinedLayout ? VK_IMAGE_LAYOUT_UNDEFINED : attachment,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          clear.undefinedLayout ? VkAccessFlags(0)
                              : (target.depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                              : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT),
                          VK_ACCESS_TRANSFER_WRITE_BIT,
                          clear.undefinedLayout ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                              : (target.depth ? kDepthStages : kColourStages),
                          VK_PIPELINE_STAGE_TRANSFER_BIT);
            const VkImage image = target.image;
            if (target.depth)
            {
                const VkClearDepthStencilValue value{ clear.depthValue, clear.stencilValue };
                const VkImageSubresourceRange range{
                    VkImageAspectFlags((clear.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                       (clear.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)),
                    0, 1, 0, 1 };
                Record([=](VkCommandBuffer command) {
                    vkCmdClearDepthStencilImage(command, image,
                                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                &value, 1, &range);
                });
            }
            else
            {
                VkClearColorValue value{};
                for (int i = 0; i < 4; i++) value.float32[i] = clear.colourValue[i];
                const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                Record([=](VkCommandBuffer command) {
                    vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         &value, 1, &range);
                });
            }
            RecordBarrier(target.image, aspect,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, attachment,
                          VK_ACCESS_TRANSFER_WRITE_BIT,
                          target.depth ? kDepthAccess : kColourAccess,
                          VK_PIPELINE_STAGE_TRANSFER_BIT,
                          target.depth ? kDepthStages : kColourStages);
        }

        // One line every 600 frames while the counts move, so a device log
        // says how much of the economy actually happened.
        void ReportEconomy()
        {
            static uint64_t reportedFrame = 0;
            static EconomyCounts reported;
            if (g.frames < reportedFrame + 600) return;
            if (economyCounts.deferred == reported.deferred &&
                economyCounts.twinReads == reported.twinReads) return;
            reportedFrame = g.frames;
            reported = economyCounts;
            LOGI("renderer: pass economy: %llu clears deferred, %llu landed as CLEAR loads, "
                 "%llu by transfer, %llu twin resolves reused of %llu twin reads, "
                 "%llu passes kept open over a clear",
                 (unsigned long long)economyCounts.deferred,
                 (unsigned long long)economyCounts.inPass,
                 (unsigned long long)economyCounts.transfer,
                 (unsigned long long)economyCounts.twinReused,
                 (unsigned long long)economyCounts.twinReads,
                 (unsigned long long)economyCounts.passKept);
        }
    }

    bool MakeImage(Target& target, VkImageUsageFlags usage, VkImageAspectFlags aspect)
    {
        VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = target.format;
        info.extent = { HostOf(target.width, target.scale), HostOf(target.height, target.scale), 1 };
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = target.samples;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(g.device, &info, nullptr, &target.image) != VK_SUCCESS)
        {
            target.image = VK_NULL_HANDLE;
            return false;
        }

        VkMemoryRequirements needs{};
        vkGetImageMemoryRequirements(g.device, target.image, &needs);
        const uint32_t type = FindMemory(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX)
        {
            vkDestroyImage(g.device, target.image, nullptr);
            target.image = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = type;
        if (vkAllocateMemory(g.device, &allocate, nullptr, &target.memory) != VK_SUCCESS)
        {
            vkDestroyImage(g.device, target.image, nullptr);
            target.image = VK_NULL_HANDLE;
            target.memory = VK_NULL_HANDLE;
            return false;
        }
        if (vkBindImageMemory(g.device, target.image, target.memory, 0) != VK_SUCCESS)
        {
            vkFreeMemory(g.device, target.memory, nullptr);
            vkDestroyImage(g.device, target.image, nullptr);
            target.image = VK_NULL_HANDLE;
            target.memory = VK_NULL_HANDLE;
            return false;
        }

        if (aspect)
        {
            VkImageViewCreateInfo view{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            view.image = target.image;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = target.format;
            view.subresourceRange = { aspect, 0, 1, 0, 1 };
            if (vkCreateImageView(g.device, &view, nullptr, &target.view) != VK_SUCCESS)
            {
                target.view = VK_NULL_HANDLE;
                vkFreeMemory(g.device, target.memory, nullptr);
                vkDestroyImage(g.device, target.image, nullptr);
                target.image = VK_NULL_HANDLE;
                target.memory = VK_NULL_HANDLE;
                return false;
            }
        }
        return true;
    }

    VkFormat ColourFormatFor(uint32_t format)
    {
        switch (format)
        {
        case 0: case 1: case 10: return VK_FORMAT_R8G8B8A8_UNORM;   // 8_8_8_8 and gamma
        case 2:  return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        // 2_10_10_10_FLOAT is the console's 7e3 HDR format: floats up to about
        // 32. A UNORM target clamps them to 1, and a scene lit for that range --
        // PES 2017's, tone-mapped from a luminance chain -- comes out black.
        // Kept as half floats, as Xenia keeps it; resolves inherit the format.
        case 3: case 12: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case 4:  return VK_FORMAT_R16G16_SNORM;
        case 5:  return VK_FORMAT_R16G16B16A16_SNORM;
        case 6:  return VK_FORMAT_R16G16_SFLOAT;
        case 7:  return VK_FORMAT_R16G16B16A16_SFLOAT;
        case 14: return VK_FORMAT_R32_SFLOAT;
        case 15: return VK_FORMAT_R32G32_SFLOAT;
        default: return VK_FORMAT_UNDEFINED;
        }
    }

    // EDRAM has one depth buffer, not one per way of describing it. A pass that
    // writes depth at 1040 wide without multisampling and a pass that tests it at
    // 1040 wide with two samples are the same tiles on the hardware; keeping an
    // image per (pitch, samples) gives the second pass a buffer the first never
    // wrote, and MW2 draws its whole world in the second pass. So the pitch is
    // not part of a depth target's key.
    //
    // With the surfaces drawn multisampled the sample count stays in the key:
    // a depth image has one sample count, and the colour target it is bound
    // beside has to share it. MW2 tests and writes its world depth at 2x in
    // both passes, so nothing is split by that.
    TargetKey DepthKey(uint32_t baseTile, uint32_t format, uint32_t samples)
    {
        return { baseTile, 0, format, g.msaa ? samples : 0, true };
    }

    // The console's 1x, 2x and 4x, as the device can draw them. A count the
    // device lacks is rounded up to the next one it has; 1x is the last resort.
    //
    // PES17_MSAA=<n> draws every surface the title multisamples at n instead --
    // 8 on most devices -- for seeing that it works: at the console's own 2x,
    // upscaled from 1024x600 to the window with a linear blit, the difference is
    // slight. A count past what the device offers is rounded down to what it has.
    VkSampleCountFlagBits HostSamples(uint32_t guestSamples)
    {
        if (!g.msaa) return VK_SAMPLE_COUNT_1_BIT;
        static const uint32_t forced = uint32_t(env::Number("PES17_MSAA"));
        if (forced > 1 && guestSamples)
        {
            for (uint32_t bit = 64; bit > 1; bit >>= 1)
                if (bit <= forced && (g.sampleCounts & bit)) return VkSampleCountFlagBits(bit);
        }
        for (uint32_t bit = 1u << (guestSamples & 3); bit <= 64; bit <<= 1)
            if (g.sampleCounts & bit) return VkSampleCountFlagBits(bit);
        return VK_SAMPLE_COUNT_1_BIT;
    }

    // Besides the clears a resolve asks for (ClearAfterResolve), MW2 clears
    // EDRAM by drawing:
    // it points the surface at a base with a pitch and height that span the rest
    // of the memory and draws rectangles over all of it with the depth test
    // ALWAYS and depth writes on. The rectangles are in EDRAM's own coordinates
    // -- the viewport transform is switched off for them -- and they come in
    // pairs, because a tile is 80 samples wide and a surface is not a whole
    // number of tiles: one rectangle covers the columns that divide evenly, a
    // second, describing the same memory at a different pitch and sample count,
    // covers the column left over. Together they name one span of tiles from the
    // surface's base upwards, which is where every depth buffer the frame is
    // about to draw against lives.
    //
    // Here each (base, pitch, samples) is an image of its own, so a rectangle
    // covers whatever part of one image its own coordinates happen to fall in
    // and nothing else. So the idiom is recognised and answered with clears of
    // the images it names, and the rectangles themselves are not drawn. It is not
    // a model of EDRAM, but it is what this particular idiom means.

    void ClearAliasedDepth(uint32_t fromTile, uint32_t endTile, float depth, bool clearStencil, uint32_t stencilValue)
    {
        const bool defer = DeferClears();
        const bool wasOpen = g.currentColour || g.currentDepth;
        bool ended = false;
        for (auto& [key, target] : g.targets)
        {
            // Only the surfaces that start inside the tiles the rectangle covers.
            // PES 2017 clears tiles 0-719 to zero before its crowd pass, whose
            // depth buffer starts at tile 1328 and still holds the depth the
            // crowd is tested against; clearing that too left one row of the
            // crowd standing.
            if (!target.depth || key.baseTile < fromTile || key.baseTile >= endTile) continue;
            // Nothing has been drawn since the last time this was cleared, so
            // there is nothing to clear. The idiom arrives as a pair of
            // rectangles covering one tile span between them, and each pass
            // clears before it draws, so without this every target is cleared
            // several times a frame for nothing.
            if (target.clearedAtDraw == g.drawsRecorded) continue;
            if (defer && target.image)
            {
                // Remembered, not recorded (pass_trim.h): it lands as the
                // next whole-image pass's CLEAR load, or by transfer at a
                // read. The open pass ends only if it binds this image.
                EndPassIfBound(target);
                passtrim::DeferDepthClear(EconomyOf(target).pending,
                                          std::clamp(depth, 0.0f, 1.0f),
                                          clearStencil, stencilValue);
                NoteWrite(target);
                economyCounts.deferred++;
                target.clearedAtDraw = g.drawsRecorded;
                target.depthClearedIn = g.frames;
                continue;
            }
            if (!ended) { EndPass(); ended = true; }
            MaterialiseClear(target);   // a clear pending from before a switch flip
            NoteWrite(target);
            const VkImageAspectFlags aspect =
                VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            RecordBarrier(target.image, aspect,
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          kDepthStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
            // The depth the rectangles write: MW2's are at 0 (its levels test
            // GEQUAL), PES 2017's at 1 (it tests LESS). A fixed 0 left every
            // PES depth buffer at the near plane, nothing passed, and the 3D
            // view was the one full-screen pass that tests no depth: white.
            // The stencil goes only when the rectangle writes it: a clear drawn with the stencil test
            // off leaves the stencil bits of the word alone on the console, and PES 2017's crowd
            // marks its pixels in stencil in one pass and tests the mark two passes later, with
            // exactly such a depth clear in between (the whole crowd was drawn against a zeroed mask).
            const VkClearDepthStencilValue value{ std::clamp(depth, 0.0f, 1.0f), stencilValue };
            const VkImageSubresourceRange range{ clearStencil ? aspect : VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT),
                                                 0, 1, 0, 1 };
            const VkImage image = target.image;
            Record([=](VkCommandBuffer command) {
                vkCmdClearDepthStencilImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                            &value, 1, &range);
            });
            RecordBarrier(target.image, aspect,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, kDepthAccess,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, kDepthStages);
            target.clearedAtDraw = g.drawsRecorded;
            target.depthClearedIn = g.frames;
        }
        if (wasOpen && (g.currentColour || g.currentDepth)) economyCounts.passKept++;
    }

    // A clearing rectangle that replaces the stencil clears it in every depth image at the same tile, not
    // only the one it is drawn into: EDRAM holds one depth/stencil buffer, and here a 1x and a 4x image
    // of it are two. PES 2017's crowd marks its pixels in the 1x image's stencil, the interface then clears
    // through the 4x one, and its sprites test the stencil for EQUAL 1 -- with the marks left in the 1x
    // image they failed wherever there was crowd behind them (a half-time board with the crowd drawn
    // through its text).
    void ClearAliasedStencil(const Target& except, uint32_t baseTile, uint32_t value)
    {
        const bool defer = DeferClears();
        const bool wasOpen = g.currentColour || g.currentDepth;
        bool ended = false;
        for (auto& [key, target] : g.targets)
        {
            if (!target.depth || key.baseTile != baseTile || target.image == except.image) continue;
            if (g_dumpDraws) LOGW("DUMP   stencil of the %ux depth image at tile %u cleared to %u along with the clear's own image", unsigned(target.samples), baseTile, value);
            if (defer && target.image)
            {
                // Stencil only: a pending depth clear on the same image
                // stands, and this lands with it (pass_trim.h).
                EndPassIfBound(target);
                passtrim::DeferStencilClear(EconomyOf(target).pending, value);
                NoteWrite(target);
                economyCounts.deferred++;
                continue;
            }
            if (!ended) { EndPass(); ended = true; }
            MaterialiseClear(target);
            NoteWrite(target);
            const VkImageAspectFlags both = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            RecordBarrier(target.image, both,
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          kDepthStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
            const VkClearDepthStencilValue clear{ 0.0f, value };
            const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 };
            const VkImage image = target.image;
            Record([=](VkCommandBuffer command) {
                vkCmdClearDepthStencilImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
            });
            RecordBarrier(target.image, both,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, kDepthAccess,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, kDepthStages);
        }
        if (wasOpen && (g.currentColour || g.currentDepth)) economyCounts.passKept++;
    }

    // EDRAM holds colour and depth in the same memory, and a surface is named
    // by the tile it starts at whatever it holds. A depth clear to zero at a
    // tile leaves zero in every byte there, which is what a colour surface at
    // that tile reads afterwards: PES 2017 clears its depth at tile 0 and then
    // draws its player-shadow mask -- a MAX blend into the red channel -- over
    // the colour surface at tile 0, counting on it being black. Here colour and
    // depth are images of their own, so the colour ones at the tile are cleared
    // too. Only for a zero clear: the bytes of any other depth value read as a
    // colour would need the format's packing worked out.
    void ClearAliasedColour(uint32_t tile)
    {
        const bool defer = DeferClears();
        const bool wasOpen = g.currentColour || g.currentDepth;
        bool ended = false;
        for (auto& [key, target] : g.targets)
        {
            if (target.depth || key.baseTile != tile || !target.image) continue;
            if (defer)
            {
                EndPassIfBound(target);
                const float black[4] = {};
                passtrim::DeferColourClear(EconomyOf(target).pending, black);
                NoteWrite(target);
                economyCounts.deferred++;
                continue;
            }
            if (!ended) { EndPass(); ended = true; }
            MaterialiseClear(target);
            NoteWrite(target);
            const VkClearColorValue value{};
            const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            RecordBarrier(target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          kColourAccess, VK_ACCESS_TRANSFER_WRITE_BIT,
                          kColourStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
            const VkImage image = target.image;
            Record([=](VkCommandBuffer command) {
                vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
            });
            RecordBarrier(target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, kColourAccess,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, kColourStages);
        }
        if (wasOpen && (g.currentColour || g.currentDepth)) economyCounts.passKept++;
    }

    Target* FindTarget(const TargetKey& key)
    {
        auto found = g.targets.find(key);
        return found == g.targets.end() ? nullptr : &found->second;
    }

    void DestroySingle(Target& target)
    {
        if (target.singleView) vkDestroyImageView(g.device, target.singleView, nullptr);
        if (target.singleImage) vkDestroyImage(g.device, target.singleImage, nullptr);
        if (target.singleMemory) vkFreeMemory(g.device, target.singleMemory, nullptr);
        target.singleView = VK_NULL_HANDLE;
        target.singleImage = VK_NULL_HANDLE;
        target.singleMemory = VK_NULL_HANDLE;
        target.singleReady = false;
        // The twin is gone; a remade one holds nothing yet.
        if (auto found = economy.find(target.image); found != economy.end())
            found->second.twin.valid = false;
    }

    void DestroyTarget(Target& target)
    {
        // A pending clear dies with its image, and the handle may be
        // handed straight back to a new target.
        economy.erase(target.image);
        InvalidateFramebuffers();
        if (target.view) vkDestroyImageView(g.device, target.view, nullptr);
        if (target.image) vkDestroyImage(g.device, target.image, nullptr);
        if (target.memory) vkFreeMemory(g.device, target.memory, nullptr);
        DestroySingle(target);
    }

    // The single-sampled twin of a multisampled target, made on first use. A
    // colour twin is a transfer destination the resolve fills; a depth twin is
    // an attachment, because a depth resolve only happens inside a render pass.
    bool EnsureSingle(Target& target)
    {
        if (target.singleImage) return true;
        Target one = target;
        one.samples = VK_SAMPLE_COUNT_1_BIT;
        one.image = VK_NULL_HANDLE;
        one.memory = VK_NULL_HANDLE;
        one.view = VK_NULL_HANDLE;
        const VkImageUsageFlags usage = target.depth
            ? (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
            : (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        // A view only for the depth twin, which is bound as an attachment; a
        // transfer-only image may not have one.
        const VkImageAspectFlags aspect = target.depth
            ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
            : 0;
        if (!MakeImage(one, usage, aspect))
        {
            if (one.view) vkDestroyImageView(g.device, one.view, nullptr);
            if (one.image) vkDestroyImage(g.device, one.image, nullptr);
            if (one.memory) vkFreeMemory(g.device, one.memory, nullptr);
            return false;
        }
        target.singleImage = one.image;
        target.singleMemory = one.memory;
        target.singleView = one.view;
        target.singleReady = false;
        return true;
    }

    // What a copy or blit out of a colour target reads, in TRANSFER_SRC. For a
    // single-sampled target that is the target itself; for a multisampled one
    // the rectangle is resolved into the twin first. Outside any render pass.
    VkImage BeginReadingColour(Target& target, VkOffset2D at, uint32_t width, uint32_t height)
    {
        // A read observes the cleared contents, so a pending clear lands
        // first -- by transfer, the read being no pass (pass_trim.h).
        MaterialiseClear(target);
        if (target.samples == VK_SAMPLE_COUNT_1_BIT)
        {
            RecordBarrier(target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                          kColourStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
            return target.image;
        }
        if (!EnsureSingle(target)) return VK_NULL_HANDLE;
        economyCounts.twinReads++;
        // The twin already holds this rectangle and nothing has written
        // the source since (pass_trim.h): it stands in TRANSFER_SRC and
        // the source in its attachment layout, exactly as a fresh resolve
        // would leave them, so nothing is recorded at all.
        if (ReuseTwins() &&
            passtrim::TwinReusable(EconomyOf(target).twin, at.x, at.y, width, height,
                                   EconomyOf(target).writes))
        {
            economyCounts.twinReused++;
            return target.singleImage;
        }
        RecordBarrier(target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      kColourStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
        // From UNDEFINED: only the rectangle is read afterwards. After the
        // copies out of the twin's last contents.
        RecordBarrier(target.singleImage, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageResolve region{};
        region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.srcOffset = Scaled(at.x, at.y, 0, target.scale);
        region.dstSubresource = region.srcSubresource;
        region.dstOffset = region.srcOffset;
        region.extent = { HostOf(width, target.scale), HostOf(height, target.scale), 1 };
        const VkImage from = target.image, into = target.singleImage;
        Record([=](VkCommandBuffer command) {
            vkCmdResolveImage(command, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              into, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        });
        RecordBarrier(target.singleImage, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        RecordBarrier(target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_ACCESS_TRANSFER_READ_BIT, kColourAccess,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, kColourStages);
        target.singleReady = true;
        EconomyOf(target).twin = { true, at.x, at.y, width, height,
                                   EconomyOf(target).writes };
        return target.singleImage;
    }

    void EndReadingColour(Target& target)
    {
        if (target.samples != VK_SAMPLE_COUNT_1_BIT) return;   // never left the attachment layout
        RecordBarrier(target.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_ACCESS_TRANSFER_READ_BIT, kColourAccess,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, kColourStages);
    }

    // The same for a depth target, whose resolve is a render pass over the
    // rectangle with nothing drawn in it.
    VkImage BeginReadingDepth(Target& target, VkOffset2D at, uint32_t width, uint32_t height)
    {
        MaterialiseClear(target);   // as BeginReadingColour
        constexpr VkImageAspectFlags kBoth = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        if (target.samples == VK_SAMPLE_COUNT_1_BIT)
        {
            RecordBarrier(target.image, kBoth,
                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                          kDepthStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
            return target.image;
        }
        if (!EnsureSingle(target)) return VK_NULL_HANDLE;
        economyCounts.twinReads++;
        // The twin already holds this rectangle (pass_trim.h, as
        // BeginReadingColour): the empty resolve pass is left out whole.
        if (ReuseTwins() &&
            passtrim::TwinReusable(EconomyOf(target).twin, at.x, at.y, width, height,
                                   EconomyOf(target).writes))
        {
            economyCounts.twinReused++;
            return target.singleImage;
        }
        // A rendering instance with nothing drawn in it, which loads the
        // multisampled depth and resolves it into the twin: a transfer cannot.
        // The first sample, as the console's own depth resolve takes one
        // sample rather than an average -- an averaged depth is a surface
        // nothing was drawn at. The target stays an attachment throughout, and
        // the twin comes out in TRANSFER_SRC, ready to be copied from.
        const VkImageView view = target.view, twinView = target.singleView;
        const VkImage twin = target.singleImage;
        const VkRect2D area{ Scaled(at, target.scale), Scaled(VkExtent2D{ width, height }, target.scale) };
        Record([=](VkCommandBuffer command) {
            constexpr VkImageAspectFlags kBoth = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            // The draws before it wrote the depth; the copies before it read the twin.
            VkMemoryBarrier written{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            written.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            written.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            VkImageMemoryBarrier into{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            into.srcAccessMask = 0;
            into.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            into.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            into.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            into.srcQueueFamilyIndex = into.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            into.image = twin;
            into.subresourceRange = { kBoth, 0, 1, 0, 1 };
            vkCmdPipelineBarrier(command, kDepthStages | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 kDepthStages | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 0, 1, &written, 0, nullptr, 1, &into);

            VkRenderingAttachmentInfoKHR depth{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
            depth.imageView = view;
            depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            depth.resolveImageView = twinView;
            depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            depth.storeOp = vk::pipeline::LoadStoreOpNone()
                ? VK_ATTACHMENT_STORE_OP_NONE_EXT : VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfoKHR info{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
            info.renderArea = area;
            info.layerCount = 1;
            info.pDepthAttachment = &depth;
            info.pStencilAttachment = &depth;
            if (dispatch.beginRendering && dispatch.endRendering)
            {
                dispatch.beginRendering(command, &info);
                dispatch.endRendering(command);
            }

            // A resolve writes at the colour output stage whatever it
            // resolves; the copy after it reads the twin.
            VkImageMemoryBarrier out = into;
            out.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            out.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            out.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            out.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            vkCmdPipelineBarrier(command,
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | kDepthStages,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &out);
        });
        target.singleReady = true;
        EconomyOf(target).twin = { true, at.x, at.y, width, height,
                                   EconomyOf(target).writes };
        return target.singleImage;
    }

    void EndReadingDepth(Target& target)
    {
        if (target.samples != VK_SAMPLE_COUNT_1_BIT) return;
        RecordBarrier(target.image, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                      VK_ACCESS_TRANSFER_READ_BIT, kDepthAccess,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, kDepthStages);
    }

    Target* EnsureTarget(const TargetKey& key, uint32_t width, uint32_t height,
                         uint32_t guestFormat, float forcedScale)
    {
        // Up to 4096 rows: PES 2017's crowd atlas is 3328 tall (renderer_draw.cpp).
        width = std::min(width, 2048u);
        height = std::min(height, 4096u);
        auto found = g.targets.find(key);
        if (found != g.targets.end() &&
            found->second.width >= width && found->second.height >= height &&
            (forcedScale < 0.0f || found->second.scale == forcedScale))
            return &found->second;

        if (found != g.targets.end())
        {
            // The surface grew. Rare enough to rebuild rather than plan for.
            RetireBeforeDestroy();
            DestroyTarget(found->second);
            if (forcedScale < 0.0f)
            {
                width = std::min(2048u, std::max(width, found->second.width));
                height = std::min(4096u, std::max(height, found->second.height));
            }
            g.targets.erase(found);
        }

        Target target;
        target.depth = key.depth;
        target.width = width;
        target.height = height;
        target.tile = key.baseTile;
        target.pitch = key.pitch;
        target.scale = forcedScale >= 0.0f ? forcedScale : SceneScaleFor(width, key.samples);
        target.format = VkFormat(key.format);
        target.guestFormat = guestFormat;
        target.samples = HostSamples(key.samples);
        if (target.format == VK_FORMAT_UNDEFINED) { Skip("render target format"); return nullptr; }

        // TRANSFER_DST because targets are cleared with transfer commands --
        // on a new target, after a resolve, and for the EDRAM clear idiom. An
        // image created without it is laid out on the assumption nothing will
        // ever write it that way.
        const VkImageUsageFlags usage = key.depth
            ? (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT)
            : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        const VkImageAspectFlags aspect = key.depth
            ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
            : VK_IMAGE_ASPECT_COLOR_BIT;
        if (!MakeImage(target, usage, aspect)) { Skip("render target allocation"); return nullptr; }

        LOGI("renderer: %s target %ux%u at EDRAM tile %u (%s), %ux for the title's %ux",
             key.depth ? "depth" : "colour", HostOf(target.width, target.scale), HostOf(target.height, target.scale),
             key.baseTile,
             key.depth ? gpu::DepthTargetFormatName(guestFormat)
                       : (gpu::ColorTargetFormatName(guestFormat) ?: "unknown"),
             unsigned(target.samples), 1u << key.samples);
        Target& stored = g.targets.emplace(key, target).first->second;
        ClearNewTarget(stored);
        return &stored;
    }

    // `force` is the player's own move (renderer_frame.cpp's live settings):
    // a scene scale they just chose, or the ceiling restored when every rule
    // went off, applies even with no rule steering. Above internal scale 1
    // the scene scale is inert either way (SceneScaleFor), so nothing moves.
    void ApplySceneScale(bool force)
    {
        if (g.scale != 1) return;
        if (!g.dynamicScale && !force) return;
        const float wanted = float(g.dynScale.Current()) / 16.0f;
        // The GPU-ms rule's steps are logged with the numbers that caused them,
        // at most one line every few seconds: a step inside that window is
        // applied at once and reported by the next line, so the log's last word
        // is always where the scale stands.
        static std::chrono::steady_clock::time_point loggedAt{};
        static bool logPending = false;
        const auto now = std::chrono::steady_clock::now();
        const bool logDue = now - loggedAt >= std::chrono::seconds(3);
        if (wanted == g.sceneScale)
        {
            if (logPending && logDue)
            {
                logPending = false;
                loggedAt = now;
                LOGI("renderer: GPU dynamic resolution: scene scale %.4g of 1280x720 (%ux%u); "
                     "GPU EMA %.1f ms of a %.1f ms budget, learned floor %u/16, heat status %d",
                     wanted, HostOf(1280, wanted), HostOf(720, wanted), g.dynScale.EmaMs(),
                     g.dynScale.Budget(), unsigned(g.dynScale.LearnedFloor()),
                     g.thermalStatus.load(std::memory_order_relaxed));
            }
            return;
        }
        const float was = g.sceneScale;

        // The full-frame surfaces carry their scale (Target::scale) and the resolves out of
        // them carry it too (renderer_resolve.cpp makes a copy over when its scale differs),
        // so only these are rebuilt: the next draw into one makes it at the new size.
        RetireBeforeDestroy();
        for (auto found = g.targets.begin(); found != g.targets.end();)
        {
            // By pixels, not pitch: the 640-pitch 4x frame is full-frame
            // too, and left at its old scale it pairs with a depth surface
            // at the new one (dynamic_scale.h ScaleForSurface).
            if (found->second.scale != vk::dynscale::ScaleForSurface(
                                           found->second.width, found->first.samples,
                                           wanted, g.scale))
            {
                DestroyTarget(found->second);
                found = g.targets.erase(found);
            }
            else ++found;
        }
        g.sceneScale = wanted;
        vk::upscale::SetSceneScale(wanted);
        if (g.gpuDynRes && !logDue)
        {
            logPending = true;
            return;
        }
        if (g.gpuDynRes)
        {
            logPending = false;
            loggedAt = now;
            LOGI("renderer: GPU dynamic resolution: scene scale now %.4g of 1280x720 (%ux%u), was %.4g; "
                 "GPU EMA %.1f ms of a %.1f ms budget, learned floor %u/16, heat status %d",
                 wanted, HostOf(1280, wanted), HostOf(720, wanted), was, g.dynScale.EmaMs(),
                 g.dynScale.Budget(), unsigned(g.dynScale.LearnedFloor()),
                 g.thermalStatus.load(std::memory_order_relaxed));
            return;
        }
        LOGI("renderer: the scene scale is now %.4g of 1280x720 (%ux%u), was %.4g (heat status %d)", wanted,
             HostOf(1280, wanted), HostOf(720, wanted), was, g.thermalStatus.load(std::memory_order_relaxed));
    }

    void ApplySceneScale() { ApplySceneScale(false); }

    namespace
    {
        // Which attachments a legacy pass CLEARs instead of LOADs, for a
        // deferred clear landing in the pass (pass_trim.h). The plain pass
        // is mask 0 and keeps its cache in State; the clear variants are
        // this file's, keyed the same way plus the mask.
        constexpr uint32_t kClearColour = 1, kClearDepth = 2, kClearStencil = 4;
        struct ClearPassKey
        {
            VkFormat colourFormat, depthFormat;
            VkSampleCountFlagBits samples;
            uint32_t clearMask;
            auto operator<=>(const ClearPassKey&) const = default;
        };
        std::map<ClearPassKey, VkRenderPass>& ClearPassCache()
        {
            static std::map<ClearPassKey, VkRenderPass> cache;
            return cache;
        }
        std::mutex& RenderPassMutex()
        {
            static std::mutex mutex;
            return mutex;
        }
    }

    namespace
    {
    VkRenderPass MakeRenderPass(VkFormat colourFormat, VkFormat depthFormat,
                                VkSampleCountFlagBits samples, uint32_t clearMask)
    {
        VkAttachmentDescription attachments[2]{};
        uint32_t count = 0;

        VkAttachmentReference colourRef{ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED };
        if (colourFormat != VK_FORMAT_UNDEFINED)
        {
            colourRef = { count, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
            VkAttachmentDescription& desc = attachments[count++];
            desc.format = colourFormat;
            desc.samples = samples;
            desc.loadOp = (clearMask & kClearColour) ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                     : VK_ATTACHMENT_LOAD_OP_LOAD;
            desc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            desc.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            desc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            desc.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            desc.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }

        VkAttachmentReference depthRef{ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED };
        if (depthFormat != VK_FORMAT_UNDEFINED)
        {
            depthRef = { count, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
            VkAttachmentDescription& desc = attachments[count++];
            desc.format = depthFormat;
            desc.samples = samples;
            desc.loadOp = (clearMask & kClearDepth) ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                    : VK_ATTACHMENT_LOAD_OP_LOAD;
            desc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            // Stencil survives the pass too: PES's menus mark a scrolling list's area
            // in stencil and draw its rows with an EQUAL test, often in a later pass
            // than the marking. Discarded, every team name in the list was clipped away.
            // A pending stencil clear is the one exception: it is the title's
            // own clear, landing here instead of by transfer.
            desc.stencilLoadOp = (clearMask & kClearStencil) ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                             : VK_ATTACHMENT_LOAD_OP_LOAD;
            desc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
            desc.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            desc.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        }

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = (colourFormat != VK_FORMAT_UNDEFINED) ? 1 : 0;
        subpass.pColorAttachments = (colourFormat != VK_FORMAT_UNDEFINED) ? &colourRef : nullptr;
        subpass.pDepthStencilAttachment = (depthFormat != VK_FORMAT_UNDEFINED) ? &depthRef : nullptr;

        // Subpass dependencies to prevent tile memory writeback hazards on TBDR GPUs (Mali, Adreno).
        // Using VK_DEPENDENCY_BY_REGION_BIT ensures dependencies stay within on-chip tile SRAM.
        VkSubpassDependency dependencies[2]{};
        uint32_t depCount = 0;

        if (colourFormat != VK_FORMAT_UNDEFINED)
        {
            VkSubpassDependency& dep = dependencies[depCount++];
            dep.srcSubpass = VK_SUBPASS_EXTERNAL;
            dep.dstSubpass = 0;
            dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        }

        if (depthFormat != VK_FORMAT_UNDEFINED)
        {
            VkSubpassDependency& dep = dependencies[depCount++];
            dep.srcSubpass = VK_SUBPASS_EXTERNAL;
            dep.dstSubpass = 0;
            dep.srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dep.dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            dep.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            dep.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            dep.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
        }

        VkRenderPassCreateInfo info{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
        info.attachmentCount = count;
        info.pAttachments = attachments;
        info.subpassCount = 1;
        info.pSubpasses = &subpass;
        info.dependencyCount = depCount;
        info.pDependencies = dependencies;

        VkRenderPass pass = VK_NULL_HANDLE;
        VkResult r = vkCreateRenderPass(g.device, &info, nullptr, &pass);
        if (r != VK_SUCCESS)
        {
            LOGE("renderer: vkCreateRenderPass failed: %d (colour=%d, depth=%d, samples=%d)",
                 r, colourFormat, depthFormat, samples);
            return VK_NULL_HANDLE;
        }
        return pass;
    }
    }   // namespace

    VkRenderPass GetRenderPass(VkFormat colourFormat, VkFormat depthFormat, VkSampleCountFlagBits samples)
    {
        std::lock_guard lock(RenderPassMutex());
        const RenderPassKey key{ colourFormat, depthFormat, samples };
        auto found = g.legacyRenderPasses.find(key);
        if (found != g.legacyRenderPasses.end()) return found->second;
        VkRenderPass pass = MakeRenderPass(colourFormat, depthFormat, samples, 0);
        if (pass) g.legacyRenderPasses[key] = pass;
        return pass;
    }

    namespace
    {
        VkRenderPass GetClearRenderPass(VkFormat colourFormat, VkFormat depthFormat,
                                        VkSampleCountFlagBits samples, uint32_t clearMask)
        {
            std::lock_guard lock(RenderPassMutex());
            const ClearPassKey key{ colourFormat, depthFormat, samples, clearMask };
            auto& cache = ClearPassCache();
            auto found = cache.find(key);
            if (found != cache.end()) return found->second;
            VkRenderPass pass = MakeRenderPass(colourFormat, depthFormat, samples, clearMask);
            if (pass) cache[key] = pass;
            return pass;
        }
    }

    VkFramebuffer GetFramebuffer(VkRenderPass pass, VkImageView colourView, VkImageView depthView,
                                 uint32_t width, uint32_t height)
    {
        if (!pass) return VK_NULL_HANDLE;
        const FramebufferKey key{ pass, colourView, depthView, width, height };
        auto found = g.legacyFramebuffers.find(key);
        if (found != g.legacyFramebuffers.end()) return found->second;

        VkImageView views[2]{};
        uint32_t count = 0;
        if (colourView) views[count++] = colourView;
        if (depthView) views[count++] = depthView;
        if (!count) return VK_NULL_HANDLE;

        VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        info.renderPass = pass;
        info.attachmentCount = count;
        info.pAttachments = views;
        info.width = width;
        info.height = height;
        info.layers = 1;

        VkFramebuffer fb = VK_NULL_HANDLE;
        VkResult res = vkCreateFramebuffer(g.device, &info, nullptr, &fb);
        if (res != VK_SUCCESS)
        {
            LOGE("renderer: vkCreateFramebuffer failed: %d (pass=%p, count=%u, %ux%u)",
                 res, pass, count, width, height);
            return VK_NULL_HANDLE;
        }

        g.legacyFramebuffers[key] = fb;
        return fb;
    }

    void InvalidateFramebuffers()
    {
        for (auto& [k, fb] : g.legacyFramebuffers)
            if (fb) vkDestroyFramebuffer(g.device, fb, nullptr);
        g.legacyFramebuffers.clear();
    }

    void ClearRenderPassCache()
    {
        InvalidateFramebuffers();
        for (auto& [k, pass] : g.legacyRenderPasses)
            if (pass) vkDestroyRenderPass(g.device, pass, nullptr);
        g.legacyRenderPasses.clear();
        for (auto& [k, pass] : ClearPassCache())
            if (pass) vkDestroyRenderPass(g.device, pass, nullptr);
        ClearPassCache().clear();
    }

    void BeginRendering(const Target& colour, const Target& depth, uint32_t width,
                        uint32_t height, uint32_t areaWidth, uint32_t areaHeight)
    {
        const VkImageView colourView = colour.view, depthView = depth.view;
        if (!colourView && !depthView) { EndPass(); return; }

        // Both attachments of a pass have to be drawn at one scale.
        const float scale = colourView ? colour.scale : depth.scale;
        uint32_t maxW = HostOf(width, scale);
        uint32_t maxH = HostOf(height, scale);
        if (colourView)
        {
            maxW = std::min(maxW, HostOf(colour.width, colour.scale));
            maxH = std::min(maxH, HostOf(colour.height, colour.scale));
        }
        if (depthView)
        {
            maxW = std::min(maxW, HostOf(depth.width, depth.scale));
            maxH = std::min(maxH, HostOf(depth.height, depth.scale));
        }
        // A pass whose render area is smaller than its colour image leaves
        // the rest of that image black -- the replay's cut right side.
        // Named whenever the pairing changes, so one run says whether any
        // pass still clips, and at what scales.
        if (colourView && depthView &&
            (colour.scale != depth.scale ||
             maxW < HostOf(colour.width, colour.scale) ||
             maxH < HostOf(colour.height, colour.scale)))
        {
            // Every distinct pairing once, heights and the opened area
            // included: the log's repeat shaping hides later lines of
            // the same shape, so the scales are also named in words.
            static std::unordered_set<uint64_t> told;
            const uint64_t signature =
                (uint64_t(colour.width) << 52) | (uint64_t(colour.height) << 40) |
                (uint64_t(depth.width) << 28) | (uint64_t(depth.height) << 16) |
                (uint64_t(uint32_t(colour.scale * 16.0f)) << 8) |
                uint64_t(uint32_t(depth.scale * 16.0f));
            if (told.insert(signature).second)
            {
                static const char* kSixteenths[] = {
                    "zero", "one", "two", "three", "four", "five", "six", "seven",
                    "eight", "nine", "ten", "eleven", "twelve", "thirteen",
                    "fourteen", "fifteen", "sixteen",
                };
                const uint32_t colourSixteenths =
                    std::min(16u, uint32_t(colour.scale * 16.0f));
                const uint32_t depthSixteenths =
                    std::min(16u, uint32_t(depth.scale * 16.0f));
                LOGW("renderer: a pass pairs colour-%s depth-%s: %ux%u colour surface at scale %.4g with a %ux%u depth surface at %.4g; pass %ux%u render area %ux%u of %ux%u frame %llu",
                     kSixteenths[colourSixteenths], kSixteenths[depthSixteenths],
                     colour.width, colour.height, colour.scale, depth.width, depth.height,
                     depth.scale, width, height, maxW, maxH,
                     HostOf(colour.width, colour.scale),
                     HostOf(colour.height, colour.scale),
                     (unsigned long long)g.frames);
            }
        }
        const VkExtent2D full{ std::max(1u, maxW), std::max(1u, maxH) };
        // The part of it this pass is opened over: never more than all of it.
        VkExtent2D area = full;
        uint32_t coveredW = width, coveredH = height;
        if (g.smallPasses && areaWidth && areaHeight && (areaWidth < width || areaHeight < height))
        {
            coveredW = std::min(areaWidth, width);
            coveredH = std::min(areaHeight, height);
            area.width = std::clamp(HostOf(coveredW, scale), 1u, full.width);
            area.height = std::clamp(HostOf(coveredH, scale), 1u, full.height);
        }

        EndPass();
        ReportEconomy();
        // A deferred clear on either attachment lands here (pass_trim.h):
        // as this pass's CLEAR load when the pass opens over the whole
        // image -- no transfer clear before it, no LOAD of cleared
        // contents into the tiles -- and by transfer when it does not,
        // a CLEAR load clearing only the render area where the guest
        // clear cleared the whole surface.
        uint32_t clearMask = 0;
        VkClearColorValue colourClearValue{};
        VkClearDepthStencilValue depthClearValue{};
        const auto decideClear = [&area](const Target& target) {
            const passtrim::PendingClear* pending = PendingOf(target);
            if (!pending || !pending->Any()) return passtrim::ClearAction::None;
            const bool whole = area.width == HostOf(target.width, target.scale) &&
                               area.height == HostOf(target.height, target.scale);
            return passtrim::DecideClear(*pending,
                                         whole ? passtrim::ClearUse::PassWholeImage
                                               : passtrim::ClearUse::PassPartialImage);
        };
        if (colourView)
        {
            if (decideClear(colour) == passtrim::ClearAction::Transfer)
                MaterialiseClear(colour);
            else if (decideClear(colour) == passtrim::ClearAction::InPass)
            {
                passtrim::PendingClear& pending = EconomyOf(colour).pending;
                clearMask |= kClearColour;
                for (int i = 0; i < 4; i++)
                    colourClearValue.float32[i] = pending.colourValue[i];
            }
        }
        if (depthView)
        {
            if (decideClear(depth) == passtrim::ClearAction::Transfer)
                MaterialiseClear(depth);
            else if (decideClear(depth) == passtrim::ClearAction::InPass)
            {
                passtrim::PendingClear& pending = EconomyOf(depth).pending;
                if (pending.depth) clearMask |= kClearDepth;
                if (pending.stencil) clearMask |= kClearStencil;
                depthClearValue = { pending.depthValue, pending.stencilValue };
            }
        }

        const bool legacy = vk::pipeline::LegacyMode();
        VkRenderPass legacyPass = VK_NULL_HANDLE;
        VkFramebuffer legacyFb = VK_NULL_HANDLE;
        if (legacy)
        {
            const VkFormat cFmt = colourView ? colour.format : VK_FORMAT_UNDEFINED;
            const VkFormat dFmt = depthView ? depth.format : VK_FORMAT_UNDEFINED;
            VkSampleCountFlagBits samples = (cFmt != VK_FORMAT_UNDEFINED) ? colour.samples : depth.samples;
            if (samples == 0) samples = VK_SAMPLE_COUNT_1_BIT;
            legacyPass = clearMask ? GetClearRenderPass(cFmt, dFmt, samples, clearMask)
                                   : GetRenderPass(cFmt, dFmt, samples);
            legacyFb = GetFramebuffer(legacyPass, colourView, depthView, full.width, full.height);
            if (!legacyPass || !legacyFb)
            {
                LOGE("renderer: BeginRendering failed to acquire render pass (%p) or framebuffer (%p)",
                     legacyPass, legacyFb);
                return;
            }
        }
        // The pass is acquired, so the clears it carries are spent. (A
        // failed acquisition above returns with them still pending.)
        if (clearMask & kClearColour)
        {
            passtrim::ConsumeClear(EconomyOf(colour).pending);
            NoteWrite(colour);
            economyCounts.inPass++;
        }
        if (clearMask & (kClearDepth | kClearStencil))
        {
            passtrim::ConsumeClear(EconomyOf(depth).pending);
            NoteWrite(depth);
            economyCounts.inPass++;
        }
        const VkQueryPool timestamps = g.timingOn ? g.passTiming[g.slot].pool : VK_NULL_HANDLE;
        uint32_t timed = ~0u;
        if (timestamps && g.passTiming[g.slot].count < State::kTimedPasses)
        {
            timed = g.passTiming[g.slot].count++;
            g.passTiming[g.slot].key[timed] = PassTimingKey(area.width, area.height,
                colourView ? uint32_t(colour.samples) : uint32_t(depth.samples), depthView != VK_NULL_HANDLE);
        }
        g.timedPass = timed;
        // Lean barriers (Testing tab, off by default): with nothing recorded
        // since the last pass ended, its barrier already ordered everything
        // this one would (pass_trim.h), so it is left out. Live (the pause
        // panel): loaded per pass, so a flip lands on the next pass begun;
        // g.leanBarriers keeps the boot value for the boot log. Turning it
        // on mid-frame is sound -- the covered-generation test still has
        // to hold before any barrier is skipped -- and turning it off
        // simply resumes keeping every barrier.
        static env::LiveValue& leanBarriers = env::Live("PES17_TESTING_LEAN_BARRIERS");
        const bool skipBarrier = vk::passtrim::SkipBeginBarrier(
            env::LiveFlag(leanBarriers), g.barrierCovered, g.recordGeneration);
        if (skipBarrier) g.beginBarriersSkipped++;
        else g.beginBarriersKept++;
        Record([=](VkCommandBuffer command) {
            if (timed != ~0u)
                vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, 2 * timed);
            // What a render pass's dependency in from the outside was: a frame
            // is many passes over the same attachments, with copies and clears
            // between them, and this one waits for their writes.
            if (!skipBarrier)
            {
                VkMemoryBarrier before{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
                before.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                       VK_ACCESS_TRANSFER_WRITE_BIT;
                before.dstAccessMask = kColourAccess | kDepthAccess;
                vkCmdPipelineBarrier(command,
                                     kColourStages | kDepthStages | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     kColourStages | kDepthStages, 0, 1, &before, 0, nullptr, 0,
                                     nullptr);
            }
            if (legacy)
            {
                VkRenderPassBeginInfo beginInfo{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
                beginInfo.renderPass = legacyPass;
                beginInfo.framebuffer = legacyFb;
                beginInfo.renderArea.extent = area;
                // Clear values in attachment order: colour, then depth.
                VkClearValue clearValues[2]{};
                uint32_t clearCount = 0;
                if (colourView) clearValues[clearCount++].color = colourClearValue;
                if (depthView) clearValues[clearCount++].depthStencil = depthClearValue;
                beginInfo.clearValueCount = clearCount;
                beginInfo.pClearValues = clearValues;
                vkCmdBeginRenderPass(command, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);
            }
            else
            {
                // LOAD, not CLEAR: a frame is many rendering instances -- one per
                // change of target -- and only the title's own draws clear anything.
                // The exception is a deferred clear landing here: the title
                // did clear, and CLEAR is that clear stated in the pass
                // instead of a transfer before it (pass_trim.h).
                VkRenderingAttachmentInfoKHR colourAttachment{
                    VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
                colourAttachment.imageView = colourView;
                colourAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                colourAttachment.loadOp = (clearMask & kClearColour)
                    ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
                colourAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                colourAttachment.clearValue.color = colourClearValue;
                VkRenderingAttachmentInfoKHR depthAttachment = colourAttachment;
                depthAttachment.imageView = depthView;
                depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                depthAttachment.loadOp = (clearMask & kClearDepth)
                    ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
                depthAttachment.clearValue.depthStencil = depthClearValue;
                // Stencil has its own attachment info so a depth-only
                // clear LOADs the stencil it must preserve, and a
                // stencil-only clear LOADs the depth.
                VkRenderingAttachmentInfoKHR stencilAttachment = depthAttachment;
                stencilAttachment.loadOp = (clearMask & kClearStencil)
                    ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
                // What the pass has, and no more: a pipeline made for a colour-only or
                // depth-only target names no attachment of the other kind, and a render
                // pass instance that lists one (a null view) does not match it. A driver
                // that checks, as Adreno 740's does, draws tile-shaped garbage.
                VkRenderingInfoKHR info{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
                info.renderArea.extent = area;
                info.layerCount = 1;
                info.colorAttachmentCount = colourView ? 1 : 0;
                info.pColorAttachments = colourView ? &colourAttachment : nullptr;
                info.pDepthAttachment = depthView ? &depthAttachment : nullptr;
                info.pStencilAttachment = depthView ? &stencilAttachment : nullptr;
                dispatch.beginRendering(command, &info);
            }
        });
        OpenGuestQuery();
        // The pass may write both attachments, so neither twin answers
        // for its source from here on (pass_trim.h). Opening the pass is
        // the write that counts: a read only ever follows EndPass, by
        // when every draw of the pass is recorded behind this.
        if (colourView) NoteWrite(colour);
        if (depthView) NoteWrite(depth);
        g.currentColour = colour.view;
        g.currentDepth = depth.view;
        g.currentSamples = uint32_t(colour.samples);
        g.currentWidth = width;
        g.currentHeight = height;
        g.currentScale = scale;
        g.passAreaWidth = coveredW;
        g.passAreaHeight = coveredH;
    }

    // The Xenos clears the EDRAM surface as part of the resolve that reads it
    // (bits 8 and 9 of RB_COPY_CONTROL). Without the clear every frame is drawn
    // on top of the last.
    void ClearAfterResolve(const gpu::RegisterFile& r, const gpu::CopyControl& control)
    {
        if (g_dumpDraws)
        {
            const gpu::SurfaceInfo surface{ r[gpu::RB_SURFACE_INFO] };
            const gpu::ColorInfo colour{ r[gpu::RB_COLOR_INFO] };
            const bool found = FindTarget({ colour.BaseTile(), surface.Pitch(), uint32_t(ColourFormatFor(colour.Format())),
                                            surface.MsaaSamples(), false }) != nullptr;
            LOGW("DUMP   resolve clear: control %08X colour %d (value %08X, target tile %u pitch %u fmt %u x%u %s) depth %d (value %08X)",
                 r[gpu::RB_COPY_CONTROL], control.ClearsColor() ? 1 : 0, r[gpu::RB_COLOR_CLEAR], colour.BaseTile(),
                 surface.Pitch(), colour.Format(), surface.MsaaSamples(), found ? "found" : "NOT FOUND",
                 control.ClearsDepth() ? 1 : 0, r[gpu::RB_DEPTH_CLEAR]);
        }
        if (!control.ClearsColor() && !control.ClearsDepth()) return;

        if (control.ClearsColor())
        {
            const gpu::SurfaceInfo surface{ r[gpu::RB_SURFACE_INFO] };
            const gpu::ColorInfo colour{ r[gpu::RB_COLOR_INFO] };
            if (Target* target = FindTarget({ colour.BaseTile(), surface.Pitch(),
                                              uint32_t(ColourFormatFor(colour.Format())),
                                              surface.MsaaSamples(), false }))
            {
                // RB_COLOR_CLEAR is the packed colour in the surface's own format;
                // for the 8_8_8_8 family that is ARGB, most significant byte first.
                const uint32_t packed = r[gpu::RB_COLOR_CLEAR];
                VkClearColorValue value{};
                value.float32[0] = ((packed >> 16) & 0xFF) / 255.0f;
                value.float32[1] = ((packed >>  8) & 0xFF) / 255.0f;
                value.float32[2] = ((packed >>  0) & 0xFF) / 255.0f;
                value.float32[3] = ((packed >> 24) & 0xFF) / 255.0f;
                if (DeferClears() && target->image)
                {
                    // The frame's clear, remembered: the next frame's
                    // first pass over this surface CLEARs instead of
                    // LOADing what this transfer would have written.
                    EndPassIfBound(*target);
                    passtrim::DeferColourClear(EconomyOf(*target).pending, value.float32);
                    NoteWrite(*target);
                    economyCounts.deferred++;
                }
                else
                {
                MaterialiseClear(*target);
                NoteWrite(*target);
                VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                RecordBarrier(target->image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                              kColourStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
                const VkImage image = target->image;
                Record([=](VkCommandBuffer command) {
                    vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                         &value, 1, &range);
                });
                RecordBarrier(target->image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, kColourAccess,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, kColourStages);
                }
            }
        }

        if (control.ClearsDepth())
        {
            const gpu::SurfaceInfo surface{ r[gpu::RB_SURFACE_INFO] };
            const gpu::DepthInfo depthInfo{ r[gpu::RB_DEPTH_INFO] };
            if (Target* target = FindTarget(DepthKey(depthInfo.BaseTile(), uint32_t(g.depthFormat),
                                                     surface.MsaaSamples())))
            {
                // The stored value is 24-bit depth with stencil in the low byte.
                const uint32_t packed = r[gpu::RB_DEPTH_CLEAR];
                VkClearDepthStencilValue value{ float(packed >> 8) / float(0xFFFFFF),
                                                uint32_t(packed & 0xFF) };
                if (DeferClears() && target->image)
                {
                    EndPassIfBound(*target);
                    passtrim::DeferDepthClear(EconomyOf(*target).pending,
                                              value.depth, true, value.stencil);
                    NoteWrite(*target);
                    economyCounts.deferred++;
                }
                else
                {
                MaterialiseClear(*target);
                NoteWrite(*target);
                constexpr VkImageAspectFlags kBoth =
                    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
                VkImageSubresourceRange range{ kBoth, 0, 1, 0, 1 };
                RecordBarrier(target->image, kBoth,
                              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                              kDepthStages, VK_PIPELINE_STAGE_TRANSFER_BIT);
                const VkImage image = target->image;
                Record([=](VkCommandBuffer command) {
                    vkCmdClearDepthStencilImage(command, image,
                                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                &value, 1, &range);
                });
                RecordBarrier(target->image, kBoth,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, kDepthAccess,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, kDepthStages);
                }
            }
        }
    }

    // A new target leaves UNDEFINED and is cleared before any frame's
    // render pass loads it. Deferred, that clear is remembered with the
    // layout still undefined and lands by transfer at the first use, in
    // the frame's own command buffer -- making a target (a scene-scale
    // step remakes the full-frame surfaces) no longer submits on the
    // set-up buffer and waits for the GPU to drain. With deferral off it
    // is the one-shot set-up submission it always was.
    void ClearNewTarget(Target& target)
    {
        if (DeferClears() && target.image)
        {
            passtrim::PendingClear& pending = EconomyOf(target).pending;
            if (target.depth)
            {
                // Zero, not one: a level tests GEQUAL, and RB_DEPTH_CLEAR is zero.
                passtrim::DeferDepthClear(pending, 0.0f, true, 0);
            }
            else
            {
                // Not black, as below: an undrawn target stays
                // distinguishable from an empty resolve.
                const float value[4] = { 0.06f, 0.07f, 0.10f, 1.0f };
                passtrim::DeferColourClear(pending, value);
            }
            pending.undefinedLayout = true;
            NoteWrite(target);
            economyCounts.deferred++;
            return;
        }
        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = g.setup;
        if (vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS) return;

        const VkImageAspectFlags aspect = target.depth
            ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
            : VK_IMAGE_ASPECT_COLOR_BIT;
        Barrier(cmd, target.image, aspect, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageSubresourceRange range{ aspect, 0, 1, 0, 1 };
        if (target.depth)
        {
            // Zero, not one: a level tests GEQUAL, and RB_DEPTH_CLEAR is zero.
            VkClearDepthStencilValue value{ 0.0f, 0 };
            vkCmdClearDepthStencilImage(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        &value, 1, &range);
        }
        else
        {
            // Not black: a target the title has not drawn into, and a frame that reached
            // the screen without a draw, are then distinguishable from an empty resolve.
            VkClearColorValue value{};
            value.float32[0] = 0.06f; value.float32[1] = 0.07f;
            value.float32[2] = 0.10f; value.float32[3] = 1.0f;
            vkCmdClearColorImage(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &value, 1, &range);
        }
        Barrier(cmd, target.image, aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                target.depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                             : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                target.depth ? kDepthAccess : kColourAccess,
                VK_PIPELINE_STAGE_TRANSFER_BIT, target.depth ? kDepthStages : kColourStages);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        {
            std::lock_guard lock(vk::pipeline::QueueMutex());
            vkResetFences(g.device, 1, &g.setupFence);
            vkQueueSubmit(g.queue, 1, &submit, g.setupFence);
        }
        // The wait stays outside the queue lock: a scale step remakes
        // targets and clears them, and holding the lock across the fence
        // blocked every renderer and presenter submission behind the
        // whole GPU drain -- the queue mutex wait averaged 8.8 ms a call
        // in a match, which is stutter the player feels directly.
        VkResult res = vkWaitForFences(g.device, 1, &g.setupFence, VK_TRUE, 2000000000ull);
        if (res == VK_TIMEOUT)
        {
            LOGW("renderer: waiting for the set-up fence took >2 seconds; continuing wait...");
            res = vkWaitForFences(g.device, 1, &g.setupFence, VK_TRUE, UINT64_MAX);
        }
        vk::pipeline::Failed(res, "the set-up fence");
    }
}

#endif  // PES17_HAVE_VULKAN
