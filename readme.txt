--------------------
 TyrQuake (libretro)
--------------------

A libretro core for Quake and its mission packs, based on TyrQuake 0.62
by Kevin Shanahan (aka. Tyrann) -- http://disenchant.net

TyrQuake is a conservative branch of the original Quake source code:
it keeps the look and feel of the id Software originals while fixing
bugs and adding carefully-scoped enhancements. This libretro port turns
it into a core that runs inside RetroArch and other libretro frontends,
with renderer, video, audio and input features layered on top of the
faithful base engine.


Loading content
---------------
- Load a .pak file (e.g. id1/pak0.pak) from a Quake data directory.
  The full directory layout around the pak is used, so custom content
  in the same game directory is picked up as usual.
- The Quake CD can be loaded as it is: the .cue sheet of its .bin, or an
  .iso of its data. The game is played out of the setup program that it is
  packed in, nothing is installed, and the music is the disc's (.cue). A
  directory "id1" beside the image goes before what is on the disc.
- Mission packs are detected automatically from the content path:
    * "hipnotic" -> Scourge of Armagon  (-hipnotic)
    * "rogue"    -> Dissolution of Eternity (-rogue)
    * "quoth"    -> Quoth (-quoth)
- Any other (non-id1) game directory is launched as a mod via -game,
  so total conversions and standalone mods work by loading their pak
  from inside their own directory.
- Shareware, registered and mod paks are all supported.
- A level's own file can be loaded too (maps/name.bsp inside a game
  directory): the game starts in that level.


Half-Life
---------
Half-Life and Blue Shift can be played, from their discs or installed:

- From a disc: load the disc's image (.iso, or the .cue sheet of a .bin).
  What its setup program has packed is read out of it as it is needed;
  nothing is written but saved games. Blue Shift's disc has all it needs.
  Opposing Force needs the Half-Life disc's image, or the "valve" directory,
  beside its own.
- Installed: load valve/pak0.pak, or bshift/pak0.pak with "valve" beside
  it if there is one. Quake's files are not needed for either, and are not
  used if "id1" is beside them: menus, console and messages are in
  Half-Life's own lettering.
- A file in a directory of the game's name beside a disc's image (such as
  valve/skill.cfg) goes before the disc's.

The game's own library (dlls/hl.dll, for 32 bit Windows) runs in an
interpreter, the same on every little-endian system. "New game" in the menu
has the difficulties and the hazard course; saving and loading work from
the menu, with F6 and F9 and at the game's own autosaves. The usual pad:
fire R2, second fire L2, jump B, use A, reload X, flashlight Y, duck L,
weapons R and Select; R3 looks ahead, and in multiplayer shows the score.

"r_hl_light 0" in the console lights the next level as Quake's are, brighter
than Half-Life has them.

The software renderer makes 256 colours for each level out of its own.
"r_coloredlight 1" gives it Half-Life's coloured light too.

Up to 16 can play against each other: Half-Life's deathmatch, Opposing
Force's, and Blue Shift's own weapons and hands in Half-Life's levels. One
begins a game under Multiplayer, the others join it there, over the network
or RetroArch's link cable. All need this core, the same game and the same
level; Half-Life's own servers and programs speak another language.
"mapcycle.txt" says which level follows, T is for talking, Tab shows the
score. In team play the teams are who looks alike (Setup, "You look like"):
soldiers and scientists, or what "mp_teamlist" names. There are no saved
games in it; save states and run-ahead work over the link cable.

Known limits: Opposing Force's disc has a library that looks for the original
disc in a drive and ends the game without it.

A level's own file (valve/maps/name.bsp) can be loaded too. A level of a mod
that has no library is played with Quake's rules, as far as the two games
agree. Not in the builds for consoles with little memory.

Most levels made by fans come without the paths their monsters walk by. They
are made the first time such a level is played, which takes from a second to
some minutes with a note on the screen, and kept in the save directory.


Hexen II
--------
Load data1/pak0.pak, or portals/pak3.pak for Portal of Praevus with "data1"
beside "portals", or the image of a disc that has these directories on it
(.iso, or the .cue sheet of a .bin); the mission pack's disc needs the game's,
or its "data1" directory, beside its own. The demo's files work too. Keep progs.dat, strings.txt and the
other loose files with the packs.

One player, all classes, with hubs, saved games and save states. The usual
pad: attack R2, jump B, use the chosen item A, choose items X, crouch L,
weapons R and L2, statistics Y, puzzle pieces Select. "+infoplaque" can be bound to a key
for the objectives of the mission pack.

The music is the disc's when a .cue sheet is loaded, or else what is in
data1/music: tracks (track02.ogg and so on), or files that have the tunes'
names (casa1.ogg). Where there are none the game's MIDI tunes are played: with
the instruments of a SoundFont, which is "midi/soundfont.sf2" in data1 or else
the first .sf2 file in the frontend's system directory, or with the core's own
where there is no such file.

Water is seen through where the game has it so; "r_transwater 0" has it solid.

Known limits: no network game. Not in the builds for consoles with little memory.


Renderer backends
-----------------
- Software renderer: the classic 8-bit palettized span rasterizer,
  extended well beyond the original (see "Rendering features" below).
  Output is RGB565.
- Vulkan hardware renderer (optional, RHI_HAVE_VULKAN=1 builds): uses
  the libretro Vulkan HW context. Presentation runs as a GPU compute
  dispatch (palette LUT expansion on the GPU) rather than a classic
  graphics pipeline.
- Compute rendering option: on HW backends with compute support, the
  3D view is rendered by a GPU port of Quake's software rasterizer
  (spans, affine texturing, surface cache, alias edge stepping) --
  pixel-identical to the software renderer but offloaded to the GPU,
  which is much faster at high internal resolutions. When disabled,
  the HW backend uses traditional hardware rasterization instead.
- "Auto" renderer selection picks the best hardware backend the
  frontend offers and falls back to software when no HW context is
  available.


Rendering features
------------------
All of these are available in the software renderer and exposed in the
in-game Options -> Video menu (as well as via console cvars):

- Internal resolutions from 320x200 up to 1920x1200 (45 presets),
  with sensible per-platform defaults (e.g. 400x240 on 3DS).
- Dither filtering (ordered-dither texture sampling for a smoothed
  look without leaving the palette pipeline).
- Colored lighting: Half-Life / Quake II-style RGB lighting in the
  software renderer, including support for .lit sidecar files
  (with header and size validation), plus a light-dither option.
- Phong shading on models, tri-state: Off / Phong / Phong + specular.
- Transparent liquids: independent alpha controls for water, lava,
  slime and teleporters, plus an underwater liquid-blend overlay.
- Polygon subdivision: runtime tessellation of alias (model) meshes,
  up to 3 passes, to smooth out low-poly silhouettes.
- Smooth animation and smooth movement: keyframe (r_lerpmodels) and
  transform (r_lerpmove) interpolation for fluid entity motion at
  high framerates.
- Entity shadows.
- Water warp with adjustable intensity (r_waterwarp_scale).
- Level-of-detail (mip) control.
- Aspect-ratio correction.
- UI scaling (scr_uiscale): integer scaling of the 320x200-native
  HUD, menus and console at high resolutions.
- Gamma, brightness and contrast controls.
- Crosshair options.
- Persistent gibs option (Options -> Game).
- Chase camera / third-person view with camera-type selection and a
  first-person toggle in the menu.


Timing
------
- Runs at fixed frametimes for consistent physics and demo playback.
- Framerate is selectable from 10 to 600 fps, or "Auto", which
  queries the frontend's target refresh rate and matches it.
  (Values above 72 fps can expose original-engine timing quirks.)


Audio
-----
- Sound mixed at a selectable output rate: 32 / 44.1 / 48 / 96 kHz,
  or "Auto", which matches the frontend's reported target sample rate
  to bypass the frontend resampler entirely (lower latency, no extra
  filtering).
- Float PCM output is negotiated with frontends that support it, with
  a transparent fallback to the standard 16-bit integer batch path.
- Music-stream decode is float-based with bit-identical int16 results
  across platforms and FPUs.


Soundtrack / background music
-----------------------------
- CD-audio replacement: rips placed in a "music" directory inside the
  game directory (music/track02.<ext>, etc.) play automatically as the
  level soundtrack.
- The audio tracks of a disc loaded by its .cue sheet play by themselves;
  rips in that directory beside the disc go before them. Tracks that were
  recorded with pre-emphasis are played back as a CD player does, where the
  sheet ("FLAGS PRE") or a .toc file beside it says so; Quake's CD is known.
- WAV, FLAC and Ogg Vorbis are enabled by default; MP3, Opus, and
  tracker formats (MikMod, ModPlug, UMX) are available as build-time
  options.
- Mod-supplied tracks take priority over id1 tracks of the same
  number, and file format is resolved per-track.
- "music" console command for playing tracks manually.


Input
-----
Four selectable input device types:

- Gamepad Classic: original-style layout with a run-mode toggle.
- Gamepad Classic Alt: alternative classic layout.
- Gamepad Modern: dual-analog FPS layout (move + look on sticks).
- Keyboard + Mouse: full keyboard support via the libretro keyboard
  callback plus relative mouse look with five mouse buttons
  (including wheel up/down). The console is reachable on ` / ~ / '.

Additional input features:

- Configurable analog stick deadzone (0-30%).
- Invert Y axis option.
- Rumble support: strong motor feedback scaled by damage taken, weak
  motor pulses on item pickup.
- Fully rebindable controls through the in-game Customize Controls
  menu.


Multiplayer
-----------
- NetQuake UDP networking on platforms built with HAVE_NETWORKING=1:
  LAN games, server search and direct connect through the in-game
  Multiplayer menu, with cooperative and deathmatch game options
  (frag limits, time limits, skill, episode selection, including the
  mission-pack episode lists).
- The same over RetroArch's link cable: New Game or Join a Game, then Link
  Cable. Who joins may do so first, and waits until a game begins.
  Run-ahead, rewind and save states work there too, for all the consoles
  of a session together.
- Local (loopback) games on all platforms.


Saves and memory
----------------
- Native Quake save/load system; savegames are written to the
  frontend's save directory.
- The engine heap (hunk) is sized automatically from the memory the
  frontend reports as available (a quarter of free RAM, capped at
  256 MB and never below the tuned per-platform default), so large
  modern maps and mods load on capable systems while low-memory
  platforms keep a conservative footprint.


Platforms
---------
Builds for a wide range of libretro targets, including Windows
(MinGW and MSVC toolchains as old as 2003), Linux, macOS, iOS/tvOS,
Android, Emscripten (web), Nintendo Switch, Wii, Wii U, GameCube,
3DS, PlayStation Vita, PSP, PS3, Xbox / Xbox 360, Raspberry Pi and
various embedded handhelds (GCW-Zero, Miyoo, RetroFW/Dingux).


Building
--------
    make

produces tyrquake_libretro for the host platform. Cross builds use
the usual libretro conventions, e.g.:

    make platform=vita
    make platform=libnx

Optional build flags:

    RHI_HAVE_VULKAN=1     enable the Vulkan renderer backend
                          (requires vendored Vulkan headers, see
                          deps/vulkan/README.md)
    HAVE_NETWORKING=0/1   toggle UDP multiplayer support
    USE_CODEC_MP3=1       enable MP3 soundtrack support
    USE_CODEC_OPUS=1      enable Opus soundtrack support
    USE_CODEC_MIKMOD=1    enable MikMod tracker music
    USE_CODEC_MODPLUG=1   enable ModPlug tracker music
    USE_CODEC_UMX=1       enable UMX tracker music


Credits and license
-------------------
- Quake is Copyright (C) 1996-1997 Id Software, Inc.
- TyrQuake is developed by Kevin Shanahan (aka. Tyrann),
  http://disenchant.net
- libretro port by the libretro team and contributors.

Distributed under the GNU General Public License, version 2 or later;
see LICENSE.txt. The original id Software readme is preserved as
readme-id.txt.
