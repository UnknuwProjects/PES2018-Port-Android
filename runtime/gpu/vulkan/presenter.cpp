#include "presenter.h"
#include "../../diagnostics.h"
#include "../../env.h"
#include "../../frame_rate.h"
#include "../../log.h"
#include "../../crash.h"
#include "../../platform.h"
#include "../../console.h"
#include "../../stutters.h"
#include "../../signin.h"
#include "../../online/service.h"

#if !defined(PES17_HAVE_VULKAN) || (!defined(PES17_USE_SDL) && !defined(PES17_ANDROID))
// Without a loader or a window system there is nothing to present to; the rest
// of the runtime carries on headless.
bool     vk::Start()           { return false; }
void     vk::StopPresenting()  {}
void     vk::Stop()            {}
void     vk::ShowImage(void*, uint32_t, uint32_t, uint64_t) {}
void     vk::WaitUntilTaken(uint64_t) {}
uint64_t vk::GuestBlankPeriod() { return 0; }
bool     vk::Running()         { return false; }
uint64_t vk::PresentedFrames() { return 0; }
uint64_t vk::RealPresentedFrames() { return 0; }
void     vk::RequestGradeRepaint() {}
void     vk::SetPaused(bool) {}
std::string vk::PresenterReport() { return "presenter: none (headless build)\n"; }
#else

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <chrono>
#include <algorithm>
#include <utility>
#include <vector>

#include "capture.h"
#include "pipeline.h"
#include "display_pacing.h"
#include "present_fit.h"
#include "renderer.h"

#ifdef PES17_USE_SDL
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#endif
#ifdef PES17_ANDROID
#include <android/native_window.h>
#include "../../android/android.h"
// The surface extension's declarations. A build that loads Vulkan at run
// time has had this already (loader.h); one that links it has not.
#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR 1
#endif
#endif
#include <vulkan/vulkan.h>
#include "loader.h"
#include "util.h"
#include "upscaler.h"
#include "framegen.h"
#include "color_grade.h"

namespace
{
    constexpr uint32_t kWidth = 1280;
    constexpr uint32_t kHeight = 720;
    // Frames in flight: two, or three under the deep queue
    // (PES17_TESTING_DEEP_QUEUE, the Testing tab, off by default) -- the
    // array is made for the most and Presenter::framesInFlight says how
    // many of them this run cycles through. Frame generation keeps two
    // either way: its made/real pair already occupies the queue a blank
    // deep, and a third slot only lets the real frame sit longer.
    constexpr uint32_t kFramesInFlight = 2;
    constexpr uint32_t kMaxFramesInFlight = 3;

    struct Frame
    {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkSemaphore rendered = VK_NULL_HANDLE;
        VkFence inFlight = VK_NULL_HANDLE;
    };

    struct Presenter
    {
#ifdef PES17_USE_SDL
        SDL_Window* window = nullptr;
#endif
#ifdef PES17_ANDROID
        // The surface the activity owns. It goes away every time the player
        // leaves the game and comes back as a different one; `generation`
        // is how the loop notices.
        ANativeWindow* nativeWindow = nullptr;
        uint64_t generation = 0;
#endif
        VkInstance instance = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        uint32_t queueFamily = 0;
        // Queue 0 of the family, the renderer's: the presenter's blit
        // submits there too, so it stays ordered after the renderer's
        // writes to the image it copies. Only vkQueuePresentKHR moves
        // to presentQueue -- queue 1 where the family offers one,
        // queue 0 itself where it does not -- because a present
        // blocking in the FIFO swapchain was holding the renderer's
        // submit mutex for milliseconds a frame. The rendered
        // semaphore orders the blit before the present across queues.
        VkQueue renderQueue = VK_NULL_HANDLE;
        VkQueue presentQueue = VK_NULL_HANDLE;
        bool ownPresentQueue = false;
        // External synchronisation for presentQueue when it is the
        // presenter's own. When it is shared, the renderer's
        // vk::pipeline::QueueMutex() is the one that covers it.
        std::mutex presentQueueMutex;

        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkFormat swapchainFormat = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{ kWidth, kHeight };
        std::vector<VkImage> images;
        // The window changed size, or the swapchain said it no longer fits:
        // remade before the next frame. A window of no size -- minimised -- has
        // nothing to remake it for, and frames are skipped until it has one.
        bool remakeSwapchain = false;
        // The surface reports a rotation this renderer does not apply, and
        // the swapchain was made with identity on purpose (see below). Vulkan
        // answers every acquire and every present with SUBOPTIMAL for as long
        // as that is true, which is correct and permanent -- it must not be
        // read as "remake me".
        bool suboptimalIsExpected = false;
        bool fullscreen = false;
        uint64_t swapchainsMade = 0;

        VkCommandPool pool = VK_NULL_HANDLE;
        Frame frames[kMaxFramesInFlight]{};
        uint32_t framesInFlight = kFramesInFlight;   // of the array above, in use
        uint32_t frameIndex = 0;
        uint32_t swapchainMinImages = 0;   // what the last swapchain asked for

        // The sign-in screen (signin.h), laid over the frame while it is open:
        // its picture, the image it is copied to and the buffer it goes by.
        struct Overlay
        {
            signin::Image picture;
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory imageMemory = VK_NULL_HANDLE;
            VkBuffer staging = VK_NULL_HANDLE;
            VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
            void* mapped = nullptr;
            uint32_t width = 0, height = 0;
            uint64_t uploaded = 0;       // the picture's version the image holds
            bool everUploaded = false;
        } overlay;

        // A single black texel, stretched over the bars after the picture
        // lands (DrawPicture): the whole-image clear alone does not hold
        // the tile column just right of the picture on the Mali system
        // driver, which writes stale contents back over it.
        struct Black
        {
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkFormat format = VK_FORMAT_UNDEFINED;
            bool ready = false;          // clear submitted; in TRANSFER_SRC layout
            bool clearPending = false;   // clear recorded, not yet submitted
        } black;

        std::thread worker;
        std::atomic<bool> running{ false };
        std::atomic<bool> ready{ false };
        std::atomic<uint64_t> presented{ 0 };
        std::atomic<uint64_t> realPresented{ 0 };  // presents carrying the game's own frame
        // What each present showed, for PresenterReport: the frame through the upscaler, the frame
        // through the plain blit, a present with nothing to show, and frames let go unshown.
        std::atomic<uint64_t> upscaledPresents{ 0 }, blitPresents{ 0 }, emptyPresents{ 0 }, droppedFrames{ 0 };
        std::atomic<uint64_t> gradedPresents{ 0 };

        // The last picture shown, retained for a colour-grade repaint
        // while the match is paused (RequestGradeRepaint): the image
        // the grade sampled (the upscaler's output, or the renderer's
        // frame), its size, and where it landed in the window. Only
        // the presenter thread touches it; while paused its owner is
        // not drawing into it, and a repaint stands down the moment a
        // frame queues or the match resumes.
        struct Retained
        {
            VkImage image = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
            VkOffset3D from{}, to{};
        } retained;
        std::atomic<bool> paused{ false };
        std::atomic<bool> gradeRepaint{ false };
        // The queue, counted always (the deep queue's evidence, as in the
        // renderer): the presenter's vkQueueSubmit and its wait for its
        // queue's mutex (its own, or the shared one), Acquire split into
        // the frame slot's fence and the acquire itself blocking on the
        // display, how deep frameQueue
        // stood as each frame joined it, the deep queue's latency drops,
        // and how long WaitUntilTaken actually blocked the renderer.
        std::atomic<uint64_t> queueSubmitNs{ 0 }, queueSubmitCalls{ 0 };
        std::atomic<uint64_t> queueMutexWaitNs{ 0 }, queueMutexWaits{ 0 };
        std::atomic<uint64_t> acquireFenceNs{ 0 }, acquireBlockNs{ 0 }, acquires{ 0 };
        std::atomic<uint64_t> frameQueueSum{ 0 }, frameQueueSamples{ 0 };
        std::atomic<uint32_t> frameQueueMax{ 0 };
        std::atomic<uint64_t> deepDrops{ 0 };
        std::atomic<uint64_t> takenWaitNs{ 0 }, takenWaits{ 0 };

        // The frames the renderer has finished and the window has not shown
        // yet, oldest first. Each is shown once, in order: the window used to
        // show whichever frame was newest when the title asked for a present,
        // and a frame finishing about then was shown twice or never.
        struct Queued
        {
            VkImage image = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
            uint64_t serial = 0;
        };
        std::mutex lock;
        std::condition_variable wake, takenWake;
        std::deque<Queued> frameQueue;
        uint64_t taken = 0;                  // the last frame copied out or let go
        std::atomic<uint64_t> lastQueued{ 0 };

        // When each present reaches the screen (VK_KHR_present_wait), from a
        // thread of its own, which is what the guest's blank follows.
        bool presentWait = false;
        PFN_vkWaitForPresentKHR waitForPresent = nullptr;
        std::thread waiter;
        std::mutex waitLock;
        std::condition_variable waitWake;
        std::deque<uint64_t> waiting;        // present ids not yet seen on screen
        // Held shared while waiting on the swapchain, exclusive to replace it.
        std::shared_mutex swapchainLife;

        // The display's clock, as the presents reaching it measure it.
        double nominalNs = 0;                // from the display mode; 0 = not followed
        double periodNs = 0;
        int64_t lastShownNs = -1;
        uint64_t lastShownId = 0;
        bool exactRate = false;              // the display mode gave its rate exactly
        double buffered = 1.0;               // frames queued behind the one on screen
        uint64_t shownOnTime = 0, stretched = 0;
        uint64_t behindCount[4]{};           // 0, 1, 2, 3+ frames behind at each
        std::atomic<uint64_t> guestPeriodNs{ 0 };
        std::atomic<int64_t> guestPeriodAt{ 0 };

        // Display pacing (display_pacing.h): the last present to reach the
        // screen and the period measured with it, published by the waiter
        // for the presenter's phase lock. No anchor -- no present wait, a
        // fresh swapchain, a static picture -- and presents go out exactly
        // as they did before the switch existed.
        std::atomic<int64_t> shownAnchorNs{ 0 };
        std::atomic<int64_t> shownPeriodNs{ 0 };
        vk::displaypacing::Scheduler pacing;
        std::atomic<uint64_t> pacingPlanned{ 0 }, pacingWaits{ 0 }, pacingWaitedNs{ 0 };
        std::atomic<uint64_t> pacingMaxWaitNs{ 0 };
        // Whether the device offers the display-timing extensions. Read at
        // boot and logged, not enabled: the phase lock above needs nothing
        // the present wait does not already measure, and a desired-present
        // time with the wrong clock behind it holds frames instead of
        // pacing them. The log says whether a later step could use them.
        bool googleDisplayTiming = false;
        bool extPresentTiming = false;
    };

    Presenter g;

    // The mutex that externally synchronises the presenter's queue: its
    // own where the family gave it queue 1, so a present blocking in
    // the FIFO swapchain holds nothing the renderer submits under; the
    // renderer's queue mutex where the two share queue 0.
    std::mutex& PresentQueueMutex()
    {
        return g.ownPresentQueue ? g.presentQueueMutex
                                 : vk::pipeline::QueueMutex();
    }

    // The Testing tab's display pacing switch, always stated by the app as
    // PES17_TESTING_DISPLAY_PACING=0|1. Unset is on, as on a desktop run:
    // on with no present wait, no fresh anchor or a limit that does not
    // divide the refresh is exactly the pacing the port already had, so
    // the switch does not wait for an opt-in to be safe.
    bool DisplayPacingOn()
    {
        // Live: the panel switch lands on the next present. Unset is on.
        static env::LiveValue& value = env::Live("PES17_TESTING_DISPLAY_PACING");
        return value.state.load(std::memory_order_relaxed) != 1;
    }

    // The deep queue (PES17_TESTING_DEEP_QUEUE, the Testing tab, off by
    // default). The renderer reads the same switch for its submission
    // slots; here it is the frames in flight, the swapchain's minimum
    // images and the latency drop in DrawOneFrame.
    bool DeepQueueOn()
    {
        static const bool on = env::Flag("PES17_TESTING_DEEP_QUEUE");
        return on;
    }

    // How many frames in flight this run cycles: three deep, two plain,
    // and two deep with frame generation asked for (see kMaxFramesInFlight).
    // Asked-for rather than Wanted(limit, period): the frames are made
    // before the display's period is known, and standing down when frame
    // generation turns out not to run costs only the third slot.
    uint32_t FramesInFlightWanted()
    {
        // Two even deep: on the Mali-G68 a third presenter frame filled
        // the FIFO swapchain, vkQueuePresentKHR blocked under the queue
        // mutex, and the renderer's submit waited 10-20 ms for it (menu
        // 60 -> 47 fps, beta-03299fe log). The deep queue's depth lives
        // in the renderer's submission slots, not here.
        return kFramesInFlight;
    }

    uint64_t NsSince(std::chrono::steady_clock::time_point from)
    {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - from).count());
    }

    bool Check(VkResult r, const char* what)
    {
        if (r == VK_SUCCESS) return true;
        LOGW("vulkan: %s failed (%d)", what, int(r));
        return false;
    }

    // Under VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation, what the layer
    // reports goes into this log. Left to itself it prints to stdout, which
    // is block-buffered into a file and never flushed at this runtime's exit:
    // a run with a hundred errors read as a clean one.
    std::atomic<uint64_t> g_validationMessages{ 0 };
    VkDebugUtilsMessengerEXT g_messenger = VK_NULL_HANDLE;

    VKAPI_ATTR VkBool32 VKAPI_CALL Validation(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                              VkDebugUtilsMessageTypeFlagsEXT,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data,
                                              void*)
    {
        const uint64_t n = g_validationMessages.fetch_add(1, std::memory_order_relaxed);
        if (n < 500)
            LOGW("validation %s: %s",
                 severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning",
                 data && data->pMessage ? data->pMessage : "?");
        return VK_FALSE;
    }

    bool Validating()
    {
        const char* layers = std::getenv("VK_INSTANCE_LAYERS");
        return layers && std::strstr(layers, "validation");
    }

    // Whether the installed loader/driver offers an instance-level extension
    // (VK_KHR_get_physical_device_properties2, VK_KHR_maintenance1 ...).
    bool InstanceHasExtension(const char* name)
    {
        uint32_t count = 0;
        if (vkEnumerateInstanceExtensionProperties(name, &count, nullptr) != VK_SUCCESS || !count)
            return false;
        std::vector<VkExtensionProperties> offered(count);
        if (vkEnumerateInstanceExtensionProperties(name, &count, offered.data()) != VK_SUCCESS)
            return false;
        for (const auto& e : offered)
            if (std::strcmp(e.extensionName, name) == 0) return true;
        return false;
    }

    bool CreateInstance()
    {
        std::vector<const char*> extensions;
#ifdef PES17_ANDROID
        // Android has one window system and it is always there.
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
        extensions.push_back("VK_KHR_android_surface");
#else
        uint32_t extensionCount = 0;
        const char* const* sdlExtensions = SDL_Vulkan_GetInstanceExtensions(&extensionCount);
        if (!sdlExtensions) { LOGW("vulkan: SDL has no instance extensions (%s)", SDL_GetError()); return false; }
        extensions.assign(sdlExtensions, sdlExtensions + extensionCount);
#endif

        VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = "pes17recomp";
        // 1.0 is the floor: negative viewport heights (VK_KHR_maintenance1
        // before that) are an extension too, and 1.0 is the version the APK
        // advertises on its Play-store device filter. Everything newer is
        // optional and asked for by extension or checked at device time.
        // The highest the loader will admit to, capped at 1.3. It matters:
        // dynamic rendering and extended dynamic state are core there, and
        // a driver that has them in core rather than as extensions can only
        // be asked for them by an application that says it targets 1.3.
        app.apiVersion = VK_API_VERSION_1_0;
#if defined(PES17_VULKAN_DYNAMIC)
        if (vkEnumerateInstanceVersion)
#endif
        {
            uint32_t available = 0;
            if (vkEnumerateInstanceVersion(&available) == VK_SUCCESS)
            {
                if (available >= VK_API_VERSION_1_3)
                    app.apiVersion = VK_API_VERSION_1_3;
                else if (available >= VK_API_VERSION_1_1)
                    app.apiVersion = VK_API_VERSION_1_1;
            }
        }

        // The loader would name these itself on Android; everywhere else they
        // come from SDL's list. A 1.0 instance has to name what 1.1 and 1.2
        // make core, because the runtime asks for maintenance1's negative
        // viewport and for `vkGetPhysicalDeviceProperties2` / `...Features2`
        // (properties2's pNext chain, the depth resolve and driver
        // properties read here and in pipeline.cpp) and those are pre-1.1
        // extensions behind both.
        if (app.apiVersion < VK_API_VERSION_1_1)
        {
            if (vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties") &&
                InstanceHasExtension(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
                extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
            if (InstanceHasExtension(VK_KHR_MAINTENANCE1_EXTENSION_NAME))
                extensions.push_back(VK_KHR_MAINTENANCE1_EXTENSION_NAME);
        }

        VkDebugUtilsMessengerCreateInfoEXT messenger{
            VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
        messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        messenger.pfnUserCallback = Validation;
        const bool validating = Validating();
        if (validating) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

        VkInstanceCreateInfo info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        info.pNext = validating ? &messenger : nullptr;   // instance creation's own messages
        info.pApplicationInfo = &app;
        info.enabledExtensionCount = uint32_t(extensions.size());
        info.ppEnabledExtensionNames = extensions.data();
        if (!Check(vkCreateInstance(&info, nullptr, &g.instance), "vkCreateInstance")) return false;
#if defined(PES17_VULKAN_DYNAMIC)
        // Everything past this point is called through the driver's own
        // entry points rather than a link-time symbol (loader.h).
        vk::loader::LoadInstance(g.instance);
#endif
        if (validating)
        {
            auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(g.instance, "vkCreateDebugUtilsMessengerEXT"));
            if (!create || create(g.instance, &messenger, nullptr, &g_messenger) != VK_SUCCESS)
                LOGW("vulkan: validation asked for, but its messages cannot be caught");
            else
                LOGI("vulkan: validation messages go to this log");
        }
        return true;
    }

    bool PickDevice()
    {
        uint32_t count = 0;
        vkEnumeratePhysicalDevices(g.instance, &count, nullptr);
        if (!count) { LOGW("vulkan: no physical devices"); return false; }
        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(g.instance, &count, devices.data());

        // Prefer a discrete device, but take whatever can present.
        VkPhysicalDevice fallback = VK_NULL_HANDLE;
        uint32_t fallbackFamily = 0;
        for (VkPhysicalDevice candidate : devices)
        {
            uint32_t families = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
            std::vector<VkQueueFamilyProperties> properties(families);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, properties.data());

            for (uint32_t i = 0; i < families; i++)
            {
                if (!(properties[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                VkBool32 canPresent = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, g.surface, &canPresent);
                if (!canPresent) continue;

                VkPhysicalDeviceProperties info{};
                vkGetPhysicalDeviceProperties(candidate, &info);
                if (info.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
                {
                    g.physical = candidate; g.queueFamily = i;
                    LOGI("vulkan: %s", info.deviceName);
                    return true;
                }
                if (!fallback) { fallback = candidate; fallbackFamily = i; }
                break;
            }
        }
        if (!fallback) { LOGW("vulkan: no device can present to the window"); return false; }
        g.physical = fallback; g.queueFamily = fallbackFamily;
        VkPhysicalDeviceProperties info{};
        vkGetPhysicalDeviceProperties(g.physical, &info);
        LOGI("vulkan: %s", info.deviceName);
        return true;
    }

    // The renderer draws on this device when there is a window, so it is made
    // the way pipeline.cpp makes its own, with the swapchain beside.
    bool CreateDevice()
    {
        g.googleDisplayTiming =
            vk::pipeline::DeviceHasExtension(g.physical, "VK_GOOGLE_display_timing");
        g.extPresentTiming =
            vk::pipeline::DeviceHasExtension(g.physical, "VK_EXT_present_timing");
        std::vector<const char*> extensions{ VK_KHR_SWAPCHAIN_EXTENSION_NAME };
        // Present ids and waiting on them say when a frame reached the
        // screen, which is the display's clock.
        VkPhysicalDevicePresentIdFeaturesKHR presentId{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
        VkPhysicalDevicePresentWaitFeaturesKHR presentWait{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
        void* features = nullptr;
        // PanVK offers present-wait but its wait crashes the process on
        // the first frames (Infinix X6873 form log, SIGBUS in the present
        // wait thread, twice in a row; the system driver there offers no
        // present-wait and runs). Presents go out as before without it.
        const bool panvk =
#ifdef PES17_ANDROID
            android::driver::Description().find("panfrost") !=
            std::string::npos;
#else
            false;
#endif
        if (panvk)
            LOGW("vulkan: present-wait left off on the PanVK driver");
        if (!panvk &&
            vk::pipeline::DeviceHasExtension(g.physical, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
            vk::pipeline::DeviceHasExtension(g.physical, VK_KHR_PRESENT_WAIT_EXTENSION_NAME))
        {
            presentId.pNext = &presentWait;
            VkPhysicalDeviceFeatures2 query{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            query.pNext = &presentId;
            vkGetPhysicalDeviceFeatures2(g.physical, &query);
            if (presentId.presentId && presentWait.presentWait)
            {
                extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                presentWait.pNext = nullptr;
                features = &presentId;
                g.presentWait = true;
            }
        }
        void* device = nullptr;
        void* queue = nullptr;
        void* presentQueue = nullptr;
        bool ownPresentQueue = false;
        if (!vk::pipeline::CreateDevice(g.physical, g.queueFamily, extensions.data(),
                                        uint32_t(extensions.size()), &device, &queue, features,
                                        &presentQueue, &ownPresentQueue))
            return false;
        g.device = static_cast<VkDevice>(device);
        g.renderQueue = static_cast<VkQueue>(queue);
        g.presentQueue = static_cast<VkQueue>(presentQueue);
        g.ownPresentQueue = ownPresentQueue;
        if (g.presentWait)
        {
            g.waitForPresent = reinterpret_cast<PFN_vkWaitForPresentKHR>(
                vkGetDeviceProcAddr(g.device, "vkWaitForPresentKHR"));
            g.presentWait = g.waitForPresent != nullptr;
        }
        if (!g.presentWait)
            LOGW("vulkan: the device cannot say when a present reaches the screen"
                 " (VK_KHR_present_wait); the guest's blank keeps its own 60 Hz clock");
        return true;
    }

    bool CreateSwapchain()
    {
        VkSurfaceCapabilitiesKHR caps{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.physical, g.surface, &caps);
        // The surface says what size it is, except where the window system
        // leaves it to the application (both dimensions at the maximum), and
        // then the window's own size in pixels is the answer, held within
        // what the surface allows.
        if (caps.currentExtent.width != UINT32_MAX) g.extent = caps.currentExtent;
        else
        {
            int width = 0, height = 0;
#ifdef PES17_ANDROID
            if (g.nativeWindow)
            {
                width = ANativeWindow_getWidth(g.nativeWindow);
                height = ANativeWindow_getHeight(g.nativeWindow);
            }
#else
            SDL_GetWindowSizeInPixels(g.window, &width, &height);
#endif
            g.extent.width = std::clamp(uint32_t(std::max(width, 0)),
                                        caps.minImageExtent.width, caps.maxImageExtent.width);
            g.extent.height = std::clamp(uint32_t(std::max(height, 0)),
                                         caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        if (!g.extent.width || !g.extent.height) return false;   // minimised: nothing to make

        uint32_t formatCount = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(g.physical, g.surface, &formatCount, nullptr);
        if (!formatCount) return false;
        std::vector<VkSurfaceFormatKHR> formats(formatCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(g.physical, g.surface, &formatCount, formats.data());
        VkSurfaceFormatKHR chosen = formats[0];
        for (const auto& f : formats)
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM) { chosen = f; break; }
        g.swapchainFormat = chosen.format;

        VkSwapchainCreateInfoKHR info{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
        info.surface = g.surface;
        // Two images: a third filled the FIFO and blocked present under
        // the queue mutex (see FramesInFlightWanted).
        const uint32_t wantedImages = 2u;
        info.minImageCount = std::max(caps.minImageCount, wantedImages);
        if (caps.maxImageCount)
            info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
        g.swapchainMinImages = info.minImageCount;
        {
            // Once, at the first swapchain: the switch, the depth asked
            // for against the depth this run gets, and why they differ.
            static bool told = false;
            if (!std::exchange(told, true))
                LOGI("deep queue (Testing) %s (PES17_TESTING_DEEP_QUEUE=%d): presenter "
                     "frames in flight requested %u, actual %u%s; swapchain min images "
                     "%u (surface allows %u..%u)",
                     DeepQueueOn() ? "on" : "off", DeepQueueOn() ? 1 : 0,
                     DeepQueueOn() ? kMaxFramesInFlight : kFramesInFlight,
                     FramesInFlightWanted(),
                     DeepQueueOn()
                         ? " (presenter stays at two; depth is in the "
                           "renderer's submission slots)"
                         : "",
                     info.minImageCount, caps.minImageCount, caps.maxImageCount);
        }
        info.imageFormat = chosen.format;
        info.imageColorSpace = chosen.colorSpace;
        info.imageExtent = g.extent;
        info.imageArrayLayers = 1;
        // The renderer's frame is blitted in, so a transfer destination.
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        // How the frame sits on the panel.
        //
        // A phone's panel is wired portrait, so a landscape window reports
        // currentTransform as ROTATE_90. Passing that back says "my frame is
        // already turned to match" -- and this renderer's is not, it draws
        // the console's landscape frame square on. The result is a picture
        // lying on its side, which is what the first run on a phone showed.
        //
        // Identity instead, where the surface allows it: the compositor then
        // turns the frame, which it is going to be doing for the system bars
        // anyway. It costs a pass the pre-rotated path would not, and the
        // alternative is rotating every frame in the blit below -- worth
        // doing one day, not worth an upside-down menu today.
        info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                                ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                : caps.currentTransform;
        g.suboptimalIsExpected = info.preTransform != caps.currentTransform;
        // Once. This is remade on every rotation and every resize, and a line
        // a frame is its own performance problem.
        static bool toldAboutTheTransform = false;
        if (g.suboptimalIsExpected && !std::exchange(toldAboutTheTransform, true))
            LOGI("vulkan: the panel is mounted %s; the compositor turns the frame",
                 caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR  ? "a quarter turn"
                 : caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? "upside down"
                 : caps.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? "three quarters round"
                                                                                    : "at some angle");
        else if (caps.currentTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
            LOGW("vulkan: the surface will not take an identity transform; the picture may be"
                 " rotated");
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;      // always supported
        info.clipped = VK_TRUE;
        // The one being replaced, if any, so the driver can carry over what it
        // can; it is destroyed once the new one exists.
        VkSwapchainKHR old = g.swapchain;
        info.oldSwapchain = old;

        VkSwapchainKHR made = VK_NULL_HANDLE;
        const bool ok = Check(vkCreateSwapchainKHR(g.device, &info, nullptr, &made),
                              "vkCreateSwapchainKHR");
        {
            // Nothing waits on a present of the old one once it is gone.
            std::unique_lock life(g.swapchainLife);
            if (old) vkDestroySwapchainKHR(g.device, old, nullptr);
            g.swapchain = ok ? made : VK_NULL_HANDLE;
            std::lock_guard waiting(g.waitLock);
            g.waiting.clear();
            g.lastShownNs = -1;
            g.shownAnchorNs.store(0, std::memory_order_relaxed);
        }
        if (!ok) return false;
        g.swapchainsMade++;

        uint32_t imageCount = 0;
        vkGetSwapchainImagesKHR(g.device, g.swapchain, &imageCount, nullptr);
        g.images.resize(imageCount);
        vkGetSwapchainImagesKHR(g.device, g.swapchain, &imageCount, g.images.data());
        LOGI("vulkan: swapchain %ux%u, %u images (min %u asked)", g.extent.width,
             g.extent.height, imageCount, g.swapchainMinImages);
        return true;
    }

    bool CreateFrames()
    {
        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = g.queueFamily;
        if (!Check(vkCreateCommandPool(g.device, &poolInfo, nullptr, &g.pool), "vkCreateCommandPool"))
            return false;

        g.framesInFlight = FramesInFlightWanted();
        for (uint32_t i = 0; i < g.framesInFlight; i++)
        {
            Frame& frame = g.frames[i];
            VkCommandBufferAllocateInfo allocate{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocate.commandPool = g.pool;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            if (!Check(vkAllocateCommandBuffers(g.device, &allocate, &frame.commands), "vkAllocateCommandBuffers"))
                return false;

            VkSemaphoreCreateInfo semaphore{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            VkFenceCreateInfo fence{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            if (!Check(vkCreateSemaphore(g.device, &semaphore, nullptr, &frame.acquired), "vkCreateSemaphore") ||
                !Check(vkCreateSemaphore(g.device, &semaphore, nullptr, &frame.rendered), "vkCreateSemaphore") ||
                !Check(vkCreateFence(g.device, &fence, nullptr, &frame.inFlight), "vkCreateFence"))
                return false;
        }
        return true;
    }

    // Only the presenter's own command buffers touch the swapchain images, so
    // waiting for its fences is enough to replace it; the renderer's queue
    // work carries on. A window without a size keeps the old swapchain, which
    // stays unusable, and every frame until it has one is skipped.
    void RemakeSwapchain()
    {
        VkFence fences[kMaxFramesInFlight];
        for (uint32_t i = 0; i < g.framesInFlight; i++) fences[i] = g.frames[i].inFlight;
        vk::pipeline::Failed(vkWaitForFences(g.device, g.framesInFlight, fences, VK_TRUE, UINT64_MAX),
                             "the presenter's fences before a resize");
        if (CreateSwapchain()) g.remakeSwapchain = false;
    }

    // Where the frame lands in a window of another shape: as large as fits
    // at the frame's own proportions, centred, the rest black. Nothing is
    // squashed, and the window can be any shape at all. Under PES17_ASPECT the
    // title's cameras were made for that shape (main.cpp's Widen), so the frame
    // is shown at it rather than at its own 16:9, wider or narrower alike.
    // Under PES17_FILL_SCREEN the frame is stretched over the whole window
    // instead, at the price of its proportions. The arithmetic is
    // present_fit.h's, where the checks can reach it.
    void Letterbox(uint32_t frameWidth, uint32_t frameHeight, VkOffset3D& from, VkOffset3D& to)
    {
        // The camera aspect is patched into the guest at boot, so it
        // stays a boot value; fill is only where the frame lands, so
        // the panel switch for it is live.
        static const double aspect = env::Real("PES17_ASPECT");
        static env::LiveValue& fillValue = env::Live("PES17_FILL_SCREEN");
        const bool fill = env::LiveFlag(fillValue);
        const vk::presentfit::Rect rect = vk::presentfit::Fit(frameWidth, frameHeight,
                                                              g.extent.width, g.extent.height, aspect, fill);
        from = { rect.x0, rect.y0, 0 };
        to = { rect.x1, rect.y1, 1 };
    }

    void Waiter();

    // The guest's blank follows the display when the display runs at the
    // console's 60 Hz and the device can say when a present reaches it.
    // Above a 60 limit (or unlimited) it runs at the chosen rate capped
    // by the display's refresh instead (GuestBlankPeriod).
    void FollowTheDisplay()
    {
        double hz = 0;
#ifdef PES17_ANDROID
        // Display.getRefreshRate, as the app reported it. A phone that can
        // run at 90 or 120 is asked for 60 by the app where it can, because
        // the console's frame is a 60 Hz frame and a display at 90 shows
        // every other one twice.
        hz = android::RefreshHz();
        g.exactRate = false;
#else
        if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g.window)))
        {
            // The mode's exact rate, from its pixel clock and totals, when
            // the window system gives it; otherwise measured (SawDisplayed).
            g.exactRate = mode->refresh_rate_denominator != 0;
            hz = g.exactRate ? double(mode->refresh_rate_numerator) / mode->refresh_rate_denominator
                             : double(mode->refresh_rate);
        }
#endif
        g.periodNs = 1e9 / (hz > 0 ? hz : 60.0);
        g.shownPeriodNs.store(int64_t(g.periodNs), std::memory_order_relaxed);
        {
            // One line that says what the switch will do this run, so a
            // single device test settles it: the mechanism or why there is
            // none, the refresh it locks to, the spacing the limit makes,
            // how frame generation rides it, and whether the timing
            // extensions a later step could use are even offered.
            const bool pacing = DisplayPacingOn();
            const uint32_t limit = frame_rate::Limit();
            const uint32_t blanks =
                vk::displaypacing::BlanksPerFrame(limit, int64_t(g.periodNs));
            char spacing[64] = "";
            if (blanks)
                std::snprintf(spacing, sizeof spacing, ", a present every %u blank%s",
                              blanks, blanks == 1 ? "" : "s");
            LOGI("display pacing: switch %s (PES17_TESTING_DISPLAY_PACING=%d), %s, "
                 "display %.3f Hz (%.3f ms), fps limit %u%s, frame generation %s, "
                 "VK_GOOGLE_display_timing %s, VK_EXT_present_timing %s",
                 pacing ? "on" : "off", pacing ? 1 : 0,
                 !pacing ? "presents as before"
                 : !g.presentWait ? "unavailable without VK_KHR_present_wait, presents as before"
                 : !blanks ? "standing by, the limit does not divide the refresh, presents as before"
                           : "present-wait phase lock",
                 hz > 0 ? hz : 60.0, g.periodNs / 1e6, limit, spacing,
                 vk::framegen::Wanted(limit, g.periodNs)
                     ? "on, the pair is planned once and the made frame takes the other blank"
                     : "off",
                 g.googleDisplayTiming ? "offered, not enabled" : "absent",
                 g.extPresentTiming ? "offered, not enabled" : "absent");
            // The lite rule, stated either way like the pacing switch: it only
            // acts while frame generation runs, and the report counts the
            // pairs it stood down.
            LOGI("frame generation lite (Testing) %s (PES17_TESTING_FRAMEGEN_LITE=%d)%s",
                 vk::framegen::Lite() ? "on" : "off", vk::framegen::Lite() ? 1 : 0,
                 vk::framegen::Lite() && !vk::framegen::Wanted(limit, g.periodNs)
                     ? " (frame generation itself is off this run, so it does nothing)" : "");
        }
        if (!g.presentWait) return;
        if (hz >= 59.0 && hz <= 61.0)
        {
            g.nominalNs = g.periodNs;
            LOGI("vulkan: the display runs at %.4f Hz; the guest's blank follows it", hz);
        }
        else
            LOGI("vulkan: the display runs at %.3f Hz; the guest's blank follows it only "
                 "above a 60 fps limit, and keeps its own 60 Hz clock at or under it", hz);
        g.waiter = std::thread(Waiter);
    }

    // How much longer the guest's blank may be than the display's while
    // latency drains: 0.5%, a frame in about three seconds, and nobody sees it.
    constexpr double kNudge = 0.005;

    int64_t Nanoseconds()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // Frame `id` reached the screen at `at` (under waitLock). A frame held on
    // screen longer than a blank is a stutter; the guest's blank is set to the
    // display's, a touch longer while more than one frame waits behind the
    // one on screen, so latency a stall built up drains away unseen. It is
    // never set shorter: a frame late once leaves one frame in hand from then
    // on, which is double buffering, and when the renderer cannot keep up,
    // hurrying the title only gives it more to fall behind on.
    //
    // The display's period comes from its mode where the mode says it
    // exactly. Measured from these completions it read 17.1 ms against the
    // panel's 16.67 in a run where frames were often late -- late completions
    // pull an average up -- and the guest's blank followed it down to 58.5 Hz.
    // On the console the blank the title counts is the display's own; a
    // timer of ours beside it drifts, and every so often a frame is shown
    // twice or waits a frame longer.
    void SawDisplayed(uint64_t id, int64_t at)
    {
        const uint64_t queued = g.lastQueued.load(std::memory_order_relaxed);
        // Off the blank nothing waits its turn behind the frame on screen:
        // the frames after it are let go for the newest (DrawOneFrame).
        const double behind = frame_rate::Console() && queued > id ? double(queued - id) : 0.0;
        if (g.lastShownNs >= 0 && id > g.lastShownId)
        {
            const double gap = double(at - g.lastShownNs);
            const uint64_t frames = id - g.lastShownId;
            const long blanks = std::lround(gap / g.periodNs);
            // Only a gap no longer than the period can be trusted to measure it.
            if (!g.exactRate && frames == 1 && gap <= g.periodNs * 1.02 && gap > g.periodNs * 0.9)
                g.periodNs += (gap - g.periodNs) / 256.0;
            if (blanks > long(frames))
                stutters::Displayed(id, uint32_t(blanks - long(frames)), gap / 1e6);
        }
        g.lastShownNs = at;
        g.lastShownId = id;
        g.shownAnchorNs.store(at, std::memory_order_relaxed);
        g.shownPeriodNs.store(int64_t(g.periodNs), std::memory_order_relaxed);
        g.buffered += (behind - g.buffered) / 16.0;
        g.behindCount[std::min<uint64_t>(uint64_t(behind), 3)]++;
        const double stretch = g.nominalNs && g.buffered > 1.5 ? kNudge : 0.0;
        (stretch > 0 ? g.stretched : g.shownOnTime)++;
        g.guestPeriodNs.store(uint64_t(g.periodNs * (1.0 + stretch)), std::memory_order_relaxed);
        g.guestPeriodAt.store(at, std::memory_order_relaxed);
    }

    // Waits on each present in turn until it is on the screen. Its own thread,
    // as DXVK does it: the window thread cannot wait on the display without
    // falling behind the frames it has to show.
    void Waiter()
    {
        crash::RegisterThread("vulkan present wait");
        while (g.running.load(std::memory_order_relaxed))
        {
            uint64_t id = 0;
            {
                std::unique_lock lock(g.waitLock);
                g.waitWake.wait_for(lock, std::chrono::milliseconds(50),
                                    [] { return !g.waiting.empty() || !g.running; });
                if (g.waiting.empty()) continue;
                id = g.waiting.front();
            }
            VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
            {
                std::shared_lock life(g.swapchainLife);
                if (g.swapchain)
                    r = g.waitForPresent(g.device, g.swapchain, id, 20'000'000);   // 20 ms
            }
            if (r == VK_TIMEOUT) continue;   // still waiting; lets a resize in
            const int64_t at = Nanoseconds();
            std::lock_guard lock(g.waitLock);
            // A resize cleared the list, and this id went with the old swapchain.
            if (g.waiting.empty() || g.waiting.front() != id) continue;
            g.waiting.pop_front();
            if (r == VK_SUCCESS) SawDisplayed(id, at);
            else
            {
                g.lastShownNs = -1;
                g.shownAnchorNs.store(0, std::memory_order_relaxed);
            }
        }
    }

    // The frames queued up to now are let go without being shown: there is
    // no swapchain to show them in (a minimised window), and the renderer must
    // not wait on a window that cannot take them.
    void LetGo()
    {
        std::lock_guard lock(g.lock);
        if (g.frameQueue.empty()) return;
        g.taken = std::max(g.taken, g.frameQueue.back().serial);
        g.frameQueue.clear();
        g.takenWake.notify_all();
    }

    // Shows the oldest queued frame, or with `idle` the window's own colour
    // before the renderer has finished any.
    void DestroyOverlay()
    {
        auto& o = g.overlay;
        if (o.image) vkDestroyImage(g.device, o.image, nullptr);
        if (o.imageMemory) vkFreeMemory(g.device, o.imageMemory, nullptr);
        if (o.staging) vkDestroyBuffer(g.device, o.staging, nullptr);
        if (o.stagingMemory) vkFreeMemory(g.device, o.stagingMemory, nullptr);
        o.image = VK_NULL_HANDLE; o.imageMemory = VK_NULL_HANDLE;
        o.staging = VK_NULL_HANDLE; o.stagingMemory = VK_NULL_HANDLE;
        o.mapped = nullptr; o.width = o.height = 0; o.everUploaded = false;
    }

    bool CreateOverlay(uint32_t width, uint32_t height)
    {
        auto& o = g.overlay;
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(g.physical, &memory);

        VkImageCreateInfo image{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_B8G8R8A8_UNORM;
        image.extent = { width, height, 1 };
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!Check(vkCreateImage(g.device, &image, nullptr, &o.image), "the sign-in screen's image")) return false;
        VkMemoryRequirements needs{};
        vkGetImageMemoryRequirements(g.device, o.image, &needs);
        VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = vk::util::FindMemory(memory, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX ||
            !Check(vkAllocateMemory(g.device, &allocate, nullptr, &o.imageMemory), "the sign-in screen's memory") ||
            !Check(vkBindImageMemory(g.device, o.image, o.imageMemory, 0), "the sign-in screen's memory"))
            return false;

        VkBufferCreateInfo buffer{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        buffer.size = VkDeviceSize(width) * height * 4;
        buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (!Check(vkCreateBuffer(g.device, &buffer, nullptr, &o.staging), "the sign-in screen's buffer")) return false;
        vkGetBufferMemoryRequirements(g.device, o.staging, &needs);
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = vk::util::FindMemory(memory, needs.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX ||
            !Check(vkAllocateMemory(g.device, &allocate, nullptr, &o.stagingMemory), "the sign-in screen's buffer") ||
            !Check(vkBindBufferMemory(g.device, o.staging, o.stagingMemory, 0), "the sign-in screen's buffer") ||
            !Check(vkMapMemory(g.device, o.stagingMemory, 0, VK_WHOLE_SIZE, 0, &o.mapped), "the sign-in screen's buffer"))
            return false;
        o.width = width;
        o.height = height;
        return true;
    }

    // The sign-in screen over the middle of the swapchain image, which is in
    // TRANSFER_DST layout. It is opaque, so a copy does it.
    void DrawOverlay(const Frame& frame, VkImage target)
    {
        auto& o = g.overlay;
        if (!signin::Picture(g.extent.height, o.picture)) return;
        const uint32_t width = o.picture.width, height = o.picture.height;
        if (width > g.extent.width || height > g.extent.height) return;

        const bool resized = width != o.width || height != o.height;
        if (resized || o.uploaded != o.picture.version || !o.everUploaded)
        {
            // The other frames' commands may still be reading the image and
            // the buffer; this happens at a press of a button, not per frame.
            for (uint32_t i = 0; i < g.framesInFlight; i++)
                if (&g.frames[i] != &frame)
                    vkWaitForFences(g.device, 1, &g.frames[i].inFlight, VK_TRUE, UINT64_MAX);
            if (resized)
            {
                DestroyOverlay();
                if (!CreateOverlay(width, height)) { DestroyOverlay(); return; }
            }
            std::memcpy(o.mapped, o.picture.pixels.data(), o.picture.pixels.size());
            vk::util::Barrier(frame.commands, o.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              0, VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            copy.imageExtent = { width, height, 1 };
            vkCmdCopyBufferToImage(frame.commands, o.staging, o.image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            vk::util::Barrier(frame.commands, o.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            o.uploaded = o.picture.version;
            o.everUploaded = true;
        }

        // The frame's blit wrote where this one writes.
        vk::util::Barrier(frame.commands, target, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageBlit blit{};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.srcOffsets[1] = { int32_t(width), int32_t(height), 1 };
        blit.dstSubresource = blit.srcSubresource;
        const int32_t left = int32_t(g.extent.width - width) / 2, top = int32_t(g.extent.height - height) / 2;
        blit.dstOffsets[0] = { left, top, 0 };
        blit.dstOffsets[1] = { left + int32_t(width), top + int32_t(height), 1 };
        vkCmdBlitImage(frame.commands, o.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    }

    // The next swapchain image and a frame slot to fill it from. False when there is none this time:
    // the swapchain is out of date (remade before the next frame) or the acquire failed.
    bool Acquire(Frame*& slot, uint32_t& imageIndex)
    {
        Frame& frame = g.frames[g.frameIndex];
        // Split, always counted: the slot's fence is the GPU behind, the
        // acquire below is the display behind, and a deeper queue moves
        // the wait from one to the other.
        const auto fenceFrom = std::chrono::steady_clock::now();
        const bool fenceFailed = vk::pipeline::Failed(
            vkWaitForFences(g.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX),
            "the presenter's fence");
        g.acquireFenceNs.fetch_add(NsSince(fenceFrom), std::memory_order_relaxed);
        if (fenceFailed) return false;

        // FIFO: this is where the window waits for the display, with the
        // frame it will show still in the queue, so the queue's length is
        // how far the renderer is ahead of the screen.
        const auto acquireFrom = std::chrono::steady_clock::now();
        VkResult acquired = vkAcquireNextImageKHR(g.device, g.swapchain, UINT64_MAX,
                                                  frame.acquired, VK_NULL_HANDLE, &imageIndex);
        g.acquireBlockNs.fetch_add(NsSince(acquireFrom), std::memory_order_relaxed);
        g.acquires.fetch_add(1, std::memory_order_relaxed);
        // Out of date: nothing was acquired, and the semaphore is untouched;
        // remade next frame. Suboptimal: an image was acquired and is shown,
        // since the semaphore it signals has to be waited on, and then remade.
        if (acquired == VK_ERROR_OUT_OF_DATE_KHR) { g.remakeSwapchain = true; return false; }
        if (acquired == VK_SUBOPTIMAL_KHR) { if (!g.suboptimalIsExpected) g.remakeSwapchain = true; }
        else if (acquired != VK_SUCCESS) return false;
        slot = &frame;
        return true;
    }

    // Starts `frame`'s commands with swapchain image `image` made ready to be copied into.
    void Begin(Frame& frame, VkImage image)
    {
        vkResetFences(g.device, 1, &frame.inFlight);
        vkResetCommandBuffer(frame.commands, 0);

        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(frame.commands, &begin);

        // At the transfer stage, which the acquire's semaphore holds back, so the
        // transition does not run before the image is ours.
        vk::util::Barrier(frame.commands, image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          0, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }

    void DestroyBlack()
    {
        auto& b = g.black;
        if (b.image) vkDestroyImage(g.device, b.image, nullptr);
        if (b.memory) vkFreeMemory(g.device, b.memory, nullptr);
        b = Presenter::Black{};
    }

    // The black texel, made and cleared on first use. The clear is recorded
    // into `frame`'s commands ahead of the bar blits that read it, but the
    // texel counts as ready only once that submission succeeds
    // (SubmitAndPresent): a recorded clear whose submit failed never ran,
    // and the next frame must record it again rather than blit from an
    // image still in UNDEFINED layout holding whatever it was made with.
    bool EnsureBlack(Frame& frame)
    {
        auto& b = g.black;
        if (b.image && b.format != g.swapchainFormat)
        {
            // The swapchain changed format under it; the other frame may
            // still be reading the old texel, and this is a resize, not a
            // per-frame path.
            vkDeviceWaitIdle(g.device);
            DestroyBlack();
        }
        if (!b.image)
        {
            VkImageCreateInfo image{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            image.imageType = VK_IMAGE_TYPE_2D;
            image.format = g.swapchainFormat;
            image.extent = { 1, 1, 1 };
            image.mipLevels = 1;
            image.arrayLayers = 1;
            image.samples = VK_SAMPLE_COUNT_1_BIT;
            image.tiling = VK_IMAGE_TILING_OPTIMAL;
            image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (!Check(vkCreateImage(g.device, &image, nullptr, &b.image), "the black texel"))
                return false;
            VkMemoryRequirements needs{};
            vkGetImageMemoryRequirements(g.device, b.image, &needs);
            VkPhysicalDeviceMemoryProperties memory{};
            vkGetPhysicalDeviceMemoryProperties(g.physical, &memory);
            VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocate.allocationSize = needs.size;
            allocate.memoryTypeIndex = vk::util::FindMemory(memory, needs.memoryTypeBits,
                                                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (allocate.memoryTypeIndex == UINT32_MAX ||
                !Check(vkAllocateMemory(g.device, &allocate, nullptr, &b.memory), "the black texel's memory") ||
                !Check(vkBindImageMemory(g.device, b.image, b.memory, 0), "the black texel's memory"))
            {
                DestroyBlack();
                return false;
            }
            b.format = g.swapchainFormat;
            b.ready = false;
            b.clearPending = false;
        }
        if (!b.ready && !b.clearPending)
        {
            vk::util::Barrier(frame.commands, b.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              0, VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue black{};
            black.float32[3] = 1.0f;
            VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(frame.commands, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &black, 1, &range);
            vk::util::Barrier(frame.commands, b.image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            b.clearPending = true;
        }
        return true;
    }

    // The bars right of and below the picture, painted black over the
    // blit that landed it. The clear before the blit should already
    // have done it, but on the Mali system driver the blit's tile
    // writeback spills stale contents into the first tile column past
    // the picture's right edge -- a 16-pixel strip of garbled blocks
    // in the black bar, seen with widescreen off on a 2400x1080 phone
    // (picture ending at x=2160, garbage at 2160..2175). The left and
    // top bars stay clean, and a picture that fills the window has no
    // bars to repaint, so widescreen-on and fill-screen presents are
    // untouched. The repaint blits end at the window's edge, where
    // any tile rounding of their own is clipped away.
    void PaintBars(Frame& frame, VkImage image, VkOffset3D from, VkOffset3D to)
    {
        (void)from;
        const int32_t right = to.x, bottom = to.y;
        const bool repaint = right < int32_t(g.extent.width) ||
                             bottom < int32_t(g.extent.height);
        if (repaint && !EnsureBlack(frame))
        {
            static bool told = false;
            if (!told)
            {
                told = true;
                LOGW("presenter: no black texel; the bars past the picture's right and "
                     "bottom edges are not repainted");
            }
        }
        else if (repaint)
        {
            vk::util::Barrier(frame.commands, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkImageBlit bar{};
            bar.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            bar.srcOffsets[1] = { 1, 1, 1 };
            bar.dstSubresource = bar.srcSubresource;
            if (right < int32_t(g.extent.width))
            {
                bar.dstOffsets[0] = { right, 0, 0 };
                bar.dstOffsets[1] = { int32_t(g.extent.width), int32_t(g.extent.height), 1 };
                vkCmdBlitImage(frame.commands, g.black.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bar, VK_FILTER_NEAREST);
            }
            if (bottom < int32_t(g.extent.height))
            {
                bar.dstOffsets[0] = { 0, bottom, 0 };
                bar.dstOffsets[1] = { int32_t(g.extent.width), int32_t(g.extent.height), 1 };
                vkCmdBlitImage(frame.commands, g.black.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bar, VK_FILTER_NEAREST);
            }
        }
    }

    // A picture of `width` x `height` in TRANSFER_SRC layout, scaled to the window at its own
    // proportions, into swapchain image `image` (TRANSFER_DST).
    void DrawPicture(Frame& frame, VkImage image, VkImage picture, uint32_t width, uint32_t height)
    {
        // The bars are cleared first; the clear covers the whole image and the blit
        // paints over the middle, which is cheaper than working out the bars.
        VkImageBlit blit{};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.srcOffsets[1] = { int32_t(width), int32_t(height), 1 };
        blit.dstSubresource = blit.srcSubresource;
        Letterbox(width, height, blit.dstOffsets[0], blit.dstOffsets[1]);
        const bool bars = blit.dstOffsets[0].x || blit.dstOffsets[0].y;
        if (bars)
        {
            VkClearColorValue black{};
            VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(frame.commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &black, 1, &range);
            vk::util::Barrier(frame.commands, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
        // FSR 1 to the picture's size, then a 1:1 copy into place; the bilinear blit when it
        // is off or cannot run.
        const uint32_t pictureWidth = uint32_t(blit.dstOffsets[1].x - blit.dstOffsets[0].x);
        const uint32_t pictureHeight = uint32_t(blit.dstOffsets[1].y - blit.dstOffsets[0].y);
        const VkImage upscaled = vk::upscale::Enabled()
            ? vk::upscale::Record(g.device, g.physical, frame.commands, g.frameIndex, picture,
                                  width, height, pictureWidth, pictureHeight)
            : VK_NULL_HANDLE;
        (upscaled ? g.upscaledPresents : g.blitPresents).fetch_add(1, std::memory_order_relaxed);

        // The colour grade (color_grade.h), when the panel has moved
        // it off neutral: one fullscreen pass sampling the picture --
        // the upscaler's output when FSR ran, the renderer's frame
        // otherwise, scaled by the sampler either way -- at the
        // picture's window size, then a 1:1 copy into place. Neutral
        // never runs it, so the default picture is the plain blit's,
        // byte for byte. The sampled image is retained either way, so
        // a slider moved while the match is paused repaints this
        // picture with the new grade (DrawGradeRepaint).
        const VkImage source = upscaled ? upscaled : picture;
        const uint32_t sourceWidth = upscaled ? pictureWidth : width;
        const uint32_t sourceHeight = upscaled ? pictureHeight : height;
        g.retained = { source, sourceWidth, sourceHeight, blit.dstOffsets[0], blit.dstOffsets[1] };
        const VkImage graded = vk::grade::Active()
            ? vk::grade::Record(g.device, g.physical, frame.commands, g.frameIndex, source,
                                pictureWidth, pictureHeight)
            : VK_NULL_HANDLE;
        if (graded)
        {
            g.gradedPresents.fetch_add(1, std::memory_order_relaxed);
            blit.srcOffsets[1] = { int32_t(pictureWidth), int32_t(pictureHeight), 1 };
            vkCmdBlitImage(frame.commands, graded, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        }
        else if (upscaled)
        {
            blit.srcOffsets[1] = { int32_t(pictureWidth), int32_t(pictureHeight), 1 };
            vkCmdBlitImage(frame.commands, upscaled, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        }
        else
            vkCmdBlitImage(frame.commands, picture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

        PaintBars(frame, image, blit.dstOffsets[0], blit.dstOffsets[1]);
    }

    // Ends `frame`'s commands, submits them, lets the renderer have frame `taken` back (0 for none)
    // and presents swapchain image `imageIndex`; `presentId` (0 for none) is what the present wait
    // follows. Moves on to the next frame slot. False when the submission failed.
    bool SubmitAndPresent(Frame& frame, uint32_t imageIndex, uint64_t taken, uint64_t presentId)
    {
        VkImage image = g.images[imageIndex];
        DrawOverlay(frame, image);

        vk::util::Barrier(frame.commands, image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                          VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        vkEndCommandBuffer(frame.commands);

        VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &frame.acquired;
        submit.pWaitDstStageMask = &wait;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &frame.commands;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &frame.rendered;
        // The blit submits on the renderer's queue under its mutex:
        // short, and ordered after the writes it copies. The present
        // below is the long hold, and it alone moves to queue 1.
        VkResult submitRes = VK_SUCCESS;
        {
            const auto lockFrom = std::chrono::steady_clock::now();
            std::unique_lock queueLock(vk::pipeline::QueueMutex());
            g.queueMutexWaitNs.fetch_add(NsSince(lockFrom), std::memory_order_relaxed);
            g.queueMutexWaits.fetch_add(1, std::memory_order_relaxed);
            const auto submitFrom = std::chrono::steady_clock::now();
            submitRes = vkQueueSubmit(g.renderQueue, 1, &submit, frame.inFlight);
            g.queueSubmitNs.fetch_add(NsSince(submitFrom), std::memory_order_relaxed);
            g.queueSubmitCalls.fetch_add(1, std::memory_order_relaxed);
        }
        if (submitRes != VK_SUCCESS)
        {
            // The recorded black-texel clear went out with this submission
            // or not at all: it did not, so the next frame records it
            // again instead of trusting a texel never cleared.
            g.black.clearPending = false;
            vk::pipeline::Failed(submitRes, "the presenter's submission");
            VkSubmitInfo emptySubmit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            const auto lockFrom = std::chrono::steady_clock::now();
            std::unique_lock queueLock(vk::pipeline::QueueMutex());
            g.queueMutexWaitNs.fetch_add(NsSince(lockFrom), std::memory_order_relaxed);
            g.queueMutexWaits.fetch_add(1, std::memory_order_relaxed);
            const auto submitFrom = std::chrono::steady_clock::now();
            vkQueueSubmit(g.renderQueue, 1, &emptySubmit, frame.inFlight);
            g.queueSubmitNs.fetch_add(NsSince(submitFrom), std::memory_order_relaxed);
            g.queueSubmitCalls.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        // The black texel's clear is in the queue now, ahead of every later
        // bar blit on this queue: it is ready from here on.
        if (g.black.clearPending) { g.black.clearPending = false; g.black.ready = true; }
        // The copy is submitted before the renderer is told, so nothing it
        // submits from now on is handed in ahead of the copy; the renderer
        // may draw over the image.
        if (taken)
        {
            std::lock_guard lock(g.lock);
            g.taken = std::max(g.taken, taken);
            g.takenWake.notify_all();
        }
        if (presentId) stutters::Shown(presentId);

        VkPresentInfoKHR present{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &frame.rendered;
        present.swapchainCount = 1;
        present.pSwapchains = &g.swapchain;
        present.pImageIndices = &imageIndex;
        // The frame's serial is its present id: they only ever go up.
        VkPresentIdKHR id{ VK_STRUCTURE_TYPE_PRESENT_ID_KHR };
        id.swapchainCount = 1;
        id.pPresentIds = &presentId;
        if (g.presentWait && presentId) present.pNext = &id;
        // Out of date and suboptimal here mean the window changed under the
        // present: the swapchain is remade before the next frame. Only a lost
        // device is a failure.
        const VkResult presented = [&] {
            const auto lockFrom = std::chrono::steady_clock::now();
            std::unique_lock queueLock(PresentQueueMutex());
            g.queueMutexWaitNs.fetch_add(NsSince(lockFrom), std::memory_order_relaxed);
            g.queueMutexWaits.fetch_add(1, std::memory_order_relaxed);
            return vkQueuePresentKHR(g.presentQueue, &present);
        }();
        if (presented == VK_ERROR_OUT_OF_DATE_KHR ||
            (presented == VK_SUBOPTIMAL_KHR && !g.suboptimalIsExpected))
            g.remakeSwapchain = true;
        else
            vk::pipeline::Failed(presented, "present");
        if (g.presentWait && presentId &&
            (presented == VK_SUCCESS || presented == VK_SUBOPTIMAL_KHR))
        {
            std::lock_guard waiting(g.waitLock);
            g.waiting.push_back(presentId);
            g.waitWake.notify_one();
        }

        g.frameIndex = (g.frameIndex + 1) % g.framesInFlight;
        g.presented.fetch_add(1, std::memory_order_relaxed);
        // Only a real frame carries a present id: frame generation's made
        // frame, a grade repaint and an empty present all pass 0.
        if (presentId) g.realPresented.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // Display pacing (display_pacing.h): hold this present until its
    // release a lead before the blank it is planned for, when the switch
    // is on and the grid is known. Called once per real frame, before the
    // first of the pair under frame generation -- the made frame takes the
    // planned blank and the real one follows through FIFO, so the second
    // present is never planned and the two cannot double-schedule. Every
    // way this can stand down -- switch off, no present wait, no fresh
    // anchor, a limit that does not divide the refresh -- is the present
    // going out exactly as it did before.
    void PacePresent()
    {
        if (!DisplayPacingOn() || !g.presentWait) return;
        const int64_t period = g.shownPeriodNs.load(std::memory_order_relaxed);
        const uint32_t blanks =
            vk::displaypacing::BlanksPerFrame(frame_rate::Limit(), period);
        const int64_t now = Nanoseconds();
        const vk::displaypacing::Decision decision = vk::displaypacing::Plan(
            g.pacing, now, g.shownAnchorNs.load(std::memory_order_relaxed), period, blanks);
        if (!decision.engage) return;
        g.pacingPlanned.fetch_add(1, std::memory_order_relaxed);
        if (!decision.waitUntilNs || decision.waitUntilNs <= now) return;
        // In slices, so stopping the presenter is never held up by a wait.
        const auto until = std::chrono::steady_clock::time_point(
            std::chrono::nanoseconds(decision.waitUntilNs));
        while (g.running.load(std::memory_order_relaxed) &&
               std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_until(
                std::min(until, std::chrono::steady_clock::now() +
                                    std::chrono::milliseconds(8)));
        const uint64_t waited = uint64_t(std::max<int64_t>(Nanoseconds() - now, 0));
        g.pacingWaits.fetch_add(1, std::memory_order_relaxed);
        g.pacingWaitedNs.fetch_add(waited, std::memory_order_relaxed);
        if (waited > g.pacingMaxWaitNs.load(std::memory_order_relaxed))
            g.pacingMaxWaitNs.store(waited, std::memory_order_relaxed);
    }

    // Shows the oldest queued frame, or with `idle` the window's own colour
    // before the renderer has finished any. Under frame generation
    // (framegen.h) a real frame is two presents: the frame made between it
    // and the one before, then the frame itself, a blank later.
    void DrawOneFrame(bool idle)
    {
        if (g.remakeSwapchain) RemakeSwapchain();
        if (g.remakeSwapchain || !g.swapchain) { LetGo(); return; }

        Frame* slot = nullptr;
        uint32_t imageIndex = 0;
        if (!Acquire(slot, imageIndex)) return;
        Frame& frame = *slot;

        Presenter::Queued shown;
        if (!idle)
        {
            std::lock_guard lock(g.lock);
            // Off the blank (PES17_FPS_LIMIT) the title finishes frames whenever
            // it likes, and the display still takes one a blank: the newest is
            // shown and the ones before it are let go. On the blank every frame
            // is shown in turn -- except deep, where more than two waiting is
            // latency a stall built up and the oldest are let go rather than
            // shown late: the depth is there to absorb a slow frame, not to
            // bank finished ones.
            const size_t keep = !frame_rate::Console() ? 1
                                : DeepQueueOn()        ? 2
                                                       : g.frameQueue.size();
            while (g.frameQueue.size() > keep)
            {
                g.taken = std::max(g.taken, g.frameQueue.front().serial);
                g.frameQueue.pop_front();
                (frame_rate::Console() ? g.deepDrops : g.droppedFrames)
                    .fetch_add(1, std::memory_order_relaxed);
                g.takenWake.notify_all();
            }
            if (!g.frameQueue.empty())
            {
                shown = g.frameQueue.front();
                g.frameQueue.pop_front();
            }
        }

        VkImage image = g.images[imageIndex];
        Begin(frame, image);

        const bool picture = shown.image && shown.width && shown.height;
        vk::framegen::Result generated;
        if (picture && vk::framegen::Wanted(frame_rate::Limit(), g.periodNs))
            generated = vk::framegen::Record(g.device, g.physical, frame.commands, shown.image,
                                             shown.width, shown.height, Nanoseconds(), g.periodNs, shown.serial);
        else if (picture)
            vk::framegen::Reset();
        const bool made = generated.made && generated.real;

        if (picture)
            // The renderer's frame is in TRANSFER_SRC layout, and its owner does not draw into it
            // again until this copy is submitted (WaitUntilTaken).
            DrawPicture(frame, image, made ? generated.made : shown.image, shown.width, shown.height);
        else
        {
            g.emptyPresents.fetch_add(1, std::memory_order_relaxed);
            // A recognisably "nothing rendered yet" colour rather than black, so
            // a blank window is distinguishable from a dead one.
            VkClearColorValue colour{};
            colour.float32[0] = 0.06f; colour.float32[1] = 0.07f; colour.float32[2] = 0.10f; colour.float32[3] = 1.0f;
            VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(frame.commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &colour, 1, &range);
        }
        // Planned once, here: under frame generation this present is the
        // made frame's and the real one follows a blank later unplanned.
        if (picture) PacePresent();
        // A made frame carries no present id: the id is the real frame's, on its own present.
        if (!SubmitAndPresent(frame, imageIndex, shown.serial, made ? 0 : shown.serial) || !made) return;

        // The real frame, from framegen's copy of it: the renderer has its image back already.
        // FIFO holds this present until the made one has had its blank.
        if (g.remakeSwapchain || !Acquire(slot, imageIndex)) return;
        image = g.images[imageIndex];
        Begin(*slot, image);
        DrawPicture(*slot, image, generated.real, shown.width, shown.height);
        SubmitAndPresent(*slot, imageIndex, 0, shown.serial);
    }

    // A colour-grade slider moved while the match is paused: nothing
    // presents then, so the retained picture is shown again through
    // the new grade and the change is visible behind the panel at
    // once. Stands down unless paused with no frame queued -- a
    // queued frame carries the new grade itself, and the retained
    // picture's owner may be drawing into it again once play resumes.
    void DrawGradeRepaint()
    {
        if (!g.paused.load(std::memory_order_relaxed) || !g.retained.image) return;
        {
            std::lock_guard lock(g.lock);
            if (!g.frameQueue.empty()) return;
        }
        if (g.remakeSwapchain) RemakeSwapchain();
        if (g.remakeSwapchain || !g.swapchain) return;
        // The window may have changed shape since the picture landed.
        if (g.retained.to.x > int32_t(g.extent.width) ||
            g.retained.to.y > int32_t(g.extent.height))
            return;

        Frame* slot = nullptr;
        uint32_t imageIndex = 0;
        if (!Acquire(slot, imageIndex)) return;
        Frame& frame = *slot;
        VkImage image = g.images[imageIndex];
        Begin(frame, image);

        const auto& kept = g.retained;
        if (kept.from.x || kept.from.y)
        {
            VkClearColorValue black{};
            VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(frame.commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &black, 1, &range);
            vk::util::Barrier(frame.commands, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
        const uint32_t pictureWidth = uint32_t(kept.to.x - kept.from.x);
        const uint32_t pictureHeight = uint32_t(kept.to.y - kept.from.y);
        const VkImage graded = vk::grade::Active()
            ? vk::grade::Record(g.device, g.physical, frame.commands, g.frameIndex, kept.image,
                                pictureWidth, pictureHeight)
            : VK_NULL_HANDLE;
        VkImageBlit blit{};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.dstSubresource = blit.srcSubresource;
        blit.dstOffsets[0] = kept.from;
        blit.dstOffsets[1] = kept.to;
        if (graded)
        {
            g.gradedPresents.fetch_add(1, std::memory_order_relaxed);
            blit.srcOffsets[1] = { int32_t(pictureWidth), int32_t(pictureHeight), 1 };
            vkCmdBlitImage(frame.commands, graded, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        }
        else
        {
            blit.srcOffsets[1] = { int32_t(kept.width), int32_t(kept.height), 1 };
            vkCmdBlitImage(frame.commands, kept.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        PaintBars(frame, image, kept.from, kept.to);
        SubmitAndPresent(frame, imageIndex, 0, 0);
    }

    void Teardown()
    {
        if (g.device)
        {
            vkDeviceWaitIdle(g.device);
            DestroyOverlay();
            DestroyBlack();
            vk::upscale::Destroy(g.device);
            vk::framegen::Destroy(g.device);
            vk::grade::Destroy(g.device);
            g.retained = Presenter::Retained{};
            // The whole array: only framesInFlight of them were made, and
            // the rest are null handles the checks below pass over.
            for (auto& frame : g.frames)
            {
                if (frame.acquired) vkDestroySemaphore(g.device, frame.acquired, nullptr);
                if (frame.rendered) vkDestroySemaphore(g.device, frame.rendered, nullptr);
                if (frame.inFlight) vkDestroyFence(g.device, frame.inFlight, nullptr);
            }
            if (g.pool) vkDestroyCommandPool(g.device, g.pool, nullptr);
            if (g.swapchain) vkDestroySwapchainKHR(g.device, g.swapchain, nullptr);
#if defined(PES17_VULKAN_DYNAMIC)
            vk::loader::ForgetDevice();
#endif
            vkDestroyDevice(g.device, nullptr);
            g.pool = VK_NULL_HANDLE;
            g.swapchain = VK_NULL_HANDLE;
            g.device = VK_NULL_HANDLE;
            g.renderQueue = VK_NULL_HANDLE;
            g.presentQueue = VK_NULL_HANDLE;
            g.ownPresentQueue = false;
            for (auto& frame : g.frames) frame = Frame{};
        }
        if (g.surface) vkDestroySurfaceKHR(g.instance, g.surface, nullptr);
        if (g_messenger)
        {
            LOGI("vulkan: %llu validation messages", (unsigned long long)g_validationMessages.load());
            if (auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                    vkGetInstanceProcAddr(g.instance, "vkDestroyDebugUtilsMessengerEXT")))
                destroy(g.instance, g_messenger, nullptr);
            g_messenger = VK_NULL_HANDLE;
        }
        if (g.instance) vkDestroyInstance(g.instance, nullptr);
#ifdef PES17_USE_SDL
        if (g.window) SDL_DestroyWindow(g.window);
        g.window = nullptr;
#endif
#ifdef PES17_ANDROID
        if (g.nativeWindow)
        {
            android::ReleaseWindow(g.nativeWindow);
            g.nativeWindow = nullptr;
            android::WindowReleased();
        }
#endif
        g.surface = VK_NULL_HANDLE;
        g.instance = VK_NULL_HANDLE;
    }

#ifdef PES17_ANDROID
    // The Vulkan surface for the window the activity handed over.
    bool CreateSurfaceForWindow()
    {
#if defined(PES17_VULKAN_DYNAMIC)
        if (!vkCreateAndroidSurfaceKHR)
        {
            LOGE("vulkan: this driver has no VK_KHR_android_surface, so it cannot present");
            android::SetStatus("This graphics driver cannot present to the screen."
                               " Switch back to the system driver.");
            return false;
        }
#endif
        VkAndroidSurfaceCreateInfoKHR info{ VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
        info.window = g.nativeWindow;
        return Check(vkCreateAndroidSurfaceKHR(g.instance, &info, nullptr, &g.surface),
                     "vkCreateAndroidSurfaceKHR");
    }

    // The activity's surface changed: it was destroyed, or destroyed and made
    // again. Everything built on the old one goes -- in this order, and
    // before surfaceDestroyed is allowed to return -- and the new one, if
    // there is one by now, gets a swapchain.
    void AdoptNewSurface()
    {
        const uint64_t generation = android::WindowGeneration();

        if (g.device)
        {
            // Nothing of ours may still be reading or presenting the images.
            // The presenter's own submissions are this thread's, so they
            // cannot race the wait; the renderer's queue lock is what
            // keeps a fresh submission of its from landing while the
            // device drains, whichever queue the presenter presents on.
            std::lock_guard held(vk::pipeline::QueueMutex());
            vk::pipeline::Failed(vkDeviceWaitIdle(g.device), "the device before a surface change");
        }
        if (g.swapchain)
        {
            std::unique_lock life(g.swapchainLife);
            vkDestroySwapchainKHR(g.device, g.swapchain, nullptr);
            g.swapchain = VK_NULL_HANDLE;
            std::lock_guard waiting(g.waitLock);
            g.waiting.clear();
            g.lastShownNs = -1;
            g.shownAnchorNs.store(0, std::memory_order_relaxed);
        }
        if (g.surface)
        {
            vkDestroySurfaceKHR(g.instance, g.surface, nullptr);
            g.surface = VK_NULL_HANDLE;
        }
        if (g.nativeWindow)
        {
            android::ReleaseWindow(g.nativeWindow);
            g.nativeWindow = nullptr;
            // surfaceDestroyed is waiting on exactly this.
            android::WindowReleased();
        }
        LetGo();

        g.generation = generation;
        g.nativeWindow = android::AcquireWindow();
        if (!g.nativeWindow) return;          // gone for now; the loop waits
        if (!CreateSurfaceForWindow()) return;
        g.remakeSwapchain = true;
        RemakeSwapchain();
        LOGI("vulkan: presenting to the new surface (%ux%u)", g.extent.width, g.extent.height);
    }
#endif

    bool Bring()
    {
#ifdef PES17_ANDROID
        std::string error;
        if (!vk::loader::Opened() && !vk::loader::Open(error))
        {
            LOGE("vulkan: %s", error.c_str());
            android::SetStatus(("No Vulkan driver could be opened: " + error).c_str());
            return false;
        }
        // The game thread runs ahead of the activity's layout; the first
        // surface can be a moment away.
        while (android::Running() && !android::WaitForWindow(250)) {}
        if (!android::Running()) return false;
        g.generation = android::WindowGeneration();
        g.nativeWindow = android::AcquireWindow();
        if (!g.nativeWindow) { LOGW("vulkan: no surface to present to"); return false; }
        if (!CreateInstance()) {
            android::SetStatus("Failed to create Vulkan instance");
            return false;
        }
        if (!CreateSurfaceForWindow()) {
            android::SetStatus("Failed to create Vulkan surface for Android window");
            return false;
        }
        if (!PickDevice()) {
            android::SetStatus("No Vulkan physical device found");
            return false;
        }
        if (!CreateDevice()) {
            android::SetStatus("Failed to create Vulkan logical device");
            return false;
        }
        if (!CreateSwapchain()) {
            android::SetStatus("Failed to create Vulkan swapchain");
            return false;
        }
        if (!CreateFrames()) {
            android::SetStatus("Failed to create Vulkan presentation frames");
            return false;
        }
        vk::pipeline::Initialise(g.device, g.physical, g.renderQueue, g.queueFamily, g.instance);
        android::SetStatus((std::string("Running on ") + vk::pipeline::DeviceName()).c_str());
        return true;
#else
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
        {
            LOGW("vulkan: SDL video would not start (%s)", SDL_GetError());
            return false;
        }
        // Resizable, and fullscreen from the start under PES17_FULLSCREEN=1 --
        // borderless at the desktop's resolution, which SDL gives a window
        // asked for fullscreen without a mode of its own. F8 toggles it.
        g.fullscreen = env::Flag("PES17_FULLSCREEN");
        g.window = SDL_CreateWindow("Modern Warfare 2", kWidth, kHeight,
                                    SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE |
                                    (g.fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
        if (!g.window) { LOGW("vulkan: no window (%s)", SDL_GetError()); return false; }
        if (!CreateInstance()) return false;
        if (!SDL_Vulkan_CreateSurface(g.window, g.instance, nullptr, &g.surface))
        {
            LOGW("vulkan: no surface (%s)", SDL_GetError());
            return false;
        }
        if (!PickDevice() || !CreateDevice() || !CreateSwapchain() || !CreateFrames())
            return false;
        SDL_ShowWindow(g.window);
        SDL_RaiseWindow(g.window);
        // Everything else that touches the GPU -- the texture cache, the
        // renderer -- allocates against this device rather than one of its own,
        // because an image cannot be shared between two.
        vk::pipeline::Initialise(g.device, g.physical, g.renderQueue, g.queueFamily, g.instance);
        return true;
#endif
    }

    void Worker()
    {
        crash::RegisterThread("vulkan presenter");
        platform::SetThreadAffinity(platform::ThreadAffinityRole::RenderCore);
#ifdef PES17_ANDROID
        android::perf::AddHintThread(true);
#endif
        if (!Bring())
        {
            LOGW("vulkan: presenting disabled, continuing headless");
            g.running = false;
            g.ready = true;
            return;
        }
        FollowTheDisplay();
        g.ready = true;
        LOGI("vulkan: presenter running");

        while (g.running.load(std::memory_order_relaxed))
        {
#ifdef PES17_ANDROID
            // The app asked for the run to end.
            if (!android::Running()) break;
            // The activity's surface came, went, or was replaced.
            if (android::WindowGeneration() != g.generation) AdoptNewSurface();
            // Nothing to present to, or nothing worth presenting: the frames
            // the renderer finishes are let go at once, so the guest never
            // waits on a window that is not there.
            if (!g.surface || !g.swapchain || android::Paused())
            {
                LetGo();
                std::unique_lock lock(g.lock);
                g.wake.wait_for(lock, std::chrono::milliseconds(32));
                continue;
            }
#else
            SDL_Event event;
            while (SDL_PollEvent(&event))
                // Not `g.running = false`: that stops the pump, and with nothing
                // pumping, the window stops repainting and SDL stops seeing the
                // keyboard and the pad, which looks like a freeze while the guest
                // runs on headless forever. Ending the process is what closing the
                // window means. The shutdown joins this thread, so it runs on one
                // of its own and this loop keeps the window alive until it lands.
                if (event.type == SDL_EVENT_QUIT ||
                    event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                    crash::RequestExit("the window was closed");
                // F10, F11, F9, F7 and F5 are diagnostics.
                // F10 captures the next frames that draw the world. A defect
                // that only appears in motion has to be caught by somebody
                // watching for it; no time chosen in advance will do.
                else if (diag::kOn && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F10)
                    vk::capture::RequestNow(4);
                // F11 captures every world frame until pressed again, for
                // flicker: which frame goes wrong is not known in advance.
                // Not F12, which is RenderDoc's own key.
                else if (diag::kOn && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F11)
                    vk::capture::ToggleStream();
                // F9 asks the title where the player stands, so a spot seen in
                // play can be given back to setviewpos. The answer is printed
                // under PES17_ENGINE_LOG=1.
                else if (diag::kOn && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F9)
                {
                    console::RunNow("viewpos");
                    LOGI("console: F9 -- viewpos asked for");
                }
                // F5 runs the console command PES17_F5 names: `noclip`, say, once
                // a level's opening is behind.
                else if (diag::kOn && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F5 && diag::Text("PES17_F5"))
                {
                    console::RunNow(diag::Text("PES17_F5"));
                    LOGI("console: F5 -- %s", diag::Text("PES17_F5"));
                }
                // F7: "I saw a flash just now" -- a mark in the log, and the
                // frames before it written out when PES17_FLASH_FRAMES keeps them.
                // Under PES17_STUTTERS it marks a hitch instead.
                else if (diag::kOn && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F7)
                {
                    if (stutters::On()) stutters::Mark("F7");
                    else vk::renderer::FlashSeen("F7");
                }
                // F6 opens the online service's invitation, when it has one:
                // Steam's overlay, with a friend list to pick from.
                else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F6)
                {
                    if (auto* service = online::Get()) service->InviteFriends();
                }
                // F8 toggles fullscreen. The size change that follows arrives as
                // an event like any other resize.
                else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                         event.key.scancode == SDL_SCANCODE_F8)
                {
                    g.fullscreen = !g.fullscreen;
                    if (!SDL_SetWindowFullscreen(g.window, g.fullscreen))
                    {
                        LOGW("vulkan: fullscreen would not toggle (%s)", SDL_GetError());
                        g.fullscreen = !g.fullscreen;
                    }
                }
                // The window's size in pixels changed -- dragged, maximised,
                // fullscreen -- and the swapchain has to be its size.
                else if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                         event.type == SDL_EVENT_WINDOW_RESIZED)
                    g.remakeSwapchain = true;
#endif  // PES17_ANDROID

            // A frame to show, or 16 ms to go round the events again. Until the
            // renderer has finished one, the window shows its own colour.
            bool queued = false;
            {
                std::unique_lock lock(g.lock);
                g.wake.wait_for(lock, std::chrono::milliseconds(16),
                                [] { return !g.frameQueue.empty() || !g.running ||
                                            g.gradeRepaint.load(std::memory_order_relaxed); });
                queued = !g.frameQueue.empty();
            }
            if (!g.running) break;
            if (queued) DrawOneFrame(false);
            else if (g.gradeRepaint.exchange(false, std::memory_order_relaxed))
                DrawGradeRepaint();
            else if (!g.presented.load(std::memory_order_relaxed)) DrawOneFrame(true);
        }
        LOGI("vulkan: presenter stopped after %llu frames, %llu swapchains",
             (unsigned long long)g.presented.load(), (unsigned long long)g.swapchainsMade);
    }
}

bool vk::Start()
{
    // Every build opens it; PES17_WINDOW=0 keeps it shut, for a headless
    // measurement run. On Android there is nothing else to be: the activity
    // is already on screen waiting for frames.
    const bool window = !env::Text("PES17_WINDOW") || env::Flag("PES17_WINDOW");
    if (!window) return false;

    g.running = true;
    g.worker = std::thread(Worker);
    while (!g.ready.load(std::memory_order_acquire)) std::this_thread::yield();
    return g.running.load();
}

void vk::ShowImage(void* image, uint32_t width, uint32_t height, uint64_t serial)
{
    if (!g.running.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g.lock);
    g.frameQueue.push_back({ static_cast<VkImage>(image), width, height, serial });
    // How far ahead of the screen the renderer stands, as each frame joins.
    const uint32_t depth = uint32_t(g.frameQueue.size());
    g.frameQueueSum.fetch_add(depth, std::memory_order_relaxed);
    g.frameQueueSamples.fetch_add(1, std::memory_order_relaxed);
    if (depth > g.frameQueueMax.load(std::memory_order_relaxed))
        g.frameQueueMax.store(depth, std::memory_order_relaxed);
    g.lastQueued.store(serial, std::memory_order_relaxed);
    g.wake.notify_one();
}

void vk::WaitUntilTaken(uint64_t serial)
{
    if (!serial || !g.running.load(std::memory_order_relaxed)) return;
#ifdef PES17_ANDROID
    // The activity is not in front: there is no surface to copy the frame
    // out to, and waiting a quarter of a second for one, every frame, is a
    // game running at 4 fps in the background with the phone getting hot.
    if (android::Paused())
    {
        std::lock_guard lock(g.lock);
        while (!g.frameQueue.empty() && g.frameQueue.front().serial <= serial)
            g.frameQueue.pop_front();
        g.taken = std::max(g.taken, serial);
        return;
    }
#endif
    std::unique_lock lock(g.lock);
    if (g.taken >= serial || !g.running.load(std::memory_order_relaxed)) return;
    // Counted only when it actually blocks: a frame already taken is the
    // queue working, not a wait.
    const auto waitFrom = std::chrono::steady_clock::now();
    const bool taken = g.takenWake.wait_for(
        lock, std::chrono::milliseconds(250),
        [&] { return g.taken >= serial || !g.running; });
    g.takenWaitNs.fetch_add(NsSince(waitFrom), std::memory_order_relaxed);
    g.takenWaits.fetch_add(1, std::memory_order_relaxed);
    if (taken) return;
    // A quarter of a second without the window taking a frame: it is hidden
    // or its display has stopped. The game does not wait on a window.
    while (!g.frameQueue.empty() && g.frameQueue.front().serial <= serial) g.frameQueue.pop_front();
    g.taken = std::max(g.taken, serial);
    static std::atomic<uint32_t> told{ 0 };
    if (told.fetch_add(1) < 4)
        LOGW("vulkan: the window took no frame in 250 ms; frames up to %llu let go unshown",
             (unsigned long long)serial);
}

uint64_t vk::GuestBlankPeriod()
{
    const uint64_t period = g.guestPeriodNs.load(std::memory_order_relaxed);
    // A measured period counts only while presents keep reaching the
    // screen; half a second without one and there is no display clock to
    // follow. Above a 60 limit the refresh the app reports stands in for
    // the measurement, so a device without present-wait can still draw
    // past 60 (frame_rate.h).
    const bool fresh = period &&
        Nanoseconds() - g.guestPeriodAt.load(std::memory_order_relaxed) <= 500'000'000;
    double hz = 0;
#ifdef PES17_ANDROID
    hz = android::RefreshHz();
#endif
    if (!(hz > 20.0) && g.shownPeriodNs.load(std::memory_order_relaxed) > 0)
        hz = 1e9 / double(g.shownPeriodNs.load(std::memory_order_relaxed));
    return frame_rate::GuestBlankPeriodNs(frame_rate::Limit(), hz, period,
                                          fresh, g.nominalNs != 0);
}

// The window thread has to stop before anything that owns an image it might be
// showing is torn down, but the device has to outlive that teardown -- so
// stopping and destroying are two steps rather than one.
void vk::StopPresenting()
{
    if (!g.worker.joinable()) return;
    g.running = false;
    { std::lock_guard lock(g.lock); g.wake.notify_all(); g.takenWake.notify_all(); }
    { std::lock_guard lock(g.waitLock); g.waitWake.notify_all(); }
    g.worker.join();
    if (g.waiter.joinable())
    {
        g.waiter.join();
        LOGI("vulkan: the display's blank measured %.1f us; frames behind the one on screen"
             " when it was shown: 0 x%llu, 1 x%llu, 2 x%llu, 3+ x%llu; the guest's blank ran"
             " at the display's for %llu, longer for %llu",
             g.periodNs / 1000.0, (unsigned long long)g.behindCount[0],
             (unsigned long long)g.behindCount[1], (unsigned long long)g.behindCount[2],
             (unsigned long long)g.behindCount[3], (unsigned long long)g.shownOnTime,
             (unsigned long long)g.stretched);
    }
}

void vk::Stop()
{
    StopPresenting();
    Teardown();
}

bool vk::Running() { return g.running.load(); }
uint64_t vk::PresentedFrames() { return g.presented.load(); }
uint64_t vk::RealPresentedFrames() { return g.realPresented.load(); }

void vk::RequestGradeRepaint()
{
    g.gradeRepaint.store(true, std::memory_order_relaxed);
    std::lock_guard lock(g.lock);
    g.wake.notify_all();
}

void vk::SetPaused(bool paused)
{
    g.paused.store(paused, std::memory_order_relaxed);
}

std::string vk::PresenterReport()
{
    std::string out;
    char line[512];
    auto add = [&](const char* format, auto... args) {
        snprintf(line, sizeof(line), format, args...);
        out += line;
    };
    add("presenter: running %d, swapchains made %llu, %zu swapchain images, %ux%u, present mode FIFO\n",
        int(g.running.load()), (unsigned long long)g.swapchainsMade, g.images.size(), g.extent.width, g.extent.height);
    add("presenter queue: %s (family %u, renderer on queue 0)\n",
        g.ownPresentQueue ? "its own queue 1, under its own mutex"
                          : "shared queue 0, under the renderer's queue mutex",
        g.queueFamily);
    add("presenter: %u frames in flight (deep queue %s, PES17_TESTING_DEEP_QUEUE=%d%s), "
        "swapchain min images %u, present_wait %d, suboptimal expected %d, fullscreen %d\n",
        g.framesInFlight, DeepQueueOn() ? "on" : "off", DeepQueueOn() ? 1 : 0,
        DeepQueueOn() && g.framesInFlight == kFramesInFlight
            ? ", held at two by frame generation" : "",
        g.swapchainMinImages, int(g.presentWait), int(g.suboptimalIsExpected),
        int(g.fullscreen));
    {
        const auto meanMs = [](const std::atomic<uint64_t>& ns,
                               const std::atomic<uint64_t>& calls) {
            const uint64_t n = calls.load(std::memory_order_relaxed);
            return n ? double(ns.load(std::memory_order_relaxed)) / double(n) / 1e6 : 0.0;
        };
        const uint64_t queueSamples = g.frameQueueSamples.load(std::memory_order_relaxed);
        add("presenter queue: vkQueueSubmit %.3f ms a call (%llu), queue mutex wait "
            "%.3f ms; acquire fence %.2f ms + acquire block %.2f ms (%llu acquires); "
            "frame queue mean %.2f, most %u, deep latency drops %llu; WaitUntilTaken "
            "blocked %.2f ms a wait (%llu waits)\n",
            meanMs(g.queueSubmitNs, g.queueSubmitCalls),
            (unsigned long long)g.queueSubmitCalls.load(std::memory_order_relaxed),
            meanMs(g.queueMutexWaitNs, g.queueMutexWaits),
            meanMs(g.acquireFenceNs, g.acquires), meanMs(g.acquireBlockNs, g.acquires),
            (unsigned long long)g.acquires.load(std::memory_order_relaxed),
            queueSamples ? double(g.frameQueueSum.load(std::memory_order_relaxed)) /
                               double(queueSamples)
                         : 0.0,
            g.frameQueueMax.load(std::memory_order_relaxed),
            (unsigned long long)g.deepDrops.load(std::memory_order_relaxed),
            meanMs(g.takenWaitNs, g.takenWaits),
            (unsigned long long)g.takenWaits.load(std::memory_order_relaxed));
    }
    add("presents: %llu total, %llu through the upscaler, %llu through the plain blit, %llu with nothing to show, "
        "%llu frames let go unshown (newest-wins when the title is off the blank)\n",
        (unsigned long long)g.presented.load(), (unsigned long long)g.upscaledPresents.load(),
        (unsigned long long)g.blitPresents.load(), (unsigned long long)g.emptyPresents.load(),
        (unsigned long long)g.droppedFrames.load());
    add("display clock: nominal %.3f ms (exact %d), measured %.3f ms, on time %llu, stretched %llu, "
        "behind 0/1/2/3+: %llu/%llu/%llu/%llu\n",
        g.nominalNs / 1e6, int(g.exactRate), g.periodNs / 1e6, (unsigned long long)g.shownOnTime,
        (unsigned long long)g.stretched, (unsigned long long)g.behindCount[0], (unsigned long long)g.behindCount[1],
        (unsigned long long)g.behindCount[2], (unsigned long long)g.behindCount[3]);
    add("upscaler: %s now\n", vk::upscale::Enabled() ? "on" : "off");
    {
        const vk::grade::Params p = vk::grade::Current();
        add("colour grade: %s, %llu presents graded (brightness %.2f, contrast %.2f, "
            "saturation %.2f, temperature %.2f, tint %.2f, gamma %.2f, sharpness %.2f)\n",
            vk::grade::Active() ? "on" : "neutral",
            (unsigned long long)g.gradedPresents.load(std::memory_order_relaxed),
            p.brightness, p.contrast, p.saturation, p.temperature, p.tint, p.gamma, p.sharpness);
    }
    {
        const vk::framegen::Stats stats = vk::framegen::GetStats();
        add("framegen: %s now, lite %s, %llu frames made, pairs stood down: menu %llu, late %llu, gap %llu\n",
            vk::framegen::Wanted(frame_rate::Limit(), g.periodNs) ? "on" : "off",
            vk::framegen::Lite() ? "on" : "off", (unsigned long long)stats.made,
            (unsigned long long)stats.menuSkipped, (unsigned long long)stats.lateSkipped,
            (unsigned long long)stats.gapSkipped);
    }
    add("display pacing: switch %s, %llu presents planned, %llu held (mean %.2f ms, longest %.2f ms), "
        "%llu resyncs, VK_GOOGLE_display_timing %s, VK_EXT_present_timing %s\n",
        DisplayPacingOn() ? "on" : "off",
        (unsigned long long)g.pacingPlanned.load(), (unsigned long long)g.pacingWaits.load(),
        g.pacingWaits.load() ? double(g.pacingWaitedNs.load()) / double(g.pacingWaits.load()) / 1e6 : 0.0,
        double(g.pacingMaxWaitNs.load()) / 1e6, (unsigned long long)g.pacing.resyncs,
        g.googleDisplayTiming ? "offered" : "absent", g.extPresentTiming ? "offered" : "absent");

    if (g.physical)
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(g.physical, &props);
        add("device: %s, type %u, vendor 0x%x, device 0x%x\n", props.deviceName, unsigned(props.deviceType),
            props.vendorID, props.deviceID);
        add("vulkan: API %u.%u.%u, driver version 0x%x (%u.%u.%u)\n", VK_API_VERSION_MAJOR(props.apiVersion),
            VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion,
            VK_API_VERSION_MAJOR(props.driverVersion), VK_API_VERSION_MINOR(props.driverVersion),
            VK_API_VERSION_PATCH(props.driverVersion));
        VkPhysicalDeviceFeatures features{};
        vkGetPhysicalDeviceFeatures(g.physical, &features);
        add("features: textureCompressionBC %d, ASTC_LDR %d, ETC2 %d, sampleRateShading %d, independentBlend %d\n",
            int(features.textureCompressionBC), int(features.textureCompressionASTC_LDR),
            int(features.textureCompressionETC2), int(features.sampleRateShading), int(features.independentBlend));
        add("limits: maxImageDimension2D %u, maxFramebufferWidth %u, maxColorAttachments %u, maxPerStageDescriptorSamplers %u\n",
            props.limits.maxImageDimension2D, props.limits.maxFramebufferWidth, props.limits.maxColorAttachments,
            props.limits.maxPerStageDescriptorSamplers);
        if (g.surface)
        {
            uint32_t modes = 0;
            vkGetPhysicalDeviceSurfacePresentModesKHR(g.physical, g.surface, &modes, nullptr);
            std::vector<VkPresentModeKHR> list(modes);
            if (modes) vkGetPhysicalDeviceSurfacePresentModesKHR(g.physical, g.surface, &modes, list.data());
            out += "surface present modes:";
            for (VkPresentModeKHR mode : list) { add(" %d", int(mode)); }
            out += "\n";
        }
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(g.physical, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> extensions(count);
        if (count) vkEnumerateDeviceExtensionProperties(g.physical, nullptr, &count, extensions.data());
        out += "device extensions:";
        for (const VkExtensionProperties& e : extensions) { out += ' '; out += e.extensionName; }
        out += "\n";
    }
    return out;
}

#endif  // PES17_HAVE_VULKAN && PES17_USE_SDL
