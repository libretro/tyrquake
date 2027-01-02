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
  size are set aside for a number of frames, not destroyed at once; with no
  room for more the frame is left out. `HL_UPSCALE_TOGGLE=N` and
  `HL_UPSCALE_RESIZE=N` with `tools/headless.c --upscale` check it.
- **A frame in flight still reads what it was given**, between frames as
  well. A texture goes, and its place in the descriptors is written to,
  only when the fence of the last frame that may read it has passed; what is
  a slot's own is written when its turn comes. Drivers here are done at once,
  so the test frontends count the GPU as a frame or two behind.
- **A skipped frame is an unseen one** (`scr_unseen`): what drawing moves
  on, the view on a stair or the console, is moved on, into the core's own
  buffers. The frames after it are those of a run that skipped none.
- **No clock on the wall.** The core asks no clock for the time, not
  the system's and not the frontend's: no `time()`, `clock()`,
  `gettimeofday`, performance counters or `get_time_usec`. The only
  time there is is what `retro_run` adds per frame (`host_frametime`,
  `realtime`), so a run is the same every time it is made. Timing a
  piece of code is done from outside, in `tools/`.
- **No `SET_SYSTEM_AV_INFO` unless the geometry or rate really changed.**

## Renderers

- **One rasteriser, seven devices.** `hw_render.c` builds the frame's
  draw list; `hw_vulkan.c`, `hw_gl.c`, `hw_d3d9.c`, `hw_d3d11.c`,
  `hw_d3d12.c`, `hw_deko3d.c` and `hw_metal.c` only carry it out. A feature goes into the shared file
  and the `hw_pipe_desc` table, so that every device gets it; a device
  file holds no game knowledge.
- **Motion vectors: depth for what stands still, a second draw for
  what moved.** The depth pass gives every pixel the camera's motion.
  An entity whose transform changed since the last view (`motion_id`
  on its `entity_t`) is drawn again into the motion image with
  `hw_draw_t.motion`; anything that draws a moving, depth-writing
  entity goes through `hw_motion_consts`. The draw reads the poses or
  the particles of the last frame beside this one's, so a limb, a
  recoil and a spark each have their own motion. A vector goes
  from where a thing is to where it was, as `libretro.h` has it; they are
  checked by what they predict (`tools/motion_check.py`), not by looking
  right. `HL_SHOW_MOTION=8` with
  `tools/headless.c --upscale` writes the motion image to look at.
- **Models live on the GPU.** Every pose of a level's alias models goes
  into one static buffer when the level loads; a draw names two of them
  and `hw_model.vert` blends, lights, projects and, for a shadow,
  flattens them. A particle is an instance, 16 bytes, where the API has
  instances (`hw_gpu_particles`), and four vertices where it has not;
  sprites arrive in world space (`hw_entity.h`). `hw_kernel.h` does a model on the CPU for fixed
  function OpenGL and for what does not fit; the two paths give the
  same picture, which `ci_render.sh` checks with `CORE_CPUPOSES`.
- **The level is listed per leaf, not per frame.** Its surfaces are
  grouped by texture and lightmap page when it loads; `hw_vis_update`
  lists the potentially visible ones, and their triangles, when the view
  enters another leaf. A frame copies the lists, takes out the surfaces
  a moving light reaches, and leaves clipping and back faces to the GPU.
- **deko3d is the console's memory, and its rules.** The library is the
  frontend's: every function of it used is in `DKR_LIBRARY` and weak. It
  ends the process when it cannot allocate or runs out of room for a
  command, so memory is allocated by the core and room made sure of
  first. The copy engine runs beside the 3D engine: a full barrier on both
  sides of a copy. `sh tools/deko3d/build.sh` builds the core and
  `tools/headless.c --deko3d` over a deko3d in software that checks this,
  for `ci_render.sh` (`CORE_DEKO3D`).
- **Metal is spoken to from C, and never waited for.** `hw_metal.c` sends
  Objective-C messages through `objc_msgSend`, cast to what each method
  is; there is no Objective-C file and the core links no Metal. It draws
  on the frontend's queue, where command buffers run in the order they
  were committed and keep what they use: no fence, nothing set aside,
  what is retired is released at once. A slot's memory is written again
  when its command buffer's `status` says completed, which is asked,
  never `waitUntilCompleted`. Every entry that can meet an autoreleased
  object has its own pool. The system may be macOS 10.11 or iOS 9: ask
  before using anything newer. `sh tools/metal/build.sh` builds the core
  and `tools/headless.c --metal` over a stand-in for Metal that holds it
  to these rules and Metal's own, and draws by running the shaders' AIR,
  for `ci_render.sh` (`CORE_METAL`); `.github/workflows/metal.yml` runs
  the core on a Mac (`tools/metal/mac_check.c`), which alone shows that
  Apple's Metal takes the AIR.
- **What is in the menu works on every renderer.** `ci_render.sh` sets each
  option on each of them and fails where the picture stays as it was; a
  new option goes into its table. Where the hardware has the real thing a
  software option stands in for, it is that: `dither_filter` is bilinear
  filtering, `d_mipscale` 0 no mipmaps (`hw_level_filter`, for textures
  with levels; every device has a sampler for each).
- **A shading option reaches every renderer.** `r_phongshading` is
  `hw_phong.frag` with the constants and the vertex shader of any model;
  coloured light is the tint of `R_AliasTint`, in software too. Fixed function OpenGL, which
  has no fragment shader, lights the vertices.
- **A run draws what it looks at.** `tools/headless.c --near N` has the
  core draw the frames of `--dump` and the N before each, and only play the
  others: a tenth of the time. A new check in `ci_render.sh` uses it unless
  every frame matters (validation of a whole demo, hashes, the upscaler's
  jitter).
- **Direct3D 9 is two devices.** Shader model 3 where all of it is there,
  else model 2 (`d9_shader_model`), never one of each. Model 2 has 64
  arithmetic instructions to a pixel (`hw_light.frag` takes 58), no
  instances, and may have 16-bit indices, no UBYTE4N and no repeating
  texture of an odd size; what stands in for each is in `hw_d3d9.c`.
  `sh tools/d3d9/build.sh` builds the Windows core and a frontend for it,
  which `ci_render.sh` runs under Wine (`CORE_D3D9`) once for each model,
  the second on a device that holds the core to all of that.
- **Direct3D 11 and 12 run here too**, under Wine and, for 12, vkd3d-proton
  (`sh tools/d3d11/build.sh`, `CORE_D3D11`, `CORE_D3D12`). Those let pass
  what Windows does not, so the frontends there check it: every shader's
  checksum, calls on the context without having it, a target that the draw
  reads, barriers from the state a resource is really in. What dies under Wine
  outside of Windows code ends with 0: `tools/wine_run.sh` makes that a
  failure.
- **An effect on the finished view is a draw with `HW_DRAW_GRAB`.** The
  device copies the picture into a texture and the shared file draws it
  back, as `hw_dispatch_warp` does under water; no device knows why. Not
  with an upscaler, whose depth and motion would not have the effect.
- **Moving lights are the fragment shader's** (`hw_light.frag`), up to
  four a draw; only surfaces one reaches are drawn with it. The
  lightmap atlas changes when a light style does. What needs more than
  four, and fixed function OpenGL, gets them in the lightmap.
- **Shaders ship as bytecode.** One GLSL source per stage in
  `common/shaders/src`, compiled offline by `tools/shaders_regen.sh`
  into SPIR-V, DXBC, DXIL, DKSH and AIR headers, the DKSH a set for the
  Switch and one for the Switch 2. Metal's is AIR, the Apple Intermediate
  Representation, made of the SPIR-V by `tools/gen_air.py`: no Metal
  shading language anywhere, and a construct the GLSL newly uses has to be
  taught to that script. Direct3D 9's are made by `tools/gen_d3d9.py`,
  for shader model 3 and for 2 in one header, and `--check` fails where one
  is older than its GLSL. The core links no shader compiler
  and translates nothing at run time. Regenerate and commit the headers
  in the change that edits a source.
- **The software renderer is the reference.** The compute renderer
  (`hw_compute.c`, on Vulkan and Direct3D 12) is compared against it pixel
  for pixel; a threaded or GPU path that changes the software image is a
  defect.  Its shaders do the software renderer's own arithmetic, whole
  steps between the same points.  For an upscaler its view is moved by a part
  of a pixel (`R_CenterView`), and what it draws of an entity carries that
  one's number in the picture's bits 8 to 15, by which `cs_motion.frag` finds
  out where it was (`GpuMotion_*`); `tools/motion_same.py` holds that against
  the rasteriser's motion.  A triangle of a model in another pose has a way of
  its own on top (`d_polyset_bend`; Half-Life's by the bones of the last view,
  `R_StudioKeep`, which the rasteriser goes by as well), and particles share numbers by the way
  they go (`GpuMotion_Way`); one that light comes through goes its way where it
  hides half of what is behind it.  So do sprites and
  glass (`HW_DRAW_CUT`).  What only the client knows of has a `motion_id` from
  `MOTION_OWN` on.  The sky goes along with the eye
  (`hw_motion_sky`, `MOTION_SKY`), whatever its surfaces do.  Under water the
  compute renderer's picture ripples as it is shown (`drawn_at`), and
  `cs_motion.frag` goes back through that, then and now.  Where light comes through what is seen, a mask
  says so (`HW_DRAW_THROUGH`, `hw_mask.frag`; bit 15 of the compute renderer's
  words, `cs_mask.frag`), which is there in every frame that an upscaler takes.
  What is over the view stays (`HW_STAYS`,
  `hw_still.frag`).  All of the picture is moved by each frame's part of a
  pixel, what is over the view as well (`hw_layer.frag`, `cs_final.inc`), or it
  shakes; and what stands still has no motion at all, which takes doubles from
  eye to eye (`hw_from_eye_to_eye`): `tools/still_check.py`.  The compute renderer's models
  are filled from where their corners really are for that (`D_PolysetFine`), and
  from whole pixels, as the software renderer's, where there is no upscaler.  Its size stays the core option's.  An eye
  that leapt (`GpuMotion_Leapt`: a teleporter, a saved game) has no last view,
  in both renderers.  How much
  sharper the textures are to be (`hw_sharpness`) is the rasteriser's samplers'
  to see to, and here the mip level's, for as long as the surface cache and
  what a frame may send have room.
- **The compute renderer fills the view on the GPU** (`gpu_walls.c`,
  `cs_spans.comp`): the CPU finds out what is seen where and hands over the
  spans.  Whatever still draws over the view on the CPU, or reads it or its
  Z, calls `GpuWalls_Wanted()` first: the CPU then draws that frame after
  all, and the next few. Each such place is work left to move over, and so
  is a list that a picture of 1920x1200 is too much for.  Models are handed
  over as the rows of their triangles (`GpuRows_*`, `cs_models.comp`).  What
  the CPU draws of them need not ask: it is drawn into an empty depth buffer
  and handed over as pixels with their depth (`GpuPixels_Begin`, `cs_pixels.comp`), and so is
  what a shadow darkens or anything that is seen through lays over what is
  there (`GpuPixels_Put`): that never reads the view on the CPU.
- **`vid.buffer` is a layer over that view.** What draws the status bar, the
  menu or the console there says which rows (`GpuWalls_Over`), or they are
  not sent.
- **No picture depends on which thread comes first.** A compute pass that
  tests the Z and then stores a colour does two things: a pixel is in one
  dispatch once, and there is a barrier between any two.
- **No name the Windows headers take.** `near`, `far`, `huge`, `small`,
  `interface`, `pascal`, `cdecl` are defined away there (`int i, near;`
  broke every Windows build), and short common words such as `top` are
  not safe with MSVC 2005 either: name a variable for what it holds.
  `tools/msvc_macro_check.py` fails on the first list, and a change is
  built for Windows (MinGW, both widths) after its last edit, not
  before it.
- **Core options are described in a sentence or two.**

- **A texture with holes (`{`) is `SURF_DRAWFENCE`.** The software
  renderer draws those surfaces in a pass of their own (`r_renderpass` 3)
  after the opaque world, by texel and with the Z tested and written.

## Half-Life levels

- **Told apart once, at load.** `common/halflife.c` makes a version 30
  level's textures, light and hulls into what Quake's are, so that no
  renderer knows of them; `model_t.halflife` is asked by the server alone.
- **Half-Life's own files are its own.** `gfx.wad`, the palette and the
  settings of a Half-Life directory have Quake's names and are not taken for
  Quake's (`COM_NotHere`); without Quake, `common/standin.c` makes what the
  engine needs. Nothing is written into it but `tyrquake/`.
- **Nothing from Half-Life's SDK, nor from Xash3D.** The one's licence does
  not go with the GPL, the other's is version 3. What they do may be looked
  up; what is written here is ours.

## Half-Life's game

- **The library runs in `common/hl_x86.c`, on every machine.** The discs
  have a `hl.dll` for 32 bit Windows and nothing else; it is loaded into a
  block of memory of ours (`hl_guest.c`) and interpreted. Nothing in it can
  reach outside that block: every address goes through `HL_At` or the
  interpreter's own reads and writes. Never `dlopen` one.
- **What goes over the border is an `hl_ref_t`,** a 32 bit offset, never a
  pointer. `hl_api.h` has what both sides read; sizes are checked when it
  is compiled. Entities are reached by `EV1`, `EV2` and `EV3`: where the
  three lie differs between interface 140 (Half-Life 1.1) and 138 (Blue
  Shift, Opposing Force), and 138 leaves the player's movement to the
  engine (`hl_move.c`).
- **A library that goes wrong ends the game, not the core:** an unknown
  instruction, an address outside, or more jumps in one call than
  `X86_JUMPS`. A bad file is a console message.
- **A think may take longer than a frame.** One that does is left where it is
  (`x86_park`) and gone on with a slice at a time by `HL_GuestGoOn`, with no
  time going by for the level: a level without a `.nod` has the library make
  the ways through it. Nothing else of the library's runs by itself until
  then, and nothing is saved, but a save state has it as it stands
  (`HL_ParkState`). What it makes is kept as `maps/graphs/<level>.paths` in
  the save directory, under the sum of the level's file.
- **A disc is a directory.** `common/disc.c` stands between the frontend's
  files and the core: `disc:/valve/...` is the image, its setup program's
  streams included (Wise's deflate, or LHA's for Quake's CD: `common/lha.c`). A large one is indexed at load and read from the
  nearest point of the index; a small one is unpacked when it is opened.
  The game on a disc and the same game installed must draw the same.
- **The original decides, not what would be tidier.** The rules in
  `hl_phys.c` and `hl_world.c` were checked call for call against the
  original server with the same game library, frame times, random numbers and
  player input: a player who is dead is still seen, a step refused leaves
  whom it met in `trace_ent`, a hull trace sums in double and rounds when it
  stores. `Rules()` in `tools/halflife_game.c` holds some of them.
- `tools/halflife_game.c` is a library for the tests, with
  `tools/halflife_kernel.c`'s sums; `tools/halflife_disc.py` puts it on a
  disc. No file of Half-Life's goes into this repository. A call or an
  instruction that is added is used there too.
- **Its pictures keep their colours on the GPU.** `HL_KeepOwn` holds a
  picture's own palette under the pointer to its Quake-coloured bytes and
  the hardware renderers ask `HL_Own` for it.
- **In software a level has its own 256 colours** (`hl_palette.c`), made at
  its load of what is seen in it. A byte of the picture is a colour of
  `view_palette`; what is a colour of the game's palette (2D, particles) goes
  through `view_map`, and what blends asks `palmap2`. A texture and a skin
  keep their own bytes there and have a table to the palette for each light
  (`HL_Lights`), in the place of the colormap.
- **Its light is its own.** A texture is lit up to its own colours and no
  further, by the curves in `halflife.c` (`hl_light`, `HL_ModelLight`,
  `HL_BendPalette`): what makes a surface's light, a model's or a picture's
  colours for Half-Life goes through them, and Quake's never does.
  `r_hl_light 0` lights it as Quake is, which is how the suite lays the same
  level of both beside each other.
- **Nothing of Quake's is seen in it.** Where its library is there,
  `common/standin.c` gives the menus, the console's back, the settings and
  the palette even with Quake beside it, and `common/hl_font.c` the letters:
  the two sorts of `GFX.WAD`, each letter as wide as it is. A line is written
  as a line (`Draw_StringScaled`, `HL_FontLine`), never letter by letter at 8
  pixels, and what comes behind it asks how wide it was (`M_TextWidth`).
- **What is added is added.** Glows and beams go through `HW_PIPE_ADD`, or
  `SPRITE_ADD` in software, and what is shown over the view through
  `HW_PIPE_2D_ADD`; laid over by their alpha they are dull lines.
- **Nothing that is seen asks the mixer.** Run-ahead's second core has no
  sound: a mouth moves by the time since the word began (`HL_Mouth`).
- **What the library does not say is in the state by hand.** Its memory is
  saved whole (`HL_GameState`); what is kept beside it (`HL_HudState`,
  the decals) has a function of its own there, or run-ahead shows
  it wrong.

- **Among several, one console has the game** (`common/hl_net.c`, over
  Quake's datagrams). Who joins has the same library but runs none of its
  level: he is sent every entity he can see, once a frame, as the difference
  from how the level began, and nothing needs what came before. What must
  arrive (messages, names) goes the reliable way.
- **His own moves he makes himself**, by the library's `pm_move` through
  `HL_MovePlayer`, the same function the host uses, and again from each
  answer. `hl_where` counts how many the game did not agree with: 0, but for
  being put somewhere. Anything `HL_MovePlayer` reads has to be in `net_own`.
- **He shoots at what he sees.** That is where the others were a while ago,
  so for `player_postthink` the host puts them back there (`HL_NetPutBack`,
  half a second at most; `sv_unlag 0` does not) and forth again. What is read
  of the others while a weapon fires is of then.
- **Numbers begin again with each level,** so what is sent once says which
  level it is of (`HS_OF`, and in `HC_MOVE`): a late one would else stand
  for the newest.
- **The player is `HL_ME`, not entity 1,** wherever something is drawn,
  heard or shown; `HL_PLAYER` is who has the game.
- **An online service that is no more is answered for as what it is:**
  Opposing Force's asks for WON are all told that they failed, and the
  library makes a local game of it.

## Hexen II

- **Its own server and program, one renderer.** `common/h2_*.c` come from
  uHexen2 (GPL): `h2_progs.c` and `h2_cmds.c` run its program, `h2_world.c`
  and `h2_phys.c` move things, `h2_server.c` begins levels. They keep the
  shape of what they come from, so that the two can be laid side by side;
  what they share a name with has `H2_` before it, and so have the limits:
  `MAX_EDICTS` is Quake's and is not `H2_MAX_EDICTS`.
- **There is no line between server and client.** `h2_client.c` reads the
  edicts where they are, and the few messages where they were written.
- **`hexen2_game`** says that the directory is Hexen II's, `H2_Active()` that
  a level of it is played. `r_tinttab` is there for its translucency and is
  what a renderer asks for.
- **Water is seen through by its texture's name** (`R_IsOwnWater`), at what
  `r_overtab` comes to, in levels whose visibility goes through it: it takes
  the two passes of liquid blend and not its search for more leaves.
  `r_transwater 0` has it solid.
- The levels of a hub that were left are kept in memory, packed, and are in a
  save state; a new variable that outlives a frame goes into the `H2_*State`
  of its file.
- `tools/hexen2_game.py` puts a small game together for the tests, its
  program too. No file of Hexen II's goes into this repository.

## Sound

- **There is no CD drive, only its files.** `cd play` and `cd loop`, the `sounds`
  of a Half-Life level and `svc_cdtrack` all ask `common/bgmusic.c` for a
  track: `music/trackNN`, or the name it has in Half-Life's `media/`. They may
  lie in the game's directory of the saves too, as an `.iso` holds none.
- **MIDI is played here, from no recordings.** `common/snd_midi.c` is a codec
  like the others: it reads the tune, and makes its sound at the output rate
  when it is asked for frames. Its instruments are SoundFont regions, of a
  font or of `common/midi_bank.c`, which works them out from a few numbers;
  they are made while the level loads (`BGM_Prepare`), only those that the
  tune plays, and kept. Its measure is FluidSynth with the same font and its
  effects off. `tools/midi_test.py` is what the tests play and hear.
- **Faster than the code it replaced, measured.** The sound is run once
  a frame with nothing of it in the cache. A change to it is measured
  against the build before it on a demo, in instructions (`valgrind
  --tool=callgrind`, `S_Update` plus `S_Render`), in cache and branch
  misses (`--cache-sim=yes --branch-sim=yes`) and in time, and is not
  delivered slower in any of the three. Instructions alone mislead: the
  time is mostly memory.
- **One mix, one bus.** `S_Render` adds every voice to one bus of 32 bit
  integers and the bus leaves in one pass, as 16 bit or as floats. No
  output ring, no play cursor, no queue of converted music: do not add a
  buffer between a source and the bus. Floats are made only for a frame
  that the limiter has to work on or that has music in it.
- **A sound is resampled once, at load.** To 16 bit at the output rate,
  from the file where the pack has it (`S_LoadSound`); a voice is then a
  multiply and an add (`common/snd_kernel.h`). Sounds are loaded when a
  level is, not while it plays. Do not resample in the mixing loop: at a
  rate that is not a whole multiple of the file's it costs several times
  the mix itself.
- **Small heaps are the exception, and only they.** At the output rate
  a level's sounds are eight times their files; GameCube's heap is
  8 MB. Under `SND_SMALL_HEAP` (`common/sound.h`: GameCube, Wii, Xbox)
  the cache has the files' samples and a voice's part of a frame is
  made into one fixed window (`sndk_window`) before the same mix loop.
  It is made of straight lines from one of the file's samples to the
  next, which is all there is time for in a frame; the others have at
  load the curve through four of them (`sndk_resample`), which keeps what
  is high in a sound. The two are close (`ci_render.sh` with
  `CORE_SMALLHEAP`), and no other platform pays for it.
- **Touch little.** A voice that is not heard is not visited
  (`channel_t.seen`); `S_Render` goes through `snd_heard` only; a static
  sound out of range is passed by on `snd_cull`. A voice's samples are
  asked for (`SNDK_FETCH`) before the loop that reads them. Tables the
  loops read every frame stay small. What is passed by keeps what it
  had: a static sound that others of its kind were added to is gone
  through again the frame after (`snd_live`), or their volume adds up.
- **Loops in whole steps.** The mixer's loops are written for SSE2 and
  NEON and plainly, the plain one being the reference
  (`tools/snd_kernel_test.c` holds the others to it). A frame's length is
  rounded up to a step (`SNDK_ROUND`) where the buffers have room past
  their end, so that nothing is left over to do a sample at a time; keep
  that room (`SND_BUS_SLACK`, `SND_CACHE_PAD`, `AUDIO_OUT_SLACK`). No
  AVX: a burst this short is no faster for it.
- **No audio is given up.** It goes to the frontend before the frame's
  picture. What the frontend does not take in a call is kept
  (`audio_carry_*` in `libretro.c`) and offered first the next frame;
  `HL_AUDIO_LUMPY=1` with `tools/headless.c` checks it.
- **What blocks comes after silence.** `Audio_Rest` before a level's files
  are read: the frontend may run out of sound there, and is not to be cut
  off in the middle of a wave.
- **Loudness is levelled, then limited.** Effects add up to several
  times full scale for seconds on end. A slow level under the limiter
  takes that up (down in a tenth of a second, back over seconds) and the
  limiter is left the peaks: a limiter alone pumps everything quieter
  around every shot. Neither clips, and neither moves in a step. The
  level is part of every voice's gain, not a pass of its own. The
  limiter looks a millisecond ahead, so a peak among the frames kept
  back has to be found in the frame before it leaves (`S_Finish`).
- **Nothing may step.** Gains move across the frame; a voice that
  starts, ends or is cut hands the step it would leave to
  `S_BusStep`/`S_Release` (the music to `S_AddStep`); the sum is held
  under full scale by the limiter in `S_Finish`, never clamped. A gain
  is one part in 2048, not one in 255, and the 16 bit output is rounded
  and dithered, not truncated.

## Save states

`common/savestate.c` says what a state is made of; its header comment has
the reasons.

- **Every variable that outlives a frame is in it, or is there on purpose
  not.** Each file has one `*_State` function over its own variables, used
  for saving and loading alike. A new `static` that the next frame reads
  goes into the file's; what is the frontend's, the sound output's or the
  picture's does not. A changed layout takes a new `STATE_VERSION`.
- **Nothing in a state is trusted, and none of it is a pointer or the size
  of a structure.** An index or a count goes through `State_Range`. Words
  are little-endian, so that a state goes from one machine to another.
- **Nothing is found out by drawing.** With run-ahead the frames that count
  are not drawn: what a menu waits for is asked in `M_Frame`.
- **The size is constant** (`CORE_STATE_KB`): a frontend asks for it once.
- **Random numbers come from `Q_rand()`**, whose state is saved.
- **A frame nobody sees or hears changes the game and nothing else**
  (`RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE`): nothing is drawn, and
  music is not started, stopped or moved on.
- `tools/ci_render.sh` compares run-ahead with a plain run, picture for
  picture and sample for sample, and loads states over other levels, from
  the other byte order, and damaged.

## One game after another

The core may stay loaded from one game to the next: it is linked into its
frontend on the consoles, and not every system lets go of a library.

- **A game begins as if it were the first.** `Host_Shutdown` has each file
  put its variables back as they were compiled (`common/forget.h`). A new
  `static` that is read before a game has set it is cleared there, and so
  is any pointer into the heap, which is freed behind it. One inside a
  function cannot be reached: it goes to the top of the file.
- **What is not the heap's is given back**: memory, files, sockets.
- `tools/ci_render.sh` plays each game behind each other one and compares
  every frame and sample with the game alone (`headless --before`).

## Memory

- **`Sys_Error` comes back.** It logs and returns, so the line after it
  runs: follow it with a `return` of something the caller can check.
  `Hunk_Alloc` and `Cache_Alloc` return NULL when there is not enough;
  a caller goes without (`tools/zone_test.c`). With a frame or command
  running, `Hunk_Alloc` running out ends the game in progress through
  `Host_Error` (`Host_OutOfMemory`) and the core runs on.
- **A check on a file must stop the load.** A loader that reports and
  goes on uses the numbers it has just refused. In the model loaders
  report with `Mod_Error` (it ends the load in `Mod_LoadModel`); in the
  server's code with `SV_Error`, which is `Host_Error` there; what the
  client reads from a server or a demo likewise ends with `Host_Error`.
  Never a bare `Sys_Error` followed by more work: return, or end the
  game. `ci_render.sh` runs some two
  hundred damaged files (`tools/damaged_files.py`); add the file kind
  when adding a loader.
- **Tables are sized by what they hold.** `MAX_QPATH` is 64: every
  model, sound, picture and pack entry has a name of that size, and
  with the host's path length there instead they were megabytes. A
  buffer for a host path or any other string takes `MAX_OSPATH`.
- **Big-endian is built and run.** The consoles with the smallest
  heaps are big-endian. CI builds the whole core for PowerPC Linux
  (`-DMSB_FIRST`), runs it under qemu and compares its picture and
  sound with the core's (`ci_render.sh`, `CORE_BIGENDIAN`).
- **Small heaps are built and run.** GameCube has 8 MB. CI builds the
  core with `-DHW_DOL -DHUNK_TEST_MB=8` and starts a new game in it
  (`ci_render.sh`, `CORE_SMALLHEAP`); what is sized by a compile-time
  maximum (`SV_EDICTS`) has to fit there.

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
  later at the earliest, and over the network when it likes: a connection is
  made over the frames that follow (`Datagram_ConnectPoll`), never in a loop.
  What comes over the cable is there for one frame, so whoever waits for
  something looks every frame.
- **A session's consoles are saved and loaded together,** and what is on the
  cable with them, by the frontend. So a state has only what this end knows:
  the port's tick and sockets (`Link_State`), its connections
  (`NET_State`), and on a console that has joined, all that the server said
  until the level was there (`CL_SignonState`), by which it comes into that
  level again from anywhere. Over UDP there is no state: the other end
  cannot be taken back. One console without a state turns run-ahead off for
  all. In Half-Life (`HL_NetGameState`) who has the game keeps what each
  has been sent and where all were, who has joined what he has been sent and
  the moves he made himself; the library's memory is in both, whole.
- **Addresses are indexes on the bus.** They hold only while the bus's
  membership does; when it changes, every connection over the cable ends.
- **The cable is on every platform.** `net_dgrm.c` and `net_link.c` know
  nothing of sockets and are always built; a platform without a network
  (`HAVE_NETWORKING=0`, `net_none.c`) has the cable as its one LAN
  driver. CI builds that way too and plays a game over it.
- **Check with `tools/linktest.c`** (run by `tools/ci_render.sh`): two
  to four instances of the core on libretro-common's link bus, host and
  join, the cable pulled and put back, datagrams damaged, lost and late
  (`--damage`, `--loss`, `--lag`), the session run ahead, gone back and
  put into another run (`--ahead`, `--again`, `--save`, `--load`),
  failing on any breach the bus
  counts. `libretro-common/link/link_bus.c`
  is there for that tool alone and is not built into the core.

