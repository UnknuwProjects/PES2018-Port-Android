// Command buffers and their submission: the frame slots, the end of a frame,
// and the title's occlusion queries, which live and die with the render passes.
#include "renderer_state.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>
#include "capture.h"
#include "presenter.h"
#include "framegen.h"
#include "texture_cache.h"
#include "../../log.h"
#include "../../pacing_trace.h"
#include "../../report.h"
#include "../../telemetry.h"
#include "../../match_state.h"
#include "../../frame_rate.h"
#ifdef PES17_ANDROID
#include "../../android/android.h"
#endif

#ifdef PES17_HAVE_VULKAN

namespace vk::renderer::detail
{
    // Destroying an image the GPU may still use. Waiting for the device is not
    // enough on its own: it covers work already submitted, and the command buffer
    // being recorded -- a render pass open on the very view about to go, or a
    // copy out of it -- has not been. Destroying under it leaves that buffer
    // pointing at freed memory, and submitting it has the GPU write through
    // addresses nothing backs: the page faults every run of this runtime logged
    // until one of them hung the driver and took the machine down. So the open
    // buffer is finished and waited for first, and a fresh one is begun if the
    // caller was in the middle of recording. Commands the recorder thread has
    // not made yet name it too, so it is waited for as well.
    void RetireBeforeDestroy()
    {
        const bool wasRecording = g.recording;
        if (wasRecording) Submit(true);
        vk::record::Drain();
        // The queue is in order, so nothing is outstanding afterwards.
        vkDeviceWaitIdle(g.device);
        for (uint32_t i = 0; i < g.frameSlots; i++) g.slots[i].inFlight = false;
        if (wasRecording) BeginFrame();
    }

    bool BeginFrame()
    {
        if (g.recording) return true;

        // Round to the next slot and wait only if the GPU has not finished with
        // it. With three of them and a wait at the present, that is normally
        // already true and this costs nothing; the deep queue's six are the
        // same ring, longer.
        g.slot = (g.slot + 1) % g.frameSlots;
        State::Slot& slot = g.slots[g.slot];
        if (!WaitForSlot(slot, "a frame slot's fence")) return false;
        NoteCompleted();
        if (g.timingOn) CollectPassTimings(g.slot);
        g.arenaBase = slot.arenaBase;
        vk::textures::BeginUploads(g.slot);
        g.ended.clear();
        g.segment = 0;
        g.command = slot.buffers[0];
        vk::record::Into(g.command);
        const VkDevice device = g.device;
        const VkCommandPool pool = slot.commands;
        Record([=](VkCommandBuffer) { vkResetCommandPool(device, pool, 0); });
        BeginSegmentBuffer();
        if (g.timingOn)
        {
            const VkQueryPool timestamps = g.passTiming[g.slot].pool;
            g.passTiming[g.slot].count = 0;
            Record([=](VkCommandBuffer command) {
                vkCmdResetQueryPool(command, timestamps, 0, 2 * State::kTimedPasses);
            });
        }
        g.arenaUsed = 0;
        g.vertexCopies.clear();
        g.constantWindows[0].valid = g.constantWindows[1].valid = false;
        g.fetchBlock.valid = g.booleans.valid = g.loops.valid = false;
        g.recording = true;
        return true;
    }

    // Begins g.command. Set 2 is the arena as dwords and is the same for every
    // draw in the frame, so it is bound once a command buffer instead of eight
    // million times.
    void BeginSegmentBuffer()
    {
        const VkPipelineLayout layout = static_cast<VkPipelineLayout>(vk::pipeline::Layout());
        const VkDescriptorSet memorySet = g.memorySet;
        // The storage window is this slot's share of the arena: a vertex fetch constant holds an offset
        // from it (renderer_arena.cpp).
        const uint32_t windowOffset = g.arenaBase;
        Record([=](VkCommandBuffer command) {
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vkBeginCommandBuffer(command, &begin) != VK_SUCCESS)
                LOGW("renderer: a frame's command buffer would not begin");
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                    bindings::kArenaSet, 1, &memorySet, 1, &windowOffset);
        });
        // A fresh command buffer remembers nothing.
        g.bound = State::Bound{};
        g.currentColour = g.currentDepth = VK_NULL_HANDLE;
        g.segmentDraws = false;
    }

    // The command processor is about to report the draws so far done
    // (vk::renderer::BeforeCompletion): the segment's textures are read for
    // the last time, and its draws closed off in a command buffer of their
    // own, so what is read after this reaches only the draws after it. The
    // submission goes on in the next command buffer, and is still one.
    void CloseSegment()
    {
        EndPass();
        if (void* uploads = vk::textures::EndSegment())
            g.ended.push_back(static_cast<VkCommandBuffer>(uploads));
        g.ended.push_back(g.command);
        Record([](VkCommandBuffer command) {
            if (vkEndCommandBuffer(command) != VK_SUCCESS)
                LOGW("renderer: a segment's command buffer would not end");
        });
        State::Slot& slot = g.slots[g.slot];
        if (++g.segment >= slot.buffers.size())
        {
            // The recorder may be making calls into the pool's other buffers:
            // it has to be done with them before the pool is touched here.
            vk::record::Drain();
            VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocate.commandPool = slot.commands;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = kSegmentBuffers;
            const size_t had = slot.buffers.size();
            slot.buffers.resize(had + kSegmentBuffers);
            if (vkAllocateCommandBuffers(g.device, &allocate, slot.buffers.data() + had) != VK_SUCCESS)
                LOGE("renderer: no command buffers for another segment");
        }
        g.command = slot.buffers[g.segment];
        vk::record::Into(g.command);
        BeginSegmentBuffer();
        g.segments++;
    }

    // The title brackets the draws it wants counted with two EVENT_WRITE_ZPD
    // events, which can be minutes of draws apart in command-buffer terms and
    // can cross any number of render passes. A Vulkan occlusion query has to
    // begin and end inside one render pass instance, so the bracket becomes one
    // query per pass it covers and the counts are added up.
    void OpenGuestQuery()
    {
        if (!g.guestCounting || g.guestQueryOpen) return;
        if (!g.guestQueries || g.guestQueryCount >= kMaxGuestQueries) return;
        const VkQueryPool pool = g.guestQueries;
        const uint32_t query = g.guestQueryFirst + g.guestQueryCount;
        const VkQueryControlFlags flags =
            vk::pipeline::PreciseOcclusionQueries() ? VK_QUERY_CONTROL_PRECISE_BIT : 0;
        Record([=](VkCommandBuffer command) { vkCmdBeginQuery(command, pool, query, flags); });
        g.guestQueryOpen = true;
    }

    void CloseGuestQuery()
    {
        if (!g.guestQueryOpen) return;
        const VkQueryPool pool = g.guestQueries;
        const uint32_t query = g.guestQueryFirst + g.guestQueryCount++;
        Record([=](VkCommandBuffer command) { vkCmdEndQuery(command, pool, query); });
        g.guestQueryOpen = false;
    }

    void EndPass()
    {
        CloseGuestQuery();
        const uint32_t timed = g.timedPass;
        const VkQueryPool timestamps = g.timingOn ? g.passTiming[g.slot].pool : VK_NULL_HANDLE;
        g.timedPass = ~0u;
        if (g.currentColour || g.currentDepth)
            Record([=](VkCommandBuffer command) {
                if (vk::pipeline::LegacyMode())
                    vkCmdEndRenderPass(command);
                else
                    dispatch.endRendering(command);
                if (timestamps && timed != ~0u)
                    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 2 * timed + 1);
                // What a render pass's dependency out to the outside was: the
                // copies, clears, passes and sampling after it see its writes.
                VkMemoryBarrier after{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
                after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                after.dstAccessMask = kColourAccess | kDepthAccess | VK_ACCESS_TRANSFER_READ_BIT |
                                      VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(command, kColourStages | kDepthStages,
                                     kColourStages | kDepthStages | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                     0, 1, &after, 0, nullptr, 0, nullptr);
            });
        // The barrier just recorded covers a pass begun with nothing
        // recorded since (lean barriers, pass_trim.h). A pass that was not
        // open recorded nothing and covers nothing new.
        if (g.currentColour || g.currentDepth)
            g.barrierCovered = g.recordGeneration;
        g.currentColour = g.currentDepth = VK_NULL_HANDLE;
    }

    // What a pass was, as one number: width, height, samples and whether it had depth.
    uint32_t PassTimingKey(uint32_t width, uint32_t height, uint32_t samples, bool depth)
    {
        return (std::min(width, 4095u) << 20) | (std::min(height, 2047u) << 9) | ((samples & 7u) << 1) | (depth ? 1u : 0u);
    }

    // The slot's passes of the frame it last held, now finished: their GPU times are
    // added up by kind, and every 600 frames the costliest kinds are logged.
    void CollectPassTimings(uint32_t slotIndex)
    {
        State::PassTiming& timing = g.passTiming[slotIndex];
        static std::map<uint32_t, std::pair<double, uint32_t>> totals;   // key -> ns, passes
        static double frameNs = 0; static uint32_t frames = 0, passes = 0;
        if (timing.count && timing.pool)
        {
            uint64_t ticks[2 * State::kTimedPasses];
            const uint32_t n = std::min(timing.count, State::kTimedPasses);
            const bool read = vkGetQueryPoolResults(g.device, timing.pool, 0, 2 * n,
                                                    sizeof(uint64_t) * 2 * n, ticks,
                                                    sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
            double sum = 0;
            uint32_t stamped = 0;
            if (read)
            {
                for (uint32_t i = 0; i < n; i++)
                {
                    if (ticks[2 * i + 1] < ticks[2 * i]) continue;
                    const double ns = double(ticks[2 * i + 1] - ticks[2 * i]) * g.timestampPeriod;
                    auto& entry = totals[timing.key[i]];
                    entry.first += ns; entry.second++;
                    sum += ns;
                    stamped++;
                }
                frameNs += sum; passes += n; frames++;
            }
            // A world frame is twenty-odd passes; a menu or a cutscene is a handful and says
            // nothing about what the match costs. The GPU-ms rule is handed the failures
            // too (-1, or a zero total): a run of them turns it off for the session and
            // puts the scale back (dynamic_scale.h), rather than steering by a dead clock.
            if (g.dynamicScale && (g.loadScale || g.gpuDynRes) && n >= 10 &&
                (g.gpuDynRes || (read && stamped)))
            {
                g.dynScale.Note(read && stamped ? sum / 1e6 : -1.0);
                if (g.gpuDynRes && g.dynScale.Failed() && !g.gpuDynResFailedLogged)
                {
                    g.gpuDynResFailedLogged = true;
                    LOGW("renderer: GPU dynamic resolution: the pass timing stopped making sense, "
                         "so it is off for this run and the scene scale is back at %u/16",
                         unsigned(g.dynScale.Current()));
                }
            }
        }
        if (!g.timingReport)
        {
            // Collected for the dynamic scale and not to be logged.
            totals.clear(); frameNs = 0; frames = 0; passes = 0;
        }
        else if (frames >= 600)
        {
            std::vector<std::pair<uint32_t, std::pair<double, uint32_t>>> rows(totals.begin(), totals.end());
            std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
            LOGW("gpu: %u frames, %.1f passes and %.2f ms of pass time a frame (the passes' own clock, not the frame's)",
                 frames, double(passes) / frames, frameNs / frames / 1e6);
            for (size_t i = 0; i < rows.size() && i < 8; i++)
            {
                const uint32_t key = rows[i].first;
                LOGW("gpu:   %4ux%-4u %ux %s  %.2f ms a frame in %.1f passes (%.3f ms each)",
                     key >> 20, (key >> 9) & 0x7FF, (key >> 1) & 7u, (key & 1) ? "colour+depth" : "colour only",
                     rows[i].second.first / frames / 1e6, double(rows[i].second.second) / frames,
                     rows[i].second.first / rows[i].second.second / 1e6);
            }
            totals.clear(); frameNs = 0; frames = 0; passes = 0;
        }
    }

    // Submissions the GPU has finished, struck off without waiting: a slot's
    // flag otherwise stays set until the slot is reused, so the depth counted
    // at each submit read a saturated three even when the oldest frame had
    // finished long before. Only a submission the recorder has handed to the
    // queue can be judged -- before that the fence still says what it said
    // about the one before. The consumer owns the flags, so this runs there.
    // Returns how many submissions are still unfinished.
    uint32_t PollCompleted()
    {
        uint32_t depth = 0;
        for (uint32_t i = 0; i < g.frameSlots; i++)
        {
            State::Slot& slot = g.slots[i];
            if (!slot.inFlight) continue;
            if (vk::record::Done(slot.queuedAt) &&
                vkGetFenceStatus(g.device, slot.fence) == VK_SUCCESS)
                slot.inFlight = false;
            else
                depth++;
        }
        return depth;
    }

    // `wait` when the CPU is about to read what the submission produced -- a
    // frame read back, an occlusion query's count -- or free what it uses.
    // Otherwise it is queued and the caller carries straight on, with up to
    // frameSlots submissions on the GPU at once. The window thread is handed
    // a finished frame only after this submission is in (ShowImage rides the
    // recorder behind it), and copies it out on its own queue where the
    // family gave it one, this queue where it did not.
    //
    // The submission itself is the recorder thread's, after the commands before
    // it; the serial is the consumer's, counted here.
    bool Submit(bool wait)
    {
        Stopwatch watch(g.submitNanoseconds);
        if (!g.recording) return true;
        EndPass();
        if (g.arenaUsed > g.arenaPeak) g.arenaPeak = g.arenaUsed;
        g.recording = false;

        State::Slot& slot = g.slots[g.slot];
        // The last segment's textures are read for the last time, and its
        // uploads go just ahead of its draws, after the segments before.
        std::vector<VkCommandBuffer> buffers;
        buffers.swap(g.ended);
        if (void* uploads = vk::textures::EndSubmission())
            buffers.push_back(static_cast<VkCommandBuffer>(uploads));
        buffers.push_back(g.command);
        const VkDevice device = g.device;
        const VkQueue queue = g.queue;
        const VkFence fence = slot.fence;
        // The queue counters, by pointer: the lambda runs on the recorder
        // thread and must not read the consumer's state, but the atomics
        // themselves never move and only ever grow.
        auto* const submitNs = &g.queueSubmitNs;
        auto* const submitCalls = &g.queueSubmitCalls;
        auto* const mutexWaitNs = &g.queueMutexWaitNs;
        auto* const mutexWaits = &g.queueMutexWaits;
        Record([=, buffers = std::move(buffers)](VkCommandBuffer command) {
            const bool ended = vkEndCommandBuffer(command) == VK_SUCCESS;
            if (!ended) LOGW("renderer: a frame's command buffer would not end");
            VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submit.commandBufferCount = uint32_t(buffers.size());
            submit.pCommandBuffers = buffers.data();
            const auto nsSince = [](std::chrono::steady_clock::time_point from) {
                return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - from).count());
            };
            // The fence is reset before the queue mutex is taken: nobody
            // waits on this slot's fence until the recorder has made this
            // call (WaitForSlot waits for its position first), so the
            // reset races no waiter, and the mutex -- which the presenter
            // may be holding across a blocking present -- is held for the
            // submission alone, not for the calls around it.
            vkResetFences(device, 1, &fence);
            const auto lockFrom = std::chrono::steady_clock::now();
            std::unique_lock lock(vk::pipeline::QueueMutex());
            const uint64_t mutexWaitedNs = nsSince(lockFrom);
            // Whatever happens the fence is signalled, or whoever waits for
            // this slot waits for ever. Timed as it stands: what the driver
            // charges for the submission itself, empty one included.
            const auto submitFrom = std::chrono::steady_clock::now();
            const bool submitted = ended &&
                !vk::pipeline::Failed(vkQueueSubmit(queue, 1, &submit, fence),
                                      "a frame's submission");
            if (!submitted)
            {
                VkSubmitInfo emptySubmit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
                vkQueueSubmit(queue, 1, &emptySubmit, fence);
            }
            const uint64_t submitTookNs = nsSince(submitFrom);
            lock.unlock();
            mutexWaitNs->fetch_add(mutexWaitedNs, std::memory_order_relaxed);
            mutexWaits->fetch_add(1, std::memory_order_relaxed);
            submitNs->fetch_add(submitTookNs, std::memory_order_relaxed);
            submitCalls->fetch_add(1, std::memory_order_relaxed);
            if (submitted)
            {
                // Let the warmup thread know the GPU is being used for rendering
                // so it can throttle pipeline compilation (backpressure).
                NoteRenderSubmit();
            }
        });
        slot.inFlight = true;
        slot.serial = ++g.submissionSerial;
        slot.queuedAt = vk::record::Position();
        // How deep the queue stands with this one in it, for the report:
        // finished submissions are struck off first, so the count is the
        // depth the driver actually holds, not the flags' memory of it.
        {
            const uint32_t depth = PollCompleted();
            g.inFlightSum.fetch_add(depth, std::memory_order_relaxed);
            g.inFlightSamples.fetch_add(1, std::memory_order_relaxed);
            if (depth > g.inFlightMax.load(std::memory_order_relaxed))
                g.inFlightMax.store(depth, std::memory_order_relaxed);
        }
        g.submits++;
        if (!wait) return true;

        if (!WaitForSlot(slot, "a frame slot's fence")) return false;
        // One queue, submitted in order: this one being done says all of them are.
        for (uint32_t i = 0; i < g.frameSlots; i++) g.slots[i].inFlight = false;
        return true;
    }

    bool WaitForSlot(State::Slot& slot, const char* what)
    {
        if (!slot.inFlight) return true;
        Stopwatch waited(g.fenceNanoseconds);
        stutters::Timed timed(stutters::kGpuWaits);
        // Split, always counted: waiting for the recorder to hand the
        // submission to the queue is CPU behind, waiting for its fence is
        // the GPU behind, and the deep queue trades one for the other.
        const auto nsSince = [](std::chrono::steady_clock::time_point from) {
            return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - from).count());
        };
        const auto recordFrom = std::chrono::steady_clock::now();
        vk::record::WaitFor(slot.queuedAt);
        g.slotRecordWaitNs.fetch_add(nsSince(recordFrom), std::memory_order_relaxed);
        g.slotWaits.fetch_add(1, std::memory_order_relaxed);
        if (vkGetFenceStatus(g.device, slot.fence) != VK_SUCCESS)
            g.slotBlocked.fetch_add(1, std::memory_order_relaxed);
        const auto fenceFrom = std::chrono::steady_clock::now();
        report::Timed spent(report::kGpuWait);
        VkResult res = vkWaitForFences(g.device, 1, &slot.fence, VK_TRUE, 2000000000ull);
        if (res == VK_TIMEOUT)
        {
            LOGW("renderer: waiting for %s took >2 seconds; waiting up to 5s...", what);
            res = vkWaitForFences(g.device, 1, &slot.fence, VK_TRUE, 5000000000ull);
        }
        g.slotFenceWaitNs.fetch_add(nsSince(fenceFrom), std::memory_order_relaxed);
        if (res == VK_TIMEOUT)
        {
            LOGE("renderer: fence wait timed out for %s; aborting wait to avoid permanent hang", what);
            slot.inFlight = false;
            return false;
        }
        if (vk::pipeline::Failed(res, what))
            return false;
        slot.inFlight = false;
        return true;
    }

    // Asked once a submission rather than whenever it is wanted: a fence's
    // status is a system call, and the shadow wanted it for every draw that
    // touched a page the title keeps rewriting -- 7% of the consumer thread. A
    // value from a little earlier only makes the answer more cautious.
    void NoteCompleted()
    {
        uint64_t oldestRunning = UINT64_MAX;
        for (uint32_t i = 0; i < g.frameSlots; i++)
        {
            State::Slot& slot = g.slots[i];
            if (slot.inFlight && slot.serial < oldestRunning &&
                (!vk::record::Done(slot.queuedAt) ||
                 vkGetFenceStatus(g.device, slot.fence) != VK_SUCCESS))
                oldestRunning = slot.serial;
        }
        g.completedSerial = oldestRunning == UINT64_MAX ? g.submissionSerial : oldestRunning - 1;
    }

    uint64_t CompletedSerial() { return g.completedSerial; }

    void ApplySceneScale(bool force);   // renderer_targets.cpp

    // The pause panel's live scene settings, consumed at the frame boundary
    // (FinishFrame, before ApplySceneScale): the scene scale the player
    // chose, the heat/load/GPU-ms rules and quality-first, the dynres budget's
    // target rate (the FPS limit and frame generation move it), and the ball
    // scale. Returns true when the scene configuration changed, so the caller
    // applies the scale even on a frame that drew no world and even with
    // every rule off -- the player's own move is not gated on either.
    //
    // The first call only seeds what counts as applied: Initialise already
    // applied the boot values, and a files/scene_scale or files/ball_scale
    // override standing over them is left alone until the panel actually
    // moves the switch.
    bool ConsumeLiveSettings()
    {
        static env::LiveValue& sceneValue = env::Live("PES17_SCENE_SCALE");
        static env::LiveValue& ballValue = env::Live("PES17_BALL_SCALE");
        static env::LiveValue& dynamicValue = env::Live("PES17_DYNAMIC_SCALE");
        static env::LiveValue& heatValue = env::Live("PES17_HEAT_SCALE");
        static env::LiveValue& loadValue = env::Live("PES17_LOAD_SCALE");
        static env::LiveValue& gpuValue = env::Live("PES17_TESTING_GPU_DYNRES");
        static env::LiveValue& qualityValue = env::Live("PES17_TESTING_DYNRES_QUALITY");
        static env::LiveValue& framegenValue = env::Live("PES17_FRAMEGEN");
        static env::LiveValue& lockValue = env::Live("PES17_LOCK_FPS");

        struct Applied
        {
            bool seeded = false;
            int scene16 = 16;
            bool heat = false, load = false, gpu = false, quality = false;
            bool lock = false;
            uint32_t targetFps = 60;
            float ball = 1.0f;
        };
        static Applied applied;

        const int scene16 = int(std::lround(
            std::clamp(env::LiveReal(sceneValue, 1.0), 0.5, 1.0) * 16.0));
        const bool both = env::LiveFlag(dynamicValue);
        const bool heat = both || env::LiveFlag(heatValue);
        const bool load = both || env::LiveFlag(loadValue);
        const bool gpuWanted = env::LiveFlag(gpuValue);
        const bool quality = env::LiveFlag(qualityValue);
        const bool lock = env::LiveFlag(lockValue);
        const uint32_t targetFps = frame_rate::EffectiveTargetFps(
            frame_rate::Limit(),
#ifdef PES17_ANDROID
            android::RefreshHz(),
#else
            0.0,
#endif
            env::LiveFlag(framegenValue));
        const float ball = float(std::clamp(env::LiveReal(ballValue, 1.0), 1.0, 10.0));
        const int ceiling16 = scene16;

        if (!applied.seeded)
        {
            applied = { true, scene16, heat, load, gpuWanted, quality, lock, targetFps, ball };
            return false;
        }

        if (ball != applied.ball)
        {
            applied.ball = ball;
            g.ballScale = ball;
            LOGI("renderer: the ball is drawn %.2gx larger (live)", g.ballScale);
        }

        if (scene16 == applied.scene16 && heat == applied.heat && load == applied.load &&
            gpuWanted == applied.gpu && quality == applied.quality &&
            targetFps == applied.targetFps && lock == applied.lock)
            return false;
        const bool explicitScene = scene16 != applied.scene16;
        applied.scene16 = scene16;
        applied.heat = heat;
        applied.load = load;
        applied.gpu = gpuWanted;
        applied.quality = quality;
        applied.targetFps = targetFps;
        applied.lock = lock;

        if (g.scale != 1)
        {
            // Above internal scale 1 the scene scale is never read
            // (SceneScaleFor), so the whole configuration is inert until a
            // restart at scale 1; only the stated switches are kept current.
            g.gpuDynResWanted = gpuWanted;
            g.dynResQuality = quality;
            g.gpuDynResTargetFps = targetFps;
            LOGI("renderer: live scene settings noted, inert above internal scale 1 "
                 "(scene %d/16, heat %d, load %d, GPU dynamic resolution %d, quality-first %d)",
                 scene16, heat ? 1 : 0, load ? 1 : 0, gpuWanted ? 1 : 0, quality ? 1 : 0);
            return false;
        }

        // The load and GPU-ms rules steer by the pass timestamps; the pools
        // were made at Initialise whenever the device supports them, so this
        // only fails on a device that cannot timestamp at all.
        bool timingAvailable = true;
        for (uint32_t i = 0; i < g.frameSlots; i++)
            if (!g.passTiming[i].pool) timingAvailable = false;
        const bool loadOn = load && timingAvailable;
        const bool gpuOn = gpuWanted && timingAvailable;
        if ((load || gpuWanted) && !timingAvailable)
            LOGW("renderer: the device cannot timestamp render passes, so the scene scale "
                 "cannot follow the GPU time (live switch noted)");

        const int floor = vk::dynscale::Controller::FloorForTarget(
            ceiling16, quality, int(targetFps), lock);
        const double budget = vk::dynscale::Controller::BudgetMsForFps(int(targetFps));
        const bool wasDynamic = g.dynamicScale;
        const bool nowDynamic = heat || loadOn || gpuOn;

        if (!wasDynamic && nowDynamic)
        {
            // Enabling from all-off is the one Configure: a fresh average and
            // learned floor. The standing scale is kept, though -- enabling a
            // rule is not itself a move of the picture.
            const int standing = int(std::lround(g.sceneScale * 16.0f));
            g.dynScale.Configure(ceiling16, floor, budget);
            g.dynScale.SetCurrent(explicitScene ? ceiling16 : standing);
            g.gpuDynResFailedLogged = false;
        }
        else
        {
            // Every other change preserves the controller's state: bounds and
            // budget move under it, and only the player's own scene change
            // (or every rule going off, below) moves the standing scale.
            g.dynScale.SetFloor(floor);
            g.dynScale.SetCeiling(ceiling16);
            g.dynScale.Retarget(budget);
            if (explicitScene) g.dynScale.SetCurrent(ceiling16);
        }
        if (!nowDynamic) g.dynScale.SetCurrent(ceiling16);   // the ceiling, restored
        g.dynScale.SetRules(heat, loadOn);
        g.dynScale.SetGpuMs(gpuOn);
        g.dynScale.SetQualityFirst(quality);
        g.dynScale.SetLock(lock);
        g.dynScale.SetThermal(g.thermalStatus.load(std::memory_order_relaxed));

        g.heatScale = heat;
        g.loadScale = loadOn;
        g.gpuDynRes = gpuOn;
        g.gpuDynResWanted = gpuWanted;
        g.dynResQuality = quality;
        g.gpuDynResCeiling = uint32_t(ceiling16);
        g.gpuDynResFloor = uint32_t(floor);
        g.gpuDynResTargetFps = targetFps;
        g.dynamicScale = nowDynamic;

        // Recording the pass timestamps follows the rules that read them.
        // Counts are cleared either way: results stamped under the old
        // setting must not be collected as the new one's first samples.
        const bool wantTiming = g.timingReport || loadOn || gpuOn;
        if (wantTiming != g.timingOn)
        {
            g.timingOn = wantTiming && timingAvailable;
            for (auto& timing : g.passTiming) timing.count = 0;
        }

        LOGI("renderer: live scene settings: scene %d/16, heat %d, load %d, GPU dynamic "
             "resolution %d, quality-first %d, lock %d, floor %d/16, target %u fps, passes under %.1f ms",
             ceiling16, heat ? 1 : 0, loadOn ? 1 : 0, gpuOn ? 1 : 0, quality ? 1 : 0, lock ? 1 : 0,
             floor, targetFps, budget);
        return true;
    }

    // The shallow queue and its pace (frame_rate.h): at most two renderer
    // submissions unfinished, and above the console's rate submissions
    // spread to the period the screen can show. The guest is decoupled
    // either way -- its commands reach the recorder thread without waiting
    // on the queue mutex, and the only waits here are the consumer's, on a
    // fence or a clock, never on present-wait. PES17_NO_QUEUE_PACE=1 stands
    // both down for a comparison run; the deep queue asked for depth and
    // keeps it.
    bool QueuePaceOff()
    {
        static const bool off = env::Flag("PES17_NO_QUEUE_PACE");
        return off || g.deepQueue;
    }

    struct QueuePaceCounters
    {
        uint64_t frames = 0, brakeWaits = 0, brakeNs = 0;
        uint64_t paceWaits = 0, paceNs = 0;
        uint64_t loggedDepthSum = 0, loggedDepthSamples = 0;
        bool stated = false;
    };
    QueuePaceCounters queuePace;

    uint64_t SteadyNs()
    {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    // Before a frame's submission is queued: if the budget is already
    // unfinished, wait for the oldest of them here instead of banking a
    // third and stalling on its slot a frame later. The wait is the same
    // GPU-bound stall moved one frame earlier, so the rate does not move;
    // what moves is the latency and how full the driver's queue stands
    // when the submit -- and the presenter's, behind the queue mutex --
    // reaches it. A submission something reads back waits for its own
    // fence anyway and is not braked twice.
    void BrakeBeforeSubmit(bool wait)
    {
        if (wait || QueuePaceOff()) return;
        const uint32_t budget = frame_rate::InFlightBudget(
            g.frameSlots, g.deepQueue, vk::framegen::WantsBall());
        if (!queuePace.stated)
        {
            queuePace.stated = true;
            LOGI("renderer: queue pace on: at most %u submissions in flight of %u slots "
                 "(PES17_NO_QUEUE_PACE=1 stands it down)", budget, g.frameSlots);
        }
        if (PollCompleted() < budget) return;
        State::Slot* oldest = nullptr;
        for (uint32_t i = 0; i < g.frameSlots; i++)
            if (g.slots[i].inFlight && (!oldest || g.slots[i].serial < oldest->serial))
                oldest = &g.slots[i];
        if (!oldest) return;
        const uint64_t from = SteadyNs();
        // A failed wait has already logged itself; the frame is submitted
        // over budget rather than dropped with its recording still open.
        WaitForSlot(*oldest, "the oldest submission's fence");
        queuePace.brakeWaits++;
        queuePace.brakeNs += SteadyNs() - from;
    }

    // After the frame is queued and handed to the window: spread the next
    // submission to the screen's period when the limit runs past it, so
    // presents stop blocking in the FIFO swapchain under the queue mutex.
    // Sleeping here, after the handoff, delays only the next frame's
    // recording; the presenter already has this one.
    void PaceAfterSubmit()
    {
        if (QueuePaceOff()) return;
        const uint64_t period = frame_rate::SubmitPeriodNs(
            frame_rate::Limit(),
#ifdef PES17_ANDROID
            android::RefreshHz(),
#else
            0.0,
#endif
            // Frame generation only runs at its half-rate limit, where
            // the period is already 0; asked for at a high limit it is
            // not running and must not stand the pace down.
            vk::framegen::WantsBall() && frame_rate::Limit() <= frame_rate::kConsole);
        static frame_rate::PaceBrake brake;
        const uint64_t wait = brake.WaitNs(SteadyNs(), period);
        if (wait)
        {
            queuePace.paceWaits++;
            queuePace.paceNs += wait;
            std::this_thread::sleep_for(std::chrono::nanoseconds(wait));
        }
        if (++queuePace.frames % 600) return;
        const uint64_t depthSum = g.inFlightSum.load(std::memory_order_relaxed);
        const uint64_t depthSamples = g.inFlightSamples.load(std::memory_order_relaxed);
        const uint64_t samples = depthSamples - queuePace.loggedDepthSamples;
        LOGI("queue pace: %llu frames, depth %.2f after submit, fence brake %llu waits "
             "%.2f ms a frame, period pace %llu waits %.2f ms a frame",
             (unsigned long long)queuePace.frames,
             samples ? double(depthSum - queuePace.loggedDepthSum) / double(samples) : 0.0,
             (unsigned long long)queuePace.brakeWaits,
             double(queuePace.brakeNs) / 600.0 / 1e6,
             (unsigned long long)queuePace.paceWaits,
             double(queuePace.paceNs) / 600.0 / 1e6);
        queuePace.loggedDepthSum = depthSum;
        queuePace.loggedDepthSamples = depthSamples;
        queuePace.brakeWaits = queuePace.brakeNs = 0;
        queuePace.paceWaits = queuePace.paceNs = 0;
    }

    // The frame's image is complete in `present`: submit it, move the frame
    // counters on, look at it if asked to, and hand it to the window.
    void FinishFrame(VkImage present)
    {
        // The frame is queued, not waited for: the window thread's blit is
        // submitted after it, on the presenter's own queue where the family
        // gave it one. Only a frame something reads back has to be
        // finished first.
        const FrameReadBacks plan = PlanReadBacks();
        if (plan.Any()) RecordReadBack(present);
        BrakeBeforeSubmit(plan.Any());
        if (!Submit(plan.Any())) { Skip("frame submission failed"); return; }
        g.frames++;
        FlipCrowdEvery();
        vk::textures::NewFrame();
        // The frame's length: how long since the last one was finished. The system's
        // performance hint (android::perf) is asked to keep it to that target, and the
        // telemetry CSV carries it; both want the same number, taken once.
        static auto lastFinished = std::chrono::steady_clock::now();
        const auto finishedAt = std::chrono::steady_clock::now();
        const uint64_t frameNanoseconds = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            finishedAt - lastFinished).count());
        lastFinished = finishedAt;
        g.lastFrameNanoseconds = frameNanoseconds;
#ifdef PES17_ANDROID
        android::perf::ReportFrameWork(int64_t(frameNanoseconds));
#endif

        // The title does not redraw the world every time it presents -- better than
        // half the frames of the training level are the interface over whatever the
        // last world pass left in EDRAM. The world pass is the only one drawn
        // multisampled (2x, 4x on the pass beside it; the interface is 1x) in both
        // executables, so a handful of multisampled draws says it happened. 200
        // draws into any target is the fallback for a device drawing at 1x.
        constexpr uint64_t kWorldDraws = 200;
        constexpr uint64_t kMultisampledDraws = 8;
        bool worldDrawn = false;
        for (auto& [key, target] : g.targets)
        {
            if (!target.depth && (target.colourDrawsThisFrame >= kWorldDraws ||
                                  (key.samples > 0 &&
                                   target.colourDrawsThisFrame >= kMultisampledDraws)))
                worldDrawn = true;
            target.colourDrawsThisFrame = 0;
        }
        // The panel's live scene settings land here, at the frame boundary.
        const bool liveChanged = ConsumeLiveSettings();
        // The scale moves after a frame that drew the world, so the next one draws it again into
        // the surfaces made at the new size rather than showing them empty. A
        // live change is the exception: the player's own move applies on this
        // frame whether or not the world was drawn, and whether or not any
        // rule is left steering.
        if (g.heatScale)
        {
            g.dynScale.SetThermal(g.thermalStatus.load(std::memory_order_relaxed));
            g.dynScale.Frame();
        }
        if (worldDrawn || liveChanged) ApplySceneScale(liveChanged);
        pacing::Note(pacing::kFrame, worldDrawn ? 1 : 0);
        // The CSV's per-frame half. The draws are the difference of the renderer's
        // running count: g_frameDraw is cleared at the start of the swap this ends,
        // so by now it no longer holds this frame's.
        static uint64_t lastTelemetryDraws = 0;
        const uint64_t drawsThisFrame = g.draws - lastTelemetryDraws;
        lastTelemetryDraws = g.draws;
        // The title's procedure state, not the draw-based world test: the latter
        // is false for a whole match on this title (54 draws a frame, MSAA off).
        const bool inMatch = match::Active().load(std::memory_order_relaxed);
        telemetry::Frame(frameNanoseconds, uint32_t(drawsThisFrame), inMatch);
        stutters::Finished(g.frames, inMatch);
        report::Frame(worldDrawn);
        NoteFrame(worldDrawn);
        SetCutsceneActive(!worldDrawn);
        if (worldDrawn)
        {
            const auto now = std::chrono::steady_clock::now();
            if (!g.worldStreak++) g.streakFrom = now;
            if (g.worldFrames)
            {
                g.lastWorldAt = now;
                g.worldFrames++;
            }
            else if (g.worldStreak == State::kPlayStreak)
            {
                g.firstWorldAt = g.streakFrom;
                g.lastWorldAt = now;
                g.worldFrames = State::kPlayStreak;
            }
        }
        else g.worldStreak = 0;
        EndFrameDraws(g.frames, worldDrawn);
        // A capture ends and begins between submissions as the GPU gets them,
        // and the window must not copy the frame out before it is submitted:
        // both come after the submission, on the recorder thread.
        const uint64_t frame = g.frames;
        vk::record::Host([=] { vk::capture::FrameBoundary(worldDrawn, frame); });
        g.presentSerial[g.presentIndex] = frame;
        g.presentIndex = (g.presentIndex + 1) % kPresentImages;
        ExamineFrame(worldDrawn, plan);
        const uint32_t width = g.presentWidth, height = g.presentHeight;
        // Before the frame reaches the window, which looks the ball up by the frame's serial.
        if (vk::framegen::WantsBall())
            vk::framegen::NoteBall(frame, g.frameBall.seen, g.frameBall.x, g.frameBall.y, g.frameBall.radius);
        g.frameBall = {};
        // The black-frame guard may have the frame before this one shown in its place; that image is
        // then not free for the renderer to draw over until this serial has been taken.
        VkImage shown = present;
        uint32_t shownIndex = 0;
        if (BlackGuardOn() && GuardReplacement(shown, shownIndex)) g.presentSerial[shownIndex] = frame;
        vk::record::Host([=] { vk::ShowImage(shown, width, height, frame); });
        PaceAfterSubmit();
    }
}

using namespace vk::renderer::detail;

namespace
{
    // Whether the GPU has finished the submission a bracket went out in: its
    // slot has moved on to a later one (BeginFrame waited for it first), or
    // the slot's fence says so.
    bool Finished(const State::PendingQuery& query)
    {
        // Still in the command buffer being recorded.
        if (query.serial > g.submissionSerial) return false;
        const State::Slot& slot = g.slots[query.slot];
        if (slot.serial != query.serial || !slot.inFlight) return true;
        // Queued, and not yet handed to the GPU by the recorder thread.
        return vk::record::Done(slot.queuedAt) &&
               vkGetFenceStatus(g.device, slot.fence) == VK_SUCCESS;
    }

    void Read(State::PendingQuery& query)
    {
        stutters::Timed timed(stutters::kQueryReads);
        uint64_t samples[kMaxGuestQueries]{};
        query.read = true;
        query.samples = 0;
        if (vkGetQueryPoolResults(g.device, g.guestQueries, query.first, query.count,
                                  sizeof(uint64_t) * query.count, samples, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS)
            return;
        for (uint32_t i = 0; i < query.count; i++) query.samples += samples[i];
        // The title compares the count with numbers of its own pixels.
        const double area = double(g.scale) * g.scale * query.scale * query.scale;
        query.samples = uint64_t(double(query.samples) / area + 0.5);
    }
}

using namespace vk::renderer::detail;

// The title's own occlusion query. Everything drawn between the two calls is
// counted, however many render passes and command buffers that takes.
void vk::renderer::BeginOcclusionQuery()
{
    if (!g.guestQueries) return;
    // Any query still open belongs to a bracket the title abandoned.
    EndPass();
    if (!BeginFrame()) return;
    if (g.guestQueryNext + kMaxGuestQueries > kGuestQueryRing) g.guestQueryNext = 0;
    const uint32_t first = g.guestQueryNext, last = first + kMaxGuestQueries;
    // A bracket still out on this stretch of the ring is counted now, before
    // the reset below reaches the GPU.
    for (State::PendingQuery& query : g.pendingQueries)
        if (!query.read && query.first < last && first < query.first + query.count)
        {
            // Not submitted yet: this recording holds it, and has to go first.
            if (query.serial > g.submissionSerial)
            {
                EndPass();
                if (!Submit(true) || !BeginFrame()) return;
            }
            State::Slot& slot = g.slots[query.slot];
            if (slot.serial == query.serial) WaitForSlot(slot, "an occlusion query's submission");
            Read(query);
        }
    const VkQueryPool pool = g.guestQueries;
    Record([=](VkCommandBuffer command) {
        vkCmdResetQueryPool(command, pool, first, kMaxGuestQueries);
    });
    g.guestQueryFirst = first;
    g.guestQueryCount = 0;
    g.guestCounting = true;
}

// Not submitted here: the count goes out with the rest of the frame and is
// handed over once the GPU has finished it, and the title polls the record
// until then. Submitting at every bracket ended the command buffer mid-frame
// -- the textures re-read, every binding made again in the next one -- for 8%
// of the consumer thread.
bool vk::renderer::EndOcclusionQuery(uint32_t tag, uint64_t& samples)
{
    samples = 0;
    if (!g.guestQueries || !g.guestCounting) return true;
    EndPass();
    g.guestCounting = false;
    const uint32_t counted = g.guestQueryCount;
    g.guestQueryCount = 0;
    if (!counted) return true;
    g.guestQueryNext = g.guestQueryFirst + counted;
    g.pendingQueries.push_back({ g.guestQueryFirst, counted, tag, g.slot, g.submissionSerial + 1,
                                 false, 0, g.currentScale });
    return false;
}

uint64_t vk::renderer::CompletedSubmission() { return CompletedSerial(); }

void vk::renderer::BeforeStreamWrite(uint32_t physical, uint32_t size)
{
    if (!g.device || !g.recording) return;
    if (!vk::textures::BoundInThisSegment(physical, size)) return;
    CloseSegment();
    g.streamWriteSegments++;
}

void vk::renderer::BeforeCompletion()
{
    g.completions++;
    if (!g.device || !g.recording || !g.segmentDraws) return;
    CloseSegment();
}

void vk::renderer::CollectOcclusionQueries(void (*deliver)(uint32_t tag, uint64_t samples))
{
    // In the order the title closed them; a later bracket is not handed over
    // before an earlier one.
    size_t done = 0;
    for (State::PendingQuery& query : g.pendingQueries)
    {
        if (!query.read && !Finished(query)) break;
        if (!query.read) Read(query);
        deliver(query.tag, query.samples);
        done++;
    }
    g.pendingQueries.erase(g.pendingQueries.begin(), g.pendingQueries.begin() + done);
}

#endif  // PES17_HAVE_VULKAN
