# Switches

The runtime is configured through `PES17_*` environment variables. A flag is on
when set to anything but empty or `0` (`runtime/env.h`).

## The settings file

A file named `.env` beside the executables (in the current directory for a
development run) holds switches as `NAME=value`, one a line. The runtime reads
it first thing (`runtime/settings.cpp`) and sets each `PES17_` switch the
environment does not already have, so a variable given on the command line
decides. The launcher writes its own settings there (RESOLUTION is
`PES17_SCALE`, FPS LIMIT is `PES17_FPS_LIMIT`) and keeps the other lines. When the
file has no `PES17_FPS_LIMIT`, the launcher writes the screen's refresh rate as
it opens (60 for a 60 Hz screen, which is the console's pacing). `PES17_LAUNCHER_SOUNDS=0`, written there
by hand, keeps the launcher's own menus silent.

Switches marked **R** are read by every build. The rest are diagnostic: a build
without diagnostics (`RELEASE=1 ./build.sh`, `-DPES17_DIAGNOSTICS=OFF`) treats
them as unset whatever the environment says, and also drops the keys `F7`, `F10` and `F11`, `kill -USR2` and the end-of-run reports.

## Running

| switch | | effect |
|---|---|---|
| `PES17_WINDOW=0\|1` | R | the window, which every build opens; `PES17_WINDOW=0` keeps it shut, for a headless run. Closing it ends the run as `PES17_RUN_SECONDS` does, with the reports. The frame keeps its proportions in any window shape |
| `PES17_FULLSCREEN=1` | R | starts fullscreen, borderless at the desktop's resolution. `F8` toggles it |
| `PES17_LOG_FILE=<path>` | R | writes the log there, creating its folder. The log goes to stderr, so `> file` does not catch it. |
| `PES17_REPORT=1` | R | what a bug report needs, as the launcher's REPORT A BUG sets it: the log names the graphics driver and ends with the run's frame rate, frame time spread and what was compiled at a draw |
| `PES17_LOG_TIME=1` | | no longer read: every line is stamped with the time, whether it is set or not, so setting it changes nothing |
| `PES17_LOG_ALL=1` | | writes every line as it comes. Without it a line that repeats is written once and then counted -- the 1st, 2nd, 4th, 8th ... with the size of the repetition beside it, which is never above the truth and within a factor of two of it -- and two lines that differ only in an address, a size or a shader hash are one kind of line. A run that logs one thing a thousand times buries the line that says what it was |
| `PES17_NO_AUTO_SAVE_DEVICE=1` | R | leaves the save-device choice to the title's prompt instead of choosing the hard disk |
| `PES17_NO_AUDIO=1` | R | opens no playback device; the mixer and decoder still run ([audio.md](audio.md)) |
| `PES17_RUN_SECONDS=<n>` | | reports and exits after n seconds |
| `PES17_WATCHDOG=<seconds>` | | when it fires: the `PES17_DUMP` blocks, what every guest thread is blocked on (handle and caller) or spinning on, and every thread's backtrace, which is the guest call stack; then exits |
| `kill -USR2 <pid>` | | every thread's stack, as the watchdog prints them, and the run continues (Linux). Sent a few times, it tells a stuck thread from a looping one |
| `PES17_INPUT_SCRIPT="20:start,26:a"` | | presses pad inputs at wall-clock seconds. An entry names a button (`a b x y lb rb start back up down left right lthumb rthumb`), a trigger (`lt`, `rt`) or a stick direction (`lx+ lx- ly+ ly- rx+ rx- ry+ ry-`), with an optional hold time: `"40:lt:25"` holds the left trigger 25 s. Default hold 0.2 s. A name ending in `@2`, `@3` or `@4` is that player's controller, which the script then stands in for: `"5:a@2"`. `guide` is the Guide button, which opens the sign-in screen |

## The log

Every line the runtime writes -- to stderr on a desktop, to logcat and the
`game.log` file on Android -- starts with when it was written:

```
2026-11-12T07:03:22.123Z 123456.789 [i] android: external /sdcard/Android/data/...
```

The first field is UTC with milliseconds, never local time, so two files written
in different timezones can still be compared line by line. The second is the
device's uptime with three decimals, `CLOCK_BOOTTIME`, which is the number
Android's `SystemClock.elapsedRealtime()` reports, so a line here can be put
beside the same moment in logcat or in a screen recording. Then comes the level
-- `[i]`, `[w]`, `[E]`, `[k]` -- and the message after it is unchanged, which is
what `launcher/report.cpp` and the tools match on. There is no thread id.

Each file begins with one line saying what wrote it, the same line in the
internal and the external copy:

```
===== new run 2026-11-12T07:03:22.123Z boot=123456.789 pid=1234 proc=game abi=arm64-v8a device=2407FPN8EG api=36 =====
```

`proc` is `game` for the run and `launcher` for the launcher, `abi` is the
build's, `device` is `ro.product.model` and `api` what the phone runs. The line
still starts with `===== new run`, which is what the tools grep for to find
where a run starts.

A file already past 4 MB when it is opened is renamed to `<name>.1` -- the older
`.1` removed first -- and a new one is started, for the internal and the external
copy both. So `game.log` is the run that is happening and `game.log.1` the one
before it, which is normally the one a bug report is about; nothing is deleted,
and nothing is turned over in the middle of a run. If the rename fails (FUSE can
refuse one) the old file is removed instead and a single warning line says so.

A line that repeats is written once and then counted, with the count beside it
at the 2nd, 4th, 8th ... repetition, and the counts still owed are written out
when the log is next opened. The table holds 512 kinds of line; a kind that does
not fit is not written at all, and one `[w] log: repeat table full, N kinds
suppressed` line says so. `PES17_LOG_ALL=1` writes every line as it comes.

A run that is not tracing writes a few hundred lines. The traces,
`PES17_LOG_ALL=1` and a title that logs one thing a thousand times write far
more: that is the runs the counting above exists for, and the ones where 4 MB is
reached before the run ends.

## The guest

| switch | effect |
|---|---|
| `PES17_TRACE_INDIRECT` | CMake option, on by default: reports an indirect call with no recompiled target instead of jumping to null |
| `PES17_TRACE_FILES=1` | every file opened, read and written. The files asked for and not found are listed at exit regardless |
| `PES17_TRACE_XMA=1` | every XMA decoder kick with its buffers, and FFmpeg's log |
| `PES17_DUMP=<hex>[:words][,...]` | blocks of guest memory to print when the watchdog fires (16 words by default) |
| `PES17_WATCH=<hex>[:bytes]` | a write watchpoint (Linux): the page is made read-only, and every guest write into the range is reported with its call stack and thread, up to `PES17_WATCH_REPORTS` (20); the command processor's writes there are reported too. It logs when it gives up on a busy page |

## The command stream

| switch | effect |
|---|---|
| `PES17_DUMP_SHADERS=<dir>` | every distinct shader's microcode, for `tools/xenos_shader.py` and `translate-shader` |
| `PES17_DUMP_TEXTURES=<dir>` | every distinct bound texture, untiled, as PNM with each mip level, its fetch constant logged. `PES17_DUMP_TEXTURES_RAW=1` also writes the guest bytes; `PES17_DUMP_TEXTURES_AFTER=<seconds>` starts later, since a streamed texture is empty at its first bind |
| end-of-run reports | packets by opcode, frame times, draws and presents per second, arena copies, draws per render target, texture and shader work |

## Drawing

| switch | | effect |
|---|---|---|
| `PES17_SCALE=<2, 3 or 4>` | R | draws every surface that many times wider and taller than the title's: a 2560x1440, 3840x2160 or 5120x2880 frame, lowered to what the device's images hold. The launcher's RESOLUTION entry sets it in the settings file ([rendering.md](rendering.md#resolution-scale)) |
| `PES17_ASPECT=<w/h>` | R | a screen of another shape than 16:9 (1.2 to 3): the title's cameras are given that aspect (the 16:9 floats at `T_DATA_Aspect16x9`/`b`/`c`, `title.h`) and the 1280x720 frame is fitted at it, so the view matches the screen -- wider on a wide phone, narrower on a tablet -- and the pitch keeps its shape; the interface takes the relative stretch. The Android app sets it from the screen under Settings > Screen-shape camera |
| `PES17_FILL_SCREEN=1` | R | the 1280x720 frame is stretched over the whole window whatever its shape, instead of fitted at its own proportions with black bars. Fills any screen at the price of the picture's proportions; `PES17_ASPECT` fills a tablet without deforming it. The Android app sets it under Settings > Fill the screen |
| `PES17_FPS_LIMIT=<n>` | R | how many frames a second the title draws at most: 30 to 165 from the app slider, then 0 for unlimited. Unset or 60 is the console pacing, a frame at every blank. Under 60 the swap is paced host-side. Above 60 (or unlimited) the guest blank runs at the chosen rate capped by the display refresh, because the flip retires one frame a blank; the app asks the screen for that refresh. The title never shows more frames than the screen ([rendering.md](rendering.md#more-than-60-frames-a-second)) |
| `PES17_MSAA=<n>` | R | draws every surface the title multisamples at n samples, rounded down to what the device offers |
| `PES17_NO_MSAA=1` | R | draws the title's 2x and 4x surfaces at one sample |
| `PES17_NO_CROWD=1` | R | the stadium crowd's draws are dropped and the stands stay empty; the title still animates it. Settings > Graphics > Stadium crowd > Off sets it |
| `PES17_CROWD_REDUCED=1` | R | the crowd's sprite atlas is drawn on even frames and dropped on odd ones (its resolve held back, so the retained copy is sampled); the billboards and composite draw every frame, so poses update at half the frame rate with no flicker. Settings > Graphics > Stadium crowd > Reduced sets it, unless the pause panel's Testing tab has its master switch off |
| `PES17_TESTING_CROWD_REDUCED=0\|1` | R | the app states the Testing tab's reduced-crowd master switch here so the boot log can name it; it changes nothing by itself (`PES17_CROWD_REDUCED` above is the switch that acts) |
| `PES17_TESTING_GPU_DYNRES=0\|1` | R | GPU dynamic resolution (the pause panel's Testing tab, on by default): the scene scale steps down toward 50% while the render passes' GPU time -- the same per-pass timestamps the load-adaptive rule reads -- runs over its share of the frame (30 fps with frame generation, else the FPS limit), and back up to the player's scene scale, never above it, when there is room. It replaces the load-adaptive rule while on; the heat rule still caps it. Only at internal scale 1, and a timing failure leaves the scale fixed for the run. The boot log states the switch, the timing source and the bounds |
| `PES17_TESTING_DYNRES_QUALITY=0\|1` | R | quality-first dynamic resolution (the pause panel's Testing tab, off by default; the Potato and Low presets and Mali Medium turn it on, where their 8/16 and 10/16 ceilings leave the floor unchanged and only the patience changes): the adaptive scene scale's floor is raised to within three sixteenths of the player's scale (never under 8/16, so ceilings at or under 11/16 are unchanged), the GPU-ms rule needs a longer sustained overrun before stepping down and a shorter calm before stepping back up, probing above the learned floor included; the hysteresis band and cooldown are unchanged. The heat rule shares the raised floor. The boot log states the switch and the floor it gives |
| `PES17_TESTING_CPU_AFFINITY=0\|1` | R | CPU thread affinity (the pause panel's Testing tab, on by default -- on is the placement the port already ran with): each core's top clock is read at boot (`cpuinfo_max_freq`), the main thread is pinned to the fastest cores, the guest threads and the command recorder to the performance cluster (75% of the top clock or better), and background shader/pipeline compiling and warmup to the remaining worker cores; the ring consumer and presenter join the performance cluster on Mali parts, where that was measured. Off pins nothing. A part whose cores all clock alike, or whose clocks cannot be read, pins nothing either way -- there is no guess by core number. The boot log states the switch, the topology and the masks. `PES17_PINNING=off\|shared\|wide\|big\|render` still refines the placement for measurement runs |
| `PES17_TESTING_DISPLAY_PACING=0\|1` | R | display pacing (the pause panel's Testing tab, on by default): presents are released a lead before the blank they are planned for, on the refresh grid `VK_KHR_present_wait` measures from when presents reach the screen -- every blank at the console's 60 on a 60 Hz panel, every second blank at a 30 limit, every fourth at 30 on 120 Hz. A frame that finishes late presents at once and the schedule re-anchors on the blank it reaches, so a miss never becomes a catch-up burst. With frame generation the pair is planned once, the made frame takes the planned blank and the real frame follows through FIFO; the second present is never planned. Off, no present wait, a stale anchor or a limit that does not divide the refresh (40 on 60 Hz, no limit) all present exactly as before. `VK_GOOGLE_display_timing` and `VK_EXT_present_timing` are checked and logged at boot but not enabled. The boot log states the switch, the mechanism, the refresh, the spacing and the frame-generation interaction |
| `PES17_TESTING_BINDLESS=0\|1` | R | bindless descriptors (the pause panel's Testing tab, off by default): where descriptor indexing is offered whole (core 1.2, or `VK_EXT_descriptor_indexing` with `VK_KHR_maintenance3`, with partially bound bindings, sampled-image update-after-bind, runtime descriptor arrays and non-uniform indexing), textures live in one update-after-bind descriptor table -- an array per kind (2D/cube/volume) -- and a draw pushes the table index for each of its 32 slots, so there is no per-draw texture-set allocation or bind. Where any of that is missing, texture descriptor sets are pooled and reused instead, taken from the driver in batches, a reused set writing only its declared slots plus, without partially bound bindings, its stale slots back to the fallback. The boot log states the switch, what descriptor indexing offers, the path taken and, on the table path, the table's capacities; the texture report counts misses, reuses, allocation calls and writes |
| `PES17_TESTING_HUD_FIT=0\|1` | R | undistorted HUD (the pause panel's Testing tab, off by default): under `PES17_ASPECT` the presenter's relative stretch -- a quarter wide on a 20:9 phone, a quarter narrow on a 4:3 tablet -- is pre-compensated on classified interface draws, which land at their authored 16:9 proportions in a centred area. Classification arms only after the title resolves the finished screen into its 1280x720 blur copy (the resolve before the interface) and takes the interface's sprite shader, its stencil-replacing panels and line draws, none of them depth-writing, depth-testing or clipped to the whole frame; the post chain, fades and other full-screen passes are untouched, and with widescreen off, fill-screen or a 16:9 screen it does nothing. The boot log states the switch and correction; a coverage line every 600 frames counts corrected draws by kind, armed frames, and the shaders that drew after the resolve uncorrected |
| `PES17_TESTING_GUEST_CPU=0\|1` | R | guest CPU sampler (the pause panel's Testing tab, off by default): the main thread and every guest thread are sampled 250 times a second and the hot functions logged every ten seconds as `guest-cpu` leaf/inclusive lines with percentages, as module+offset for `tools/profile_report.py` to name against the unstripped library -- a recompiled guest function is a host function named `sub_XXXXXXXX`, so the host pc is the guest call stack, the guest's own instruction pointer not being reachable. Wall-clock samples: a waiting thread shows as the wait. Off, no sampler thread, signal handler or ring exists. The boot log states the switch either way |
| `PES17_TESTING_LEAN_BARRIERS=0\|1` | R | lean pass barriers (the pause panel's Testing tab, off by default, and in no preset until a phone has run it): a render pass begun with nothing recorded since the last pass ended leaves its begin barrier out, the ended pass's barrier already ordering its attachment accesses; any intervening resolve, clear, copy, segment or submission keeps the barrier. A match frame's twenty-odd passes each carried two global barriers, so this removes up to one per direct pass switch. The boot log states the switch; the report counts begin barriers skipped against passes, resolves copied against blitted (an identical-format, identical-rectangle resolve is always a copy now, no switch), and the stencil/state re-emits the derived-state comparison saved |
| `PES17_TESTING_ADAPTIVE_SHARPEN=0\|1` | R | adaptive FSR sharpening (the pause panel's Testing tab, off by default; the Potato and Low presets and Mali Medium turn it on, FSR already running there): RCAS's stop count follows the scene scale behind the frame and the stretch to the window -- a quarter stop stronger at a 50% scene, a quarter stop gentler at 100%, up to half a stop gentler as the stretch falls to 1x, anchored at the player's sharpness for a 75% scene stretched 1.5x and clamped to the slider's 0..2 -- and a picture stretched 1.02x or less is left to the plain blit instead of EASU+RCAS. Only acts while FSR is on. The boot log states the switch; the upscaler logs each stop count it moves to |
| `PES17_FRAMEGEN=1` | R | frame generation ([frame-generation.md](frame-generation.md)): with the title at half the display's rate (`PES17_FPS_LIMIT=30` on 60 Hz) the window shows a frame made from each two real ones between them. `files/framegen_off` turns it off live. Settings > Graphics > Frame generation sets it and the 30 limit |
| `PES17_TESTING_FRAMEGEN_LITE=0\|1` | R | frame generation lite (the pause panel's Testing tab, off by default, in no preset): while frame generation runs, no made frame in a menu (no ball for 90 real frames -- the made frame there only held the previous one, so real frames show at their own rate and the copy, search and warp are not spent), none for a pair three blanks apart or more (its blank is already missed; the real frame shows at once) or with a let-go frame between its two, a still interface kept as drawn in the made frame where its two ends agree closely, and no second fetch where two candidate vectors are within 0.75 of the frame's pixels. The boot log states the switch; the presenter report counts the pairs stood down (menu, late, gap) |
| `PES17_TESTING_DEEP_QUEUE=0\|1` | R | deep submit queue (Testing tab, off by default, in no preset): six renderer submission slots instead of three and three presenter frames in flight, so the game thread waits less on the GPU; more memory, frame generation keeps the old presenter depth, queued frames are dropped past two so latency stays capped. The boot log states requested and actual depths; `queue:` lines count submit, mutex and fence waits |
| `PES17_TESTING_AMBIENT_CULL=0\|1` | R | ambient cull census (Testing tab, off by default, in no preset): cameraman, staff, board and flag candidate draws are counted by vertex/pixel shader, index count and indexed-ness, and the top 25 tuples (`VS/PS/COUNTi1` or `i0`, draws, colour/depth-only/indexed split) are logged every 600 swaps beside the culled/candidate summary and any census overflow. Aggregate a log with `tools/ambient_census.py` (rates weighted over all windows; overflow and truncated top lists flagged; it also reads older logs without the i1/i0 suffix, where a mixed tuple stays ambiguous). Nothing is culled on the census alone: a fingerprint is admitted only for a tuple verified on device and named by hand (`--admit VS/PS/COUNTi1=staff` prints the `Fingerprint` line), and denylisted tuples (ball, interface sprite, crowd) are refused. The boot log states the switch and how many verified fingerprints are in the table |
| `PES17_TESTING_CONST_TRIM=0\|1` | R | constant copy trim (Testing tab, off by default, in no preset): only the shader constants a program reads are copied each draw. Watch for wrong lighting or bones |
| `PES17_TESTING_UPLOAD_TRIM=0\|1` | R | upload trim (Testing tab, off by default, in no preset): texture uploads reuse staging and stack buffers instead of allocating |
| `PES17_REPLAY_EDGE_WIDE=1` | | the replay-skip assist: Official Competition Feature Restrictions are answered unrestricted, the press-edge test also accepts an edge one slot deeper, and a fresh START/A press in the demo/replay state is answered with DEMO_SKIP, so league and Master League replays skip like exhibition ones. On by default. Settings > Controls sets it |
| `PES17_MAX_ANISO=<n>` | R | caps the title's anisotropic filtering at n:1 (1 is none; 16 by default, 4 on Android) |
| `PES17_YIELD_SLEEP_US=<n>` | R | the most a guest spin wait sleeps per yield (`runtime/kernel/yield_backoff.h`); 0 is plain yields. Unset: 100 under an FPS limit below 60 or while Android reports thermal status MODERATE or worse, plain yields otherwise |
| `PES17_ARENA_MB=<n>` | R | the upload arena for constants, vertices and indices, shared by the frame slots (512) |
| `PES17_TEXTURE_BUDGET_MB=<n>` | R | the texture cache's budget, past which it lets go of what has not been bound lately, even textures whose memory is unchanged (defaults to half the device-local memory within 256 MB to 2 GB on desktop, and 128 MB on Android) |
| `PES17_PIPELINE_CACHE=<file>` | R | keeps the driver's compiled pipelines across runs |
| `PES17_SHADER_CACHE=<file>` | R | records every pipeline a run needed and builds them at the next start-up |
| `PES17_NO_PIPELINE_LIBRARIES=1` | R | builds each pipeline whole at its first draw instead of linking it from shaders compiled at load ([rendering.md](rendering.md)) |
| `PES17_SYNC_LARGE_PIPELINES=1` | R | an experiment, off by default: on a frame that was already slow (25 ms or more, 40 fps), builds a blocked large draw's pipeline on the render thread instead of skipping the draw. Paced from the end of the last successful build by eight times its duration (20 ms at least), one build a frame and at most 40 ms of builds a frame; the session has 5000 ms and 100 attempts, and a single build over 150 ms gives the rest of the session back to the background worker. A build that loses the race to another thread costs nothing, a driver out-of-memory failure is retried once 30 frames later, a rejection is not tried again. The spend and denials are reset when the renderer shuts down. Separately, and by default with no switch and no 25 ms frame gate, the first draw into an off-screen target 640 px wide or more also builds its pipeline synchronously, bounded by the session budget, the denylist and the retry wait: the kit composition it writes happens once, and a skipped one is never drawn again. Settings > Advanced > Experiments sets it |
| `PES17_FIRSTDRAW_SYNC=0` | R | the kill switch for that first-draw build, which is on with the switch unset: `0` turns it off and the draw is skipped as it was before, with the diagnostics still recording the skip. It exists because the path is the only one that passes the cooldown, the frame cap and the breaker, so the session's 5000 ms budget is its only bound; a pre-release can be tested without it. An empty value reads as unset, so it stays on |
| `PES17_TRACE_SHADER_LOADS=1` | | each shader compiled at load and each the command stream loads, with its hash |
| `PES17_TRACE_DRAWS=<n>` | | describes n draw packets in full; `PES17_TRACE_DRAWS_AFTER=<presents>` starts later |
| `PES17_TRACE_FRAME=<n>` | | narrates n frames' render targets and resolves |
| `PES17_TRACE_RENDER_AFTER=<frames>` | | where the traces below start |
| `PES17_TRACE_PASSES=<n>` | | a frame's passes in order: target, colour mask, depth state, scissor |
| `PES17_TRACE_SHADER_VERTS=<hex>[,...]` | | for draws with those shaders: the first float constants, the fetch constants and the vertices they name |
| `PES17_RENDER=0` | | executes and counts the stream but draws nothing |
| `PES17_ONLY_SHADER=<hex>[,...]`, `PES17_SKIP_SHADER=<hex>[,...]` | | draws only, or all but, the draws using those shaders |
| `PES17_NO_CULL=1`, `PES17_NO_DEPTH_TEST=1` | | take culling or the depth test out of every pipeline |
| `PES17_NO_SHADOW=1` | | no shadow of guest memory: every draw copies its vertex data into the arena. It is 512 MB behind the arena, so Android sets it itself on a device of six gigabytes or less |
| `PES17_ADRENO_BC=hw\|dxt1` | | how much of the Snapdragon workaround applies when the driver's own BC sampling is on: `hw` keeps it entirely, `dxt1` keeps it and decodes only the BC1 family in software. Unset is every BC format in software, which is the default on Adreno ([textures.md](textures.md)) |
| `PES17_FORCE_BC_HW=1` | | on an Adreno device: leave BC sampling to the driver rather than the software decoder |
| `PES17_FORCE_BC_DECOMPRESS=1` | | decode every BC texture in software on any device, which is how a desktop driver is made to exercise the decoder the Snapdragon path uses |
| `PES17_RECORD_THREAD=0` | | makes the Vulkan calls on the ring consumer instead of the recorder thread |
| `PES17_TIME_RENDER=1` | | where the ring consumer's time goes, and how long it waits on the GPU |
| `PES17_TRACE_PACING=<file>` | | a timeline written at exit: the consumer's batches and swaps, the title's presents, and every guest thread's engine waits, kernel waits and sleeps with their callers |
| `PES17_STUTTERS=1` | | (at the console's pacing only, not under `PES17_FPS_LIMIT`) from the first 30 consecutive match frames on, logs `STUTTER` for every match frame 25 ms or more after the previous one (the match state comes from the title's `Match/...` procedure, not the draw-based world test), with what the renderer spent the gap on, and `DISPLAY` when a frame is held or dropped by the window; totals at exit. When play stops for a second it logs `STALL` with what every guest thread waits on and every thread's stack (Linux), once a stall. The pad's Y and `F7` log a `STUTTER MARK` |

## Textures, store and telemetry

| switch | effect |
|---|---|
| `PES17_BC_ASTC` | where the GPU samples ASTC 4x4 LDR and does not sample BC, BC1/BC2/BC3 are converted to ASTC 4x4 instead of RGBA8: a quarter of the memory and of the bytes staged. It is on by default on those devices; `PES17_BC1_ASTC` is the same switch under its older name, and setting either is the same as leaving it |
| `PES17_NO_BC_ASTC=1` | turns that conversion off, leaving the software decode to RGBA8. This is the side to use in an A/B of the conversion |
| `PES17_TEXTURE_STORE=<file>` | the file the converted textures are kept in between runs. The app sets `<internal files>/texture_store.bin`; unset leaves the store closed, and it is only written while BC to ASTC is on ([textures.md](textures.md)) |
| `PES17_TEXTURE_STORE_MB=<n>` | the store's cap, 1024 MB. It stops adding records past it; what is already there still reads back |
| `PES17_TEXTURE_TIMING=1` | per-texture conversion and decode time, in the log's `tex:` lines |
| `PES17_TELEMETRY=0` | turns off the once-a-second telemetry CSV. It is on by default in a build that has it |

The telemetry file is `telemetry.csv` in the shared base's `logs` folder,
beside `game.log`; the file it is rotated to is `telemetry.csv.1`. It is one row a
second, comma separated, after two comment lines and a row header:

```
# v1 ...
# resolved: texture_budget_mb=..., bc_astc=..., store=..., store_mb=..., msaa=..., scene_scale=..., fps_limit=..., hint=..., audio_burst=..., arena_mb=...
boot_ms,wall_ms,run_s,frames,ft_p50_us,ft_p95_us,ft_p99_us,ft_max_us,jank20,jank33,jank50,jank100,draws,presents,...
```

The first line names the format. `# resolved` is what the run settled on, so it
is where to look when the question is whether a switch arrived; the row header
names the columns. `frames` is a second's frames, `ft_*_us` are microseconds,
`draws` and `presents` are that second's counts, and the jank columns count
frames past 20, 33, 50 and 100 ms. A later build may add columns, so a reader
goes by the name and tolerates one that is absent; `tools/device_ab.sh` and
`tools/ab_window.sh` use `evict_n`, `evict_mb`, `au_missing`, `store_hit`,
`store_miss`, `thermal` and `armed` where the build writes them, and say a
column is absent rather than reading it as zero. `armed=0`, no rows, or no
`# resolved` line rejects the run.

## Frames and captures

| switch | effect |
|---|---|
| `PES17_DUMP_FRAMES=<dir>` | finished frames as PNM, every `PES17_DUMP_FRAME_EVERY` frames (600); `PES17_DUMP_FRAMES_AFTER_SECONDS` starts later, `PES17_DUMP_WORLD_FRAMES=1` keeps only frames that drew the world |
| `PES17_DUMP_TARGETS=1` | every colour surface beside the presented frame |
| `F7` | with the window open: marks a flash in the log. `PES17_FLASH_FRAMES=<n>` keeps the last n frames and writes them at each mark into `PES17_FLASH_DIR` (`diagnosis/flashes`). `PES17_FLASH_HUNT=1` (or `PES17_FLASH_DRAWS=1`) also writes every draw of the kept frames as `draws_rNNNNNN.txt`; `PES17_FLASH_HUNT=1` makes the pad's Y a mark and logs every texture drawn empty. `PES17_MARK_EMPTY=1` paints those magenta. `PES17_FLASH_MARK_AT=<seconds>` makes a mark nobody pressed. `tools/flash_hunt.sh` sets this up |
| `PES17_RENDERDOC=<seconds>[:<frames>]` | captures that many world frames (4) once the run is that old; `PES17_RENDERDOC_OUT` names the file prefix. RenderDoc must be injected before the Vulkan instance exists: run under `tools/capture_by_hand.sh` or `renderdoccmd capture` |
| `F10`, `F11` | with the window open: F10 captures the next four world frames; F11 captures every frame until pressed again (at most 120). The window runs a frame behind, so the picture in capture N was rendered in frame N-1 |
| validation | `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` enables the validation layer; its messages go to the log as `validation error:` / `validation warning:` lines, counted at exit. Add `VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT` for hazards between submissions |
