# scbl-nx

An unofficial native port of a 2013 Wii U stealth action game (the European release, title ID
`00050000-1012AC00`) to the Nintendo Switch (homebrew). The game's PowerPC code is translated to C ahead of time
by a static recompiler, the Cafe OS libraries it uses are reimplemented natively, and its GX2 graphics are drawn
with deko3d. There is no CPU or GPU emulation at run time.

scbl-nx is a fork of [SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD) (itself a fork of
[ZeldaWWHDRecomp](https://github.com/ZeldaWWHDRecomp/ZeldaWWHDRecomp)), whose recompiler, runtime and deko3d
renderer it builds on. Licensed under the MPL-2.0 (see [LICENSE](LICENSE)).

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

Overlays that show a game's frame rate through SaltyNX (Status Monitor, Horizon OC's overlay) show it for the port too.

The first start of each area compiles its shaders (some textures stay black for a moment); they are kept in
`shadercache_dksh_local.bin`, so later starts are faster.

### Logs and options

Each start writes a log to `sdmc:/switch/scbl/logs/`. Options for testing go into `sdmc:/switch/scbl/env.txt`, one
`NAME=value` per line (read at start), for example:

```
WWHD_DYNAMIC_RES=0
WWHD_LANGUAGE=3
SCBL_FPS=60
```

`WWHD_LANGUAGE`: the game's language (1 English, 2 French, 3 German, 4 Italian, 5 Spanish, 8 Dutch, ...; default: the
Switch's). `SCBL_FPS=60` lets the game run above its own 30 fps cap where the console keeps up (default 30).
`SCBL_SHOW_FPS=1` shows the frame rate in the top-left corner (`2`: also the render thread's and the GPU's load; default
off). For bug reports: `SCBL_STATS=1` writes statistics to the log every 5 seconds, and with `SCBL_PROFILE=20` pressing
both sticks in (L3+R3) for a second records a 20-second CPU profile into `logs/` (without it: two frames traced and
their pictures captured into `captures/`). All of these are off by default.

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
