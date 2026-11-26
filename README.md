# scbl-nx: Splinter Cell Blacklist for the Nintendo Switch
An experimental, unofficial Nintendo Switch (homebrew) port of the Wii U version of Splinter Cell Blacklist, as a static
recompilation. The game's PowerPC code is translated to C ahead of time, the Cafe OS libraries it uses (coreinit, GX2,
AX, FS, the pads, …) are reimplemented natively, and its GX2 graphics are drawn through Vulkan. There is no CPU
emulation. For now it runs on Linux, which is its test bed; the Switch build comes next.

It starts from [SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD), a Switch port of a 2013 Wii U adventure
game, which in turn is a fork of [ZeldaWWHDRecomp](https://github.com/ZeldaWWHDRecomp/ZeldaWWHDRecomp). The recompiler,
the Cafe OS layer, the GX2 renderer and the platform code come from there; this repository points them at Blacklist and
adds what the game needs.

> [!NOTE]
> **AI-written, human-tested.** The code this port adds is written by Claude, Anthropic's AI model, directed and tested
> by a human. What it builds on is credited below (see [Credits](#credits)).

> [!WARNING]
> **Early work.** On Linux the game boots, plays its intro and gets into the first mission with sound. The lighting is
> still wrong and there is no Switch build yet. See [Status](#status).

> [!IMPORTANT]
> **You must own a legally acquired copy of the game.** This repository contains no game data, no assets, no keys and no
> code generated from the game: everything game specific is made at build time from the files of your own copy. This
> project does not support piracy in any form. Do not ask for game files, disc images, keys or prebuilt game code, and do
> not share them in issues or pull requests; such requests will be closed.

This project is not affiliated with or endorsed by Ubisoft or Nintendo. All trademarks belong to their respective owners.

## Contents
- [Status](#status)
- [The game version](#the-game-version)
- [No prebuilt binaries](#no-prebuilt-binaries)
- [Building on Linux](#building-on-linux)
- [Running it](#running-it)
- [Credits](#credits)
- [License](#license)

## Status
- [x] recompiler configuration for `Blacklist.rpx` (the RPX keeps its symbols: no function hunting needed)
- [x] all imported Cafe OS functions answered (online services report "offline")
- [x] boots on Linux with Vulkan: title screen, menus, intro cinematic
- [x] sound
- [x] Pro Controller mode: the game sees a Pro Controller and no GamePad, so it is played on one screen
- [x] into the first mission without crashing
- [ ] the lighting (lights show as large glows and do not light their surroundings), missing geometry in places
- [ ] the Switch build (NRO)
- [ ] the whole campaign, saves
- [ ] a settings menu, builder scripts and a first release

Multiplayer and the online modes are not part of it.

## The game version
The European Wii U release, title `00050000-1012AC00`, version 0 (the disc). Its `code/Blacklist.rpx` has the SHA-256
`824b66c778a8ee03490d9034eb424e1a08900aeaaa88cce00118b7e6145c3d57`; the recompiler checks it. Other regions are not
supported yet.

## No prebuilt binaries
There are no prebuilt binaries or `.nro` files, and there will not be any, not even locked or encrypted ones. A build
holds the game's own code, recompiled from the RPX, so sharing one would mean sharing the game. Everyone builds their
own from their own copy.

## Building on Linux
Requirements: CMake, Ninja, Clang, Python 3, the Vulkan headers and loader, SDL3, glslang, zlib, and for the extractor
Python's `pycryptodome`. The generated code is large (about 1.5 GB of C): the recompiler and the compile want a lot of
memory, about 3 GiB per worker.

```sh
git clone https://github.com/itouchdennis/scbl-nx && cd scbl-nx

# 1. extract your own dump: game.wux with its disc key next to it as game.key, and the Wii U common key from your console
python3 -m venv venv && venv/bin/pip install pycryptodome
WIIU_COMMON_KEY=<your common key> venv/bin/python tools/wudextract.py game.wux extract game   # -> game/code, content, meta

# 2. recompile the game's code to C (build/gen/, stays on your computer)
python3 tools/recomp/recomp.py game/code/Blacklist.rpx build/gen       # WWHD_RECOMP_JOBS=<n> sets the workers

# 3. build
cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build/linux                                                    # -> build/linux/scbl
```

`-DSCBL_RENDERER=null` builds a headless runtime without a window (for tests).

## Running it
```sh
build/linux/scbl --game game --save save
```
A controller (through SDL) or the keyboard is the Pro Controller. `SCBL_GAMEPAD=1` makes the game see a Wii U GamePad
instead, with its screen in a second window. `--missing` lists imported functions the runtime does not have; `--trace`
logs every call into the Cafe OS layer.

## Credits
- [SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD) and
  [ZeldaWWHDRecomp](https://github.com/ZeldaWWHDRecomp/ZeldaWWHDRecomp) (MPL-2.0): the recompiler, runtime, Cafe OS
  layer, GX2 renderers and platform code this port is built on. Their README is kept as
  [docs/switchwakerhd-README.md](docs/switchwakerhd-README.md), and ZeldaWWHDRecomp's as
  [docs/upstream-README.md](docs/upstream-README.md).
- [Cemu](https://github.com/cemu-project/Cemu) (MPL-2.0): the GPU address library and shader decompiler in
  `runtime/third_party/cemu/`, and the reference for the Cafe OS structures and behaviour this port follows.
- [Tekken Tag Tournament 2 Wii U recompilation](https://github.com/Petexy/Tekken-Tag-2-Ultimate-Edition) (MIT, Petexy /
  Linexy): the idea of volatile guest memory accesses for code shared between threads.
- Everything else in [THIRD_PARTY.md](THIRD_PARTY.md).

## License
[MPL-2.0](LICENSE), as the code it builds on.
