# AGENTS.md

Instructions for anyone, human or agent, changing this core. Read the
section that covers the code you touch before touching it.

## C89

- **Everything is C89 that MSVC compiles.** Declarations at the top of a
  block, `/* */` comments only, no designated initializers, compound
  literals or VLAs. New files pass
  `-std=c89 -ansi -pedantic -Werror=pedantic
  -Werror=declaration-after-statement -Wno-long-long -Wno-variadic-macros`
  (the vendored Vulkan headers go in with `-isystem`).
  A macro parameter is never spelled like a number's suffix (`f`, `u`,
  `l`, `e`): MSVC 2005 and 2010 replace it inside `1.0f` too.
  `tools/msvc_macro_check.py` looks for it and CI runs it.
- **Frames stay small.** A function's stack frame is 4 KiB at most; big
  scratch is file-static.
- **No `abort()`, `exit()`, `fprintf` or `stderr`.** Report through
  `log_cb` and carry on.
- **The Makefile tracks no headers.** After changing a header or a
  generated shader header, `make clean` and delete the objects, or the
  build links stale code.

## The draw path

The draw path is everything `retro_run` reaches while a level plays.

- **Nothing is compiled on it.** Pipelines, shaders and programs are
  built when the context is created, never at a draw's first use.
- **Nothing is allocated on it.** Buffers, textures and tables are sized
  and made at start or when a level loads (`hw_level_build`,
  `hw_preload`) and reused. A texture whose contents change is written
  again in place.
- **Nothing blocks.** `retro_run` returns promptly: no sleeps, no waits
  for the GPU to go idle, no fences waited on. A frame's resources are
  released through the renderer's own frame slots once that slot's
  fence has signalled; a slot still busy means the frame is skipped.
  `tools/headless.c` fails any run in which the core waits for the GPU
  inside `retro_run`, and `HL_BUSY_FENCE=N` checks the skipped frame.
- **The frontend's sync index is not a frame counter.** With threaded
  video it is the video thread's frame, not the core's: a renderer
  keeps its own ring and fences, and takes `lock_queue` for every
  submit and wait. `HL_STUCK_SYNC=1` with `tools/headless.c` checks it.
- **What was handed to the frontend outlives the frame.** It may still
  be showing a frame, or feeding its depth and motion vectors to an
  upscaler, when the next one starts. Targets replaced on a change of
  size are set aside for a number of frames, not destroyed at once.
  `HL_UPSCALE_TOGGLE=N` with `tools/headless.c --upscale` checks it.
- **No clock on the wall.** The core asks no clock for the time, not
  the system's and not the frontend's: no `time()`, `clock()`,
  `gettimeofday`, performance counters or `get_time_usec`. The only
  time there is is what `retro_run` adds per frame (`host_frametime`,
  `realtime`), so a run is the same every time it is made. Timing a
  piece of code is done from outside, in `tools/`.
- **No `SET_SYSTEM_AV_INFO` unless the geometry or rate really changed.**

## Renderers

- **One rasteriser, five devices.** `hw_render.c` builds the frame's
  draw list; `hw_vulkan.c`, `hw_gl.c`, `hw_d3d9.c`, `hw_d3d11.c` and
  `hw_d3d12.c` only carry it out. A feature goes into the shared file
  and the `hw_pipe_desc` table, so that every device gets it; a device
  file holds no game knowledge.
- **Motion vectors: depth for what stands still, a second draw for
  what moved.** The depth pass gives every pixel the camera's motion.
  An entity whose transform changed since the last view (`motion_id`
  on its `entity_t`) is drawn again into the motion image with
  `hw_draw_t.motion`; anything that draws a moving, depth-writing
  entity goes through `hw_motion_consts`. `HL_SHOW_MOTION=8` with
  `tools/headless.c --upscale` writes the motion image to look at.
- **Entities arrive projected.** Alias models, sprites, particles and
  shadows come out of the software front end in screen space; the world
  is drawn from the level's static vertex buffer. Keep it that way: it
  is what makes tessellation, lerping and clipping the same everywhere.
- **Shaders ship as bytecode.** One GLSL source per stage in
  `common/shaders/src`, compiled offline by `tools/shaders_regen.sh`
  into SPIR-V, DXBC and DXIL headers. The core links no shader compiler
  and translates nothing at run time. Regenerate and commit the headers
  in the change that edits a source.
- **The software renderer is the reference.** The Vulkan compute
  renderer is compared against it pixel for pixel; a threaded or GPU
  path that changes the software image is a defect.
- **Core options are described in a sentence or two.**

## Sound

- **One mix, one buffer.** `S_Render` mixes a video frame's samples
  straight into the float buffer the frontend is handed. No output
  ring, no play cursor, no paint buffer, no queue of converted music:
  do not add a buffer between a source and that one. The only samples
  ever moved are the millisecond kept back for the limiter to see ahead.
- **Samples are read where the file has them.** A sound's 8 or 16 bit
  samples are borrowed from the mapped pack (or its file is cached as it
  is) and resampled as they are mixed, `common/snd_kernel.h`. Nothing is
  converted, widened or resampled at load, and nothing is allocated
  while a level plays.
- **No audio is given up.** It goes to the frontend before the frame's
  picture. What the frontend does not take in a call is kept
  (`audio_carry_*` in `libretro.c`) and offered first the next frame;
  `HL_AUDIO_LUMPY=1` with `tools/headless.c` checks it.
- **Loudness is levelled, then limited.** Effects add up to several
  times full scale for seconds on end. A slow level under the limiter
  takes that up (down in a tenth of a second, back over seconds) and the
  limiter is left the peaks: a limiter alone pumps everything quieter
  around every shot. Neither clips, and neither moves in a step.
- **Nothing may step.** Gains move across the frame; a voice that
  starts, ends or is cut hands the step it would leave to
  `S_AddStep`/`S_Release`; the sum is held under full scale by the
  limiter in `S_Finish`, never clamped. Volumes and positions keep their
  fractions: no rounding to 8 bit steps, and the 16 bit output is
  rounded and dithered, not truncated.
- **The plain loop is the reference.** A vector loop in
  `snd_kernel.h` must give what `sndk_plain8/16` gives;
  `tools/snd_kernel_test.c` checks it, on NEON too under an emulator.

## libretro-common

- **A plain copy of RetroArch's `libretro-common/`**, never the
  standalone repository, and only the files this core builds or
  includes.
- **Never edited here.** What the core needs differently goes in the
  core's own files.

## Checks before a change is delivered

- Linux and MinGW builds, from clean.
- `sh tools/ci_render.sh <core> <dir with id1/pak0.pak>`: the software
  renderer, the Vulkan rasteriser and the compute renderer (lavapipe,
  validation layer on, no message allowed) and OpenGL in each profile.
  `.github/workflows/renderers.yml` runs the same on every push.
- A renderer or sound bug that is fixed gets a line in
  `tools/ci_render.sh` that fails on the code before the fix.
- ASan, UBSan and LeakSan over the same runs.
- The patch applies with `git am --keep-cr` on a fresh clone.

## Link cable

`common/net_link.c` carries Quake's datagrams over the frontend's link bus
(`RETRO_ENVIRONMENT_GET_LINK_INTERFACE`) as a LAN driver under the datagram
driver, beside UDP. Its header comment gives the wire format of protocol id
`quake-dgram`; a change to that format takes a new id.

- **A frame is a tick.** Everything a frame sends is stamped at its end,
  and the port promises a frame ahead, so between consoles of one frame
  rate no advance waits for the peer. Nothing is sent or received outside
  `Link_FrameBegin` .. `Link_FrameEnd`, and every `retro_run` makes both.
- **Nothing waits for an answer.** A reply over the cable arrives a frame
  later at the earliest: a connection is made over the frames that follow
  (`net_landriver_t.deferred`, `Datagram_ConnectPoll`), never in a loop.
- **Addresses are indexes on the bus.** They hold only while the bus's
  membership does; when it changes, every connection over the cable ends.
- **The cable is on every platform.** `net_dgrm.c` and `net_link.c` know
  nothing of sockets and are always built; a platform without a network
  (`HAVE_NETWORKING=0`, `net_none.c`) has the cable as its one LAN
  driver. CI builds that way too and plays a game over it.
- **Check with `tools/linktest.c`** (run by `tools/ci_render.sh`): two
  to four instances of the core on libretro-common's link bus, host and
  join, the cable pulled and put back, failing on any breach the bus
  counts. `libretro-common/link/link_bus.c`
  is there for that tool alone and is not built into the core.

