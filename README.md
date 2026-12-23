# scbl-nx

An unofficial native port of a 2013 Wii U stealth action game (the European release, title ID
`00050000-1012AC00`) to the Nintendo Switch (homebrew). The game's PowerPC code is translated to C ahead of time
by a static recompiler, the Cafe OS libraries it uses are reimplemented natively, and its GX2 graphics are drawn
with deko3d. There is no CPU or GPU emulation at run time.

scbl-nx is a fork of [SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD) (itself a fork of
[ZeldaWWHDRecomp](https://github.com/ZeldaWWHDRecomp/ZeldaWWHDRecomp)), whose recompiler, runtime and deko3d
renderer it builds on. Licensed under the MPL-2.0 (see [LICENSE](LICENSE)).

> **Settings:** the most useful ones are in the game's own pause menu: **Settings > Graphics & UI**, at the end of the
> list: FPS counter, frame rate (30 / 60), resolution (native, dynamic, dynamic with FSR 1) and anti-aliasing. Every option is also a line in a small
> text file on the SD card, **`sdmc:/switch/scbl/env.txt`** (the menu writes its choices there too); see
> [Options (env.txt)](#options-envtxt) for every option and its default.
>
> **Frame rate:** by default the game is **locked to 30 fps**, as on the Wii U. `SCBL_FPS=60` in `env.txt` lets it run
> up to 60 fps where the console keeps up; this is only recommended for **V2 consoles (Mariko: V2, Lite, OLED) with a
> high CPU clock** (overclocked). On an original Switch (V1), or at stock clocks, keep the default: the frame rate would
> jump between 30 and 60 and feel less smooth than a steady 30. **Overclocking is needed** for playable frame rates
> either way (see [Install on the Switch](#install-on-the-switch)).

## What you need

- **Your own legally obtained copy of the game**: the European Wii U release, dumped from your own console
  (a `.wux`/`.wud` disc image with its disc key, plus your console's Wii U common key).
- **This repository contains no game code, assets, keys or data, and no release binaries are provided.** The NRO
  you build contains the game's code recompiled from your dump: it is for your own use only; do not share it.
- A Switch with custom firmware (Atmosphère) and the Homebrew Menu.
- A Linux computer (or WSL) with:
  - Python 3 and `pycryptodome` (`pip install pycryptodome`) for the extractor,
  - [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the packages `switch-dev` and `switch-zlib`
    (`sudo dkp-pacman -S switch-dev switch-zlib`), `DEVKITPRO` set (usually `/opt/devkitpro`),
  - CMake 3.20+ and Ninja,
  - about 5 GB of free disk space and 16 GB of RAM (the generated code is large; see `-j` below).

## Build the NRO

### The easy way: Docker

Needs only Docker (on Windows: Docker Desktop). The scripts download the builder image
[`ghcr.io/itouchdennis/scbl-nx-builder`](https://github.com/itouchdennis/scbl-nx/pkgs/container/scbl-nx-builder)
(`docker pull ghcr.io/itouchdennis/scbl-nx-builder:latest`). It holds the toolchain and this repository, no game data;
your game stays on your computer.

```sh
./build-nro-docker.sh "/path/to/your game.wux"      # with game.key and common.key beside it (or WIIU_COMMON_KEY)
./build-nro-docker.sh "/path/to/your extracted game" # a folder with code/, content/, meta/
```

On Windows double-click `build-nro-windows.bat` (or drop the image or folder onto it). The SD card folder is made in
`out/switch/scbl/` (the NRO and the game files). The first run takes 30-60 minutes; later runs are quicker.

### By hand

```sh
git clone https://github.com/itouchdennis/scbl-nx && cd scbl-nx

# 1. Extract your dump into game/ (code/, content/, meta/).
#    The disc key is read from the image's name with .key (game.wux -> game.key, 16 bytes);
#    the common key from WIIU_COMMON_KEY (32 hex digits) or a common.key file next to the image.
python3 tools/wudextract.py /path/to/game.wux extract game

# 2. Recompile the game code to C (build/gen, ~1.6 GB; takes 15-25 minutes, single core).
python3 tools/recomp/recomp.py game/code/Blacklist.rpx build/gen

# 3. Configure and build the Switch NRO.
cmake -S . -B build/switch -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake
ninja -C build/switch            # -> build/switch/scbl.nro
```

Your own icon for the Homebrew Menu: add `-DSCBL_ICON=/path/to/icon.jpg` (a 256x256 JPEG) to the `cmake` line.

The first build compiles about 200,000 recompiled functions and takes a while. Each generated file needs a lot of
memory: with less than 16 GB of RAM limit the parallel jobs, e.g. `ninja -C build/switch -j4`.

After a change to the runtime only `ninja -C build/switch` is needed. After a change to the recompiler
(`tools/recomp/`), run step 2 again into a fresh directory and rebuild.

### Faster: a profile-guided build (PGO, optional)

A profile-guided build is a few percent faster on every core: you first play a slow, instrumented build for a while,
it writes how often each part of the code ran to the SD card, and the compiler then lays out and optimises the code
for what you played. It helps wherever the same code runs (fights, AI, physics, animation are the same everywhere),
not only in the scenes you played; code that never ran is optimised as in a normal build. Release builds and the
Docker builder are not profile-guided. Every profile is your own: it is made from your build and your play, so do not
share it.

```sh
# 1. The training build (instrumented: noticeably slower, and about 60 MB bigger)
cmake -S . -B build/switch-pgo-gen -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake -DSCBL_PGO=GEN
ninja -C build/switch-pgo-gen    # -> build/switch-pgo-gen/scbl.nro, copy it to sdmc:/switch/scbl/scbl.nro

# 2. Play it for 5-10 minutes in the scenes you want faster (fights with several enemies, busy rooms). It writes
#    its counters to sdmc:/switch/scbl/pgo/ every 5 minutes, and when you hold both sticks in (L3+R3) for a second
#    (about a minute of writing while the game goes on). Stop before ~10 minutes: the training build runs out of
#    memory after that. Remove or rename an older sdmc:/switch/scbl/pgo/ first: a profile fits only the code it was
#    made from.

# 3. Copy the folder sdmc:/switch/scbl/pgo/ (its .gcda files) to build/pgo/, then build with it
cmake -S . -B build/switch-pgo-use -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake -DSCBL_PGO=USE
ninja -C build/switch-pgo-use    # -> build/switch-pgo-use/scbl.nro, the one to play
```

Both builds use the same generated code (`build/gen`). After pulling a new version, or after a change to the code,
train again: an old profile does not match the new code (the build still works, it is just not optimised).

## Install on the Switch

The SD card must end up like this:

```
sdmc:/switch/scbl/
├── scbl.nro        the game (build/switch/scbl.nro)
├── game/           your extracted game: code/, content/, meta/ (step 1)
└── (created by the game: save/, logs/, shader caches)
```

**Start it with full RAM:** the game needs far more memory than the Homebrew Menu's applet mode gives. Hold **R**
while starting any installed game from the HOME menu to open the Homebrew Menu in its place (title takeover), then
start `scbl.nro`. An NSP forwarder for the NRO works too, and also gives the port the console's fourth CPU core.
Started in applet mode (from the album), the game stops at once with "start the game with full RAM".

A HOME-menu forwarder for `scbl.nro` (made with e.g. [sphaira](https://github.com/NaGaa95/sphaira)) starts the game
with the application's full memory and the console's fourth CPU core, which the port uses: the recommended way to play.

**Overclocking is needed for playable frame rates.** At the Switch's stock clocks the game runs well below 30 fps.
The port is tested on an original Switch (V1, Erista) with a HOME-menu forwarder (fourth CPU core) at:

| | Tested at | Stock (docked) |
|---|---|---|
| CPU | 1785 MHz | 1020 MHz |
| GPU | 921 MHz | 768 MHz |
| Memory | 1733 MHz | 1600 MHz |

Set the clocks with an overclocking tool such as Horizon OC or sys-clk-OC (the port does not set them itself). At
these clocks quiet scenes hold 30 fps; big fights and rooms with many lights still drop to about 22-28 fps. Newer
consoles (Mariko: V2, Lite, OLED) can run the GPU faster and should do better. On a Switch OLED (handheld, CPU at
1785 MHz, profile-guided build of v0.8.0) one mission part held 30 fps most of the time. Overclocking is at your own risk.

Overlays that show a game's frame rate through SaltyNX (Status Monitor, Horizon OC's overlay) show it for the port too.

The first start of each area compiles its shaders (some textures stay black for a moment); they are kept in
`shadercache_dksh_local.bin`, so later starts are faster.

### Settings in the pause menu

In a mission press **+** (pause) and open **Settings > Graphics & UI**. At the end of the list, after the game's own
rows, are the port's:

| Row | Values | |
|---|---|---|
| FPS counter | off / on / details | |
| Frame rate | 30 fps / 60 fps | 60: overclocked V2 consoles only |
| Resolution | native / dynamic / dynamic + FSR 1 | default: dynamic + FSR 1 |
| Anti-aliasing | off / on | the game's own FXAA; default: off |

Change a value with left / right, as any row of the game's; it applies at once and is saved to `env.txt` (below).
The shadow size is an `env.txt` option only (it applies at the next start).

### Cheats

**New and experimental:** tried only briefly on a PC, not yet on the console. Reports are welcome as an
[issue](https://github.com/itouchdennis/scbl-nx/issues).

Off by default. Put the line `SCBL_CHEATS=1` into `env.txt` (below) and start the game again. The pause menu then has a new
entry **Settings > CHEATS**:

| Row | Values | |
|---|---|---|
| Invincible | off / on | Sam takes no damage |
| Invisible | off / on | enemies do not see Sam; a mission's scripted scenes may still expect them to |
| Ammo | normal / unlimited / no reloading | |
| Gadgets always full | off / on | used gadgets of your loadout come back after a few seconds |
| Execute always ready | off / on | Mark & Execute without filling the gauge first |
| Money +100,000 | no / yes | each change to "yes" gives the money once. **It stays in your save**: copy the save first if you may want it back |

All of them are off again at every start of the game. They act in the story and co-op missions, not in Spies vs. Mercs.

### Options (env.txt)

Options go into the text file **`sdmc:/switch/scbl/env.txt`** on the SD card (create it if it is not there): one
`NAME=value` per line, read at every start. For example:

```
WWHD_LANGUAGE=3
SCBL_SHOW_FPS=1
```

| Option | Values | Default | What it does |
|---|---|---|---|
| `WWHD_LANGUAGE` | `1` English, `2` French, `3` German, `4` Italian, `5` Spanish, `8` Dutch | the Switch's language | The game's language (text and voice). |
| `SCBL_FPS` | `30`, `60` | `30` | Frame-rate target: the game is locked to 30 fps by default. `60` lets it run above that where the console keeps up (frame pacing is less even then); only recommended for V2 consoles (Mariko) with a high CPU clock. |
| `SCBL_SHOW_FPS` | `0`, `1`, `2` | `0` (off) | Frame rate in the top-left corner; `2` also shows the render thread's and the GPU's load. |
| `WWHD_DYNAMIC_RES` | `0`, `1`, or `0.5`-`0.95` | `1` (on, down to 0.75) | Dynamic resolution: lowers the rendering resolution when the GPU falls behind, upscaled with FSR 1 (`SCBL_FSR`). `0` keeps 1280x720 always; a number below 1 is the lowest scale. Also in the pause menu. |
| `SCBL_FSR` | `0`, `1`, `2` | `1` (on) | AMD FSR 1 for the picture: a light sharpening (RCAS), also over the upscale when dynamic resolution renders below 1280x720. `2`: that upscale by its edge-adaptive filter (EASU), which costs the GPU 3-4 ms a frame more in handheld mode. `0`: a plain linear upscale. Also in the pause menu (Resolution). |
| `SCBL_FXAA` | `0`, `1` | `0` (off) | The game's own anti-aliasing (FXAA). Off by default: a little less GPU time (helps GPU-heavy rooms, not CPU-bound fights), harder edges. `1` turns it on. Also in the pause menu. |
| `SCBL_SHADOW_SIZE` | `0`, `640` to `2048` (pixels) | `640` | Size of the shadow map. `640` (the default) is faster in shadowed and lamp-lit scenes than the game's own `880`, with blockier shadow edges; `0` or `880` gives the game's own. Smaller values are raised to 640 (at 512 a mission's loading hung). |
| `SCBL_THREAD_CORES` | `0`, or `name=core,...` | AnimThread1 to core 1; with the fourth core also AnimThread2 to core 0 | Which of the game's threads run on which emulated core; `0` turns the move off. |
| `SCBL_THREAD_PRIO` | `0`, or `name=priority,...` (lower runs first) | AnimThread2 at 11, Particles at 17 | Priorities of the game's threads; the default lets the animation jobs the main thread waits for run before the particles. `0` keeps the game's own. |
| `SCBL_LANE_THREADS` | `0`, or `name[=host core mask],...` | Particles and AnimThread2 with the fourth core, else `0` | Threads of the game that get a scheduler of their own beside the Wii U's three cores, so that they no longer wait for the main or the rendering thread. `0`: none. |
| `SCBL_PAD_UI` | `0`, `1` | `0` | `1`: always draw the interface of the Wii U GamePad's screen, also while the port does not show that screen. |
| `SCBL_NATIVE_AUDIO` | `1`, `0`, `check` | `1` | The game's ADPCM audio decoder as native code (less CPU load in dialogue-heavy scenes). `0`: the game's own code; `check`: runs both and logs any difference. |
| `WWHD_AUDIO_LATENCY_MS` | `20` to `300` | `20` | Sound queued ahead of the console's output. Raise it (e.g. `40`, `80`) if the sound crackles or drops out; higher values make sounds come later than what they belong to. |
| `SCBL_AUDOUT_FRAMES` | `64` to `1024` | `128` | Size of each of the console's four output buffers (48 kHz frames). Raise it (e.g. `256`) if the sound crackles; each step adds latency. |
| `SCBL_NATIVE_MOPP` | `1`, `0`, `check` | `1` | Havok's collision tree queries (MOPP) as native code (less CPU load in fights and busy rooms). `0`: the game's own code; `check`: runs both and logs any difference. |
| `SCBL_GC_WAIT` | `1`, `0` | `1` | The game's garbage collector waits for its helper thread (it should, but does not in the original: crashes after parts of a level were unloaded). `0`: as in the original. |
| `SCBL_INVINCIBLE` | `0`, `1` | `0` (off) | The player takes no damage, from the start and without the menu. |
| `SCBL_CHEATS` | `0`, `1` | `0` (off) | Cheats in the pause menu, see [Cheats](#cheats). |
| `SCBL_STATS` | `0`, `1` | `0` (off) | For bug reports: statistics in the log every 5 seconds. |
| `SCBL_PROFILE` | seconds, e.g. `20` | off | For bug reports: pressing both sticks in (L3+R3) for a second records a CPU profile of that many seconds into `logs/`. Without it, L3+R3 records two frames and their pictures into `captures/`. |

Each start writes a log to `sdmc:/switch/scbl/logs/`; it is what a bug report needs.

## Build for Linux (development)

The same code runs on Linux with a Vulkan renderer, used to develop and test the port:

```sh
cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo   # needs Vulkan, glslang and SDL3
ninja -C build/linux
build/linux/scbl --game game --save build/save
```

## How it works

The recompiler, the runtime and the renderer are SwitchWakerHD's; their documentation is in [docs/](docs/)
(e.g. [docs/how-it-works.md](docs/how-it-works.md) and [docs/switch-port.md](docs/switch-port.md); those describe the
Wind Waker port they were written for).
