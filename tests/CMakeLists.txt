# The checks `ctest` runs: the durable write, the log's repeat counting and the
# software block-compressed decoder. They are defined in a project of their own
# so they can be configured on a tree that cannot build the runtime -- the root
# CMakeLists refuses to configure without the recompiled guest code, which is
# made from the disc's executables and is in no repository, so a CI runner has
# none of it (.github/workflows/tests.yml). The root includes this same file,
# so a local `ctest` runs exactly what CI runs:
#
#   cmake -S tests -B build-tests -G Ninja
#   ctest --test-dir build-tests --output-on-failure
#
# Nothing here needs a disc, a game file, a GPU or the guest image: each check
# depends on one source file and the headers around it.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(pes17checks CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif()
    enable_testing()
endif()

set(PES17_RUNTIME "${CMAKE_CURRENT_SOURCE_DIR}/../runtime")

# bc_decoder.cpp includes <vulkan/vulkan.h> for the format constants it answers
# with. It opens no device and calls into no driver, so the headers are all it
# needs; Windows has none to find and fetches them as the root build does. The
# root build has already done this when it includes this file, hence the test
# for the target rather than for the platform alone.
if(NOT TARGET Vulkan::Vulkan)
    if(WIN32)
        include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/vulkan-windows.cmake")
    else()
        find_package(Vulkan)
    endif()
endif()

# ---- durable writes --------------------------------------------------------
# Unlike the tools in ../tools, which are harnesses to be read, this asserts:
# a save survives losing the process part-way, a replacement leaves the previous
# contents whole, a successful write leaves no `.tmp`, one left by a dead run is
# not mistaken for the target, and sizes round-trip across block boundaries.
add_executable(durable-test
    "${CMAKE_CURRENT_SOURCE_DIR}/durable_test.cpp"
    "${PES17_RUNTIME}/kernel/durable.cpp")
target_include_directories(durable-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME durable COMMAND durable-test)

# ---- the log's repeat counting ---------------------------------------------
# The rule that keeps a run readable when it logs one thing a thousand times
# (runtime/log.h): a line is written as it doubles with the count beside it, two
# lines differing only by an address are one kind, and a repetition in progress
# cannot flood.
add_executable(log-test
    "${CMAKE_CURRENT_SOURCE_DIR}/log_repeat_test.cpp")
target_include_directories(log-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME log COMMAND log-test)

# ---- the software block-compressed decoder ---------------------------------
# What a GPU without native BC support samples (bc_decoder.cpp), checked against
# a decoder written from the formats themselves -- so a wrong index bit order,
# an endpoint swap or a row stride fails here rather than looking like a bad
# texture on one phone.
add_executable(bc-test
    "${CMAKE_CURRENT_SOURCE_DIR}/bc_decoder_test.cpp"
    "${PES17_RUNTIME}/gpu/vulkan/bc_decoder.cpp")
target_include_directories(bc-test PRIVATE "${PES17_RUNTIME}")
if(TARGET Vulkan::Vulkan)
    target_link_libraries(bc-test PRIVATE Vulkan::Vulkan)
    target_compile_definitions(bc-test PRIVATE PES17_HAVE_VULKAN=1)
endif()
add_test(NAME bc COMMAND bc-test)

# ---- volume textures -------------------------------------------------------
# Where every level of a 3D texture lives in guest memory (runtime/gpu/texture.cpp),
# checked against Xenia's GetGuestTextureLayout transcribed for the comparison:
# the spans, the level offsets, and that untiling a volume reads each level from
# its own place. The depth term of a volume's level stride is what the code
# called unchecked.
add_executable(volume-test
    "${CMAKE_CURRENT_SOURCE_DIR}/texture_volume_test.cpp"
    "${PES17_RUNTIME}/gpu/texture.cpp")
target_include_directories(volume-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME volume COMMAND volume-test)

# ---- release tag order -----------------------------------------------------
# launcher/version.h decides whether a release is newer than the running build
# (launcher/update.cpp). A tag it cannot read means the launcher never offers
# that release -- which is what happened to this project's own -alpha tags --
# so the order and the refusals are checked here, with no network or launcher.
add_executable(version-test
    "${CMAKE_CURRENT_SOURCE_DIR}/version_test.cpp")
target_include_directories(version-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../launcher")
add_test(NAME version COMMAND version-test)

# ---- system music queries --------------------------------------------------
# XMP replies gate the title's own music. Check the real big-endian packet and
# output handling without the game image, Android or an audio device.
add_executable(xmp-test "${CMAKE_CURRENT_SOURCE_DIR}/xmp_test.cpp")
target_include_directories(xmp-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME xmp COMMAND xmp-test)

# ---- the store of converted textures ---------------------------------------
# What one session converts (BC to ASTC) the next reads back from disk
# (runtime/gpu/vulkan/texture_store.cpp): byte for byte, never for other source
# bytes, a record cut short by a crash dropped, another encoder's file restarted.
# POSIX only, as the store is: Windows samples BC itself and keeps nothing.
if(NOT WIN32)
    add_executable(texture-store-test
        "${CMAKE_CURRENT_SOURCE_DIR}/texture_store_test.cpp"
        "${PES17_RUNTIME}/gpu/vulkan/texture_store.cpp")
    target_include_directories(texture-store-test PRIVATE "${PES17_RUNTIME}")
    find_package(Threads REQUIRED)
    target_link_libraries(texture-store-test PRIVATE Threads::Threads)
    add_test(NAME texture-store COMMAND texture-store-test)
endif()

# ---- the pipelines a run skipped -------------------------------------------
# What a run keeps of the pipelines a draw was skipped for want of
# (runtime/gpu/vulkan/skipped_keys.cpp), which the next run builds before the
# title asks: a key is one entry, the oldest goes past the cap, a save is whole
# or leaves the previous file, and a file cut short by a crash is refused rather
# than half read. The module has no Vulkan in it, so none is needed here.
add_executable(skipped-keys-test
    "${CMAKE_CURRENT_SOURCE_DIR}/skipped_keys_test.cpp"
    "${PES17_RUNTIME}/gpu/vulkan/skipped_keys.cpp")
target_include_directories(skipped-keys-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME skipped-keys COMMAND skipped-keys-test)

if(WIN32)
    # The same rule the game is linked with: no C++ runtime beside the
    # executable. Without it a check that pulls in one more libstdc++ symbol
    # than the shell's PATH can supply -- a std::filesystem one, say -- fails at
    # process start (0xc0000139) instead of failing on the code under test, and
    # a check that never starts looks like a check that never ran.
    target_link_options(durable-test PRIVATE -static)
    target_link_options(log-test PRIVATE -static)
    target_link_options(bc-test PRIVATE -static)
    target_link_options(volume-test PRIVATE -static)
    target_link_options(version-test PRIVATE -static)
    target_link_options(xmp-test PRIVATE -static)
    target_link_options(skipped-keys-test PRIVATE -static)
    target_link_options(bindless-test PRIVATE -static)
endif()

# ---- the dynamic scene scale -------------------------------------------------
# The policy that lowers the match's render scale when its GPU time runs over
# the frame and when the phone reports heat, and raises it again when there is
# room (runtime/gpu/vulkan/dynamic_scale.h). Header-only arithmetic.
add_executable(dynamic-scale-test
    "${CMAKE_CURRENT_SOURCE_DIR}/dynamic_scale_test.cpp")
target_include_directories(dynamic-scale-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME dynamic-scale COMMAND dynamic-scale-test)

# ---- the CPU topology behind thread affinity ---------------------------------
# Which cores are prime, performance and worker, from each core's top clock
# (runtime/cpu_topology.h). Header-only arithmetic over fake clock tables:
# 4+4, 2+6, 1+3+4, uniform, and readings that must pin nothing.
add_executable(cpu-topology-test
    "${CMAKE_CURRENT_SOURCE_DIR}/cpu_topology_test.cpp")
target_include_directories(cpu-topology-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME cpu-topology COMMAND cpu-topology-test)

# ---- the display pacing scheduler --------------------------------------------
# Presents released against the refresh grid the present wait measures
# (runtime/gpu/vulkan/display_pacing.h). Header-only arithmetic over fake
# timestamps: 60 on 60 Hz, 30 on 60 and 120 Hz, frame generation's pair on
# alternate blanks, a missed blank, a stall, a refresh change, and the
# cadences that must plan nothing.
add_executable(display-pacing-test
    "${CMAKE_CURRENT_SOURCE_DIR}/display_pacing_test.cpp")
target_include_directories(display-pacing-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME display-pacing COMMAND display-pacing-test)

# ---- the effective frame-rate target -----------------------------------------
# runtime/frame_rate.h: a limit above the refresh aims dynamic resolution
# at the refresh, and the guest blank follows it without present-wait.
add_executable(frame-rate-test
    "${CMAKE_CURRENT_SOURCE_DIR}/frame_rate_test.cpp")
target_include_directories(frame-rate-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME frame-rate COMMAND frame-rate-test)

# ---- the presenter's fit -----------------------------------------------------
# Where the frame lands in a window of another shape (runtime/gpu/vulkan/
# present_fit.h): fitted at its own proportions with bars, stretched over the
# whole window under PES17_FILL_SCREEN, and widened to a wider screen under
# PES17_ASPECT. Header-only arithmetic.
add_executable(present-fit-test
    "${CMAKE_CURRENT_SOURCE_DIR}/present_fit_test.cpp")
target_include_directories(present-fit-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME present-fit COMMAND present-fit-test)

# ---- the presenter's queue ---------------------------------------------------
# How many queues device creation asks the graphics family for
# (runtime/gpu/vulkan/queue_choice.h): queue 1 for the presenter alone
# where the family offers a second queue, the renderer's queue 0 shared
# where it does not, and one queue for a caller with nothing to present.
# Header-only arithmetic.
add_executable(queue-choice-test
    "${CMAKE_CURRENT_SOURCE_DIR}/queue_choice_test.cpp")
target_include_directories(queue-choice-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME queue-choice COMMAND queue-choice-test)

# ---- the undistorted interface ----------------------------------------------
# The HUD-fit correction under PES17_ASPECT (runtime/gpu/vulkan/hud_fit.h):
# the pre-shrink factors for a wide phone and for tablets, the
# classification that decides which draws take them, and the
# viewport/scissor arithmetic. Header-only arithmetic.
add_executable(hud-fit-test
    "${CMAKE_CURRENT_SOURCE_DIR}/hud_fit_test.cpp")
target_include_directories(hud-fit-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME hud-fit COMMAND hud-fit-test)

# ---- ambient culling ---------------------------------------------------------
# The stadium-dressing cull (runtime/gpu/vulkan/ambient_cull.h): exact-tuple
# classification behind the ball/interface/crowd denylist, the small-target
# and primitive guards, the census window and the per-frame cap -- and the
# stage-A guarantee that the verified table is empty, so nothing culls yet.
# Header-only arithmetic.
add_executable(ambient-cull-test
    "${CMAKE_CURRENT_SOURCE_DIR}/ambient_cull_test.cpp")
target_include_directories(ambient-cull-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME ambient-cull COMMAND ambient-cull-test)

# ---- load cuts ---------------------------------------------------------------
add_executable(load-cuts-test
    "${CMAKE_CURRENT_SOURCE_DIR}/load_cuts_test.cpp")
target_include_directories(load-cuts-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME load-cuts COMMAND load-cuts-test)

# ---- primitive restart -------------------------------------------------------
# The guest's strip cut (runtime/gpu/vulkan/primitive_restart.h): the
# enable bit and topologies, the reset value rewritten to Vulkan's,
# and a strip assembly simulation of the black stretched triangles a
# restart fetched as a vertex draws. Header-only arithmetic.
add_executable(primitive-restart-test
    "${CMAKE_CURRENT_SOURCE_DIR}/primitive_restart_test.cpp")
target_include_directories(primitive-restart-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME primitive-restart COMMAND primitive-restart-test)

# ---- fetch-block reuse -------------------------------------------------------
# A cached fetch block points at arena copies of vertex buffers; matching
# fetch registers do not prove the title left those buffers alone.
add_executable(fetch-cache-test
    "${CMAKE_CURRENT_SOURCE_DIR}/fetch_cache_test.cpp")
target_include_directories(fetch-cache-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME fetch-cache COMMAND fetch-cache-test)

# ---- the disc table ----------------------------------------------------------
# The root of the disc as one table from an image or an extracted folder
# (runtime/kernel/disc_table.cpp), and the installer's source over it
# (launcher/disc.cpp): the same names and sizes from both, reads at random
# offsets byte for byte, and a reader of its own per open file. With no
# arguments it builds a small XDVDFS image of its own, so CI needs no disc;
# given a real image's path it checks that disc against a folder synthesised
# from its table.
add_executable(disc-table-test
    "${CMAKE_CURRENT_SOURCE_DIR}/disc_table_test.cpp"
    "${PES17_RUNTIME}/kernel/disc_table.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../launcher/disc.cpp")
target_include_directories(disc-table-test PRIVATE
    "${PES17_RUNTIME}" "${CMAKE_CURRENT_SOURCE_DIR}/../launcher")
add_test(NAME disc-table COMMAND disc-table-test)

# ---- bindless descriptors --------------------------------------------------
# The descriptor table's entry lifetime and the pooled sets' write plan
# (runtime/gpu/vulkan/bindless_table.h, descriptor_reuse.h), and the SPIR-V
# the translator emits for each form, from a fabricated two-fetch program:
# runtime arrays at the bindings of their kinds, indexed by the pushed
# per-slot index, against one variable per slot as before.
add_executable(bindless-test
    "${CMAKE_CURRENT_SOURCE_DIR}/bindless_test.cpp"
    "${PES17_RUNTIME}/gpu/vulkan/shader_translator.cpp"
    "${PES17_RUNTIME}/gpu/vulkan/spirv.cpp")
target_include_directories(bindless-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME bindless COMMAND bindless-test)

# ---- the disc backend ------------------------------------------------------
# The file layer's drive over an image, as NtCreateFile makes it (runtime/
# kernel/disc_paths.h over the disc table): a guest path split and resolved,
# reads through a reader of the handle's own -- the executable's header, a
# range in the middle of a CPK, two handles on one file -- and the root
# listed for a directory query. With no arguments it builds its own image;
# given a real image's path it checks that disc, and the executable against
# an extracted folder when one is given as a second argument.
add_executable(disc-backend-test
    "${CMAKE_CURRENT_SOURCE_DIR}/disc_backend_test.cpp"
    "${PES17_RUNTIME}/kernel/disc_table.cpp")
target_include_directories(disc-backend-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME disc-backend COMMAND disc-backend-test)

# ---- the guest CPU sampler's aggregation -------------------------------------
# Leaf and inclusive counts over sampled stacks (runtime/profile_agg.h): a
# repeated stack address once a sample, zero frames skipped, the top cut and
# the percentages the ten-second guest-cpu report prints. Header-only.
add_executable(profile-agg-test
    "${CMAKE_CURRENT_SOURCE_DIR}/profile_agg_test.cpp")
target_include_directories(profile-agg-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME profile-agg COMMAND profile-agg-test)

# ---- the renderer work trims ----------------------------------------------
# When a pass may leave its begin barrier out, when a resolve may copy
# instead of blit, and when the stencil state needs emitting
# (runtime/gpu/vulkan/pass_trim.h). Header-only arithmetic.
add_executable(pass-trim-test
    "${CMAKE_CURRENT_SOURCE_DIR}/pass_trim_test.cpp")
target_include_directories(pass-trim-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME pass-trim COMMAND pass-trim-test)

# ---- adaptive FSR sharpening -------------------------------------------------
# The RCAS stop count as a function of the scene scale and the stretch to
# the window, and when a near-1x picture is left to the blit
# (runtime/gpu/vulkan/sharpen.h). Header-only arithmetic.
add_executable(sharpen-test
    "${CMAKE_CURRENT_SOURCE_DIR}/sharpen_test.cpp")
target_include_directories(sharpen-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME sharpen COMMAND sharpen-test)

# ---- frame generation's pairing rule ----------------------------------------
# When a made frame is worth making: the plain five-blank rule and the lite
# rule's menu stand-down, three-blank lateness and dropped-frame gap
# (runtime/gpu/vulkan/framegen_policy.h). Header-only arithmetic.
add_executable(framegen-policy-test
    "${CMAKE_CURRENT_SOURCE_DIR}/framegen_policy_test.cpp")
target_include_directories(framegen-policy-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME framegen-policy COMMAND framegen-policy-test)

# ---- the colour grade -------------------------------------------------------
# Neutral is the identity, each slider moves the picture as labelled,
# ranges clamp (runtime/gpu/vulkan/color_grade.h). Header-only
# arithmetic, mirrored by the fragment shader.
add_executable(color-grade-test
    "${CMAKE_CURRENT_SOURCE_DIR}/color_grade_test.cpp")
target_include_directories(color-grade-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME color-grade COMMAND color-grade-test)


# ---- panel volume -----------------------------------------------------------
# Master/music/effects gains and the category change mask
# (runtime/audio_volume.h). Header-only.
add_executable(audio-volume-test
    "${CMAKE_CURRENT_SOURCE_DIR}/audio_volume_test.cpp")
target_include_directories(audio-volume-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME audio-volume COMMAND audio-volume-test)

# ---- live panel settings -----------------------------------------------------
# The switch registry a mid-match panel change travels through (runtime/env.h):
# seeded from the environment, unset apart from off, updated in place.
add_executable(live-settings-test
    "${CMAKE_CURRENT_SOURCE_DIR}/live_settings_test.cpp")
target_include_directories(live-settings-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME live-settings COMMAND live-settings-test)

# ---- the replay-skip gate --------------------------------------------------
# Which states may force or inject DEMO_SKIP (runtime/replay_skip.h):
# demo mode 2 only, live play never, one injection per press.
# Header-only.
add_executable(replay-skip-test
    "${CMAKE_CURRENT_SOURCE_DIR}/replay_skip_test.cpp")
target_include_directories(replay-skip-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME replay-skip COMMAND replay-skip-test)

# ---- the score probe --------------------------------------------------------
# Which increments count as goal-window ones (runtime/score_probe.h):
# live play entering the demo state marks them, the clock and the
# match counters separate themselves by incrementing live too.
# Header-only.
add_executable(score-probe-test
    "${CMAKE_CURRENT_SOURCE_DIR}/score_probe_test.cpp")
target_include_directories(score-probe-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME score-probe COMMAND score-probe-test)

# ---- the match cheats -------------------------------------------------------
# The turbo clock's anchoring and the officials' identification
# (runtime/cheats.h). Header-only.
add_executable(cheats-test
    "${CMAKE_CURRENT_SOURCE_DIR}/cheats_test.cpp")
target_include_directories(cheats-test PRIVATE "${PES17_RUNTIME}")
add_test(NAME cheats COMMAND cheats-test)

# The write watch without the shadow, over a fake guest bank.
if(NOT WIN32)
    add_executable(memory-watch-test
        "${CMAKE_CURRENT_SOURCE_DIR}/memory_watch_test.cpp"
        "${PES17_RUNTIME}/gpu/memory_watch.cpp")
    target_include_directories(memory-watch-test PRIVATE "${PES17_RUNTIME}")
    add_test(NAME memory-watch COMMAND memory-watch-test)
endif()
