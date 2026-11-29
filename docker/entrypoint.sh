#!/usr/bin/env bash
# The builder container's job (docker/Dockerfile), started by build-nro-docker.sh. Mounted:
#   /input   read only: the folder that holds your copy of the game; SCBL_INPUT names it inside that folder:
#              a Wii U disc image (.wux or .wud) with its disc key beside it (same name, .key) and your console's
#              common key (common.key beside it, or WIIU_COMMON_KEY: 32 hex digits), or
#              an already extracted game folder (code/, content/, meta/)
#   /out     where the SD card folder is made: /out/switch/scbl/scbl.nro and /out/switch/scbl/game/
#   /cache   kept between runs: the recompiled code and the build (a Docker volume)
# SCBL_ANY_RELEASE=1 builds from a Blacklist.rpx other than the release the port is made from; SCBL_JOBS limits the
# parallel compiles (default: by memory).
set -euo pipefail

TESTED_RPX_SHA256=824b66c778a8ee03490d9034eb424e1a08900aeaaa88cce00118b7e6145c3d57  # Blacklist.rpx, Europe, v0
DEST=/out/switch/scbl
GAME="$DEST/game"
SRC=/opt/scbl

step() { printf '\n== %s\n' "$*"; }
fail() { printf '\nerror: %s\n' "$*" >&2; exit 1; }

[ -d /input ] || fail "nothing mounted at /input (build-nro-docker.sh does that for you)"
[ -n "${SCBL_INPUT:-}" ] || fail "SCBL_INPUT is not set"
[ -d /out ] && [ -w /out ] || fail "no writable folder mounted at /out"
[ -d /cache ] && [ -w /cache ] || fail "no writable volume mounted at /cache"
IN="/input/$SCBL_INPUT"
[ -e "$IN" ] || fail "$SCBL_INPUT is not in the mounted folder"

step "Game files -> $GAME"
mkdir -p "$GAME"
if [ -d "$IN" ]; then
    [ -f "$IN/code/Blacklist.rpx" ] || fail "the folder you chose has no code/Blacklist.rpx: choose the extracted game's folder (code/, content/, meta/)"
    # sizes only, no owners or permissions: /out can be a Windows folder (Docker Desktop), which takes neither
    rsync -r --info=progress2 --size-only "$IN/" "$GAME/"
elif [ -f "$GAME/code/Blacklist.rpx" ] && [ "$GAME/code/Blacklist.rpx" -nt "$IN" ]; then
    echo "already extracted"
else
    case "$IN" in
        *.wux|*.WUX|*.wud|*.WUD) ;;
        *) fail "$SCBL_INPUT is neither a Wii U disc image (.wux, .wud) nor a folder" ;;
    esac
    [ -f "${IN%.*}.key" ] || fail "no disc key beside the image: ${SCBL_INPUT%.*}.key (16 bytes, from your own console)"
    # the extractor reads the common key from WIIU_COMMON_KEY or a common.key beside the image (or here)
    (cd /input && python3 "$SRC/tools/wudextract.py" "$IN" extract "$GAME") ||
        fail "the image could not be extracted (its keys, or not the game's disc?)"
fi
[ -f "$GAME/code/Blacklist.rpx" ] || fail "no code/Blacklist.rpx in what you chose: is it Splinter Cell Blacklist for the Wii U?"

RPX_SHA256="$(sha256sum "$GAME/code/Blacklist.rpx" | cut -d' ' -f1)"
if [ "$RPX_SHA256" = "$TESTED_RPX_SHA256" ]; then
    echo "Blacklist.rpx: the release the port is made from (Europe)"
elif [ "${SCBL_ANY_RELEASE:-0}" = 1 ]; then
    echo "Blacklist.rpx: sha256 $RPX_SHA256, not the release the port is made from; building it anyway (SCBL_ANY_RELEASE=1)"
else
    fail "Blacklist.rpx has sha256 $RPX_SHA256, not the release this port is made from ($TESTED_RPX_SHA256).
Another release may not work. To build it anyway, run again with SCBL_ANY_RELEASE=1."
fi

# the recompiled code, kept per release and recompiler (a change to tools/recomp makes it again)
RECOMP_ID="$(cat "$SRC"/tools/recomp/*.py | sha256sum | cut -c1-16)"
GEN="/cache/generated/$RPX_SHA256-$RECOMP_ID"
step "Recompiling Blacklist.rpx (the first time takes 15-25 minutes)"
if [ -f "$GEN/table.c" ] && [ -f "$GEN/done.stamp" ]; then
    echo "already recompiled"
else
    rm -rf "$GEN"
    mkdir -p "$GEN"
    python3 "$SRC/tools/recomp/recomp.py" "$GAME/code/Blacklist.rpx" "$GEN"
    touch "$GEN/done.stamp"
fi

step "Building the NRO"
# each generated file needs a lot of memory to compile: about 2 GB a job
if [ -z "${SCBL_JOBS:-}" ]; then
    mem_gb=$(( $(awk '/MemAvailable/ {print $2}' /proc/meminfo) / 1048576 ))
    SCBL_JOBS=$(( mem_gb / 2 ))
    [ "$SCBL_JOBS" -lt 1 ] && SCBL_JOBS=1
    [ "$SCBL_JOBS" -gt "$(nproc)" ] && SCBL_JOBS=$(nproc)
fi
BUILD=/cache/build-switch
cmake -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" \
    -DGEN_DIR="$GEN" >/dev/null
ninja -C "$BUILD" -j "$SCBL_JOBS"
[ -f "$BUILD/scbl.nro" ] || fail "no NRO was made"
cp "$BUILD/scbl.nro" "$DEST/scbl.nro"

step "Done"
echo "Copy the folder switch/ from your output folder onto the root of your SD card, so that it holds"
echo "  sdmc:/switch/scbl/scbl.nro and sdmc:/switch/scbl/game/code/Blacklist.rpx"
echo "and start it from the Homebrew Menu with full RAM: hold R while starting any game (title takeover)."
echo
echo "The NRO holds code made from your copy of the game: it is for you only, please do not share it."
