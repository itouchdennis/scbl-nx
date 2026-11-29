#!/usr/bin/env bash
# The Switch NRO from your own copy of the game, built inside the scbl-nx builder container (docker/Dockerfile). Needs
# only Docker: no toolchain, no packages and no sudo on this computer.
#
#   ./build-nro-docker.sh "/path/to/your game.wux"         (a Wii U disc image, .wux or .wud, with game.key beside it
#                                                           and your common.key beside it or in WIIU_COMMON_KEY)
#   ./build-nro-docker.sh "/path/to/your extracted game"    (a folder with code/, content/, meta/)
#
# Your game is mounted read only into the container and never leaves this computer; the SD card folder is made in
# out/ beside this script (out/switch/scbl/). The recompiled code and the build are kept in the Docker volume
# scbl-nx-cache, so later runs are quicker; `docker volume rm scbl-nx-cache` removes them.
#
#   OUT               the output folder (default out/ beside this script)
#   SCBL_IMAGE        the builder image (default ghcr.io/itouchdennis/scbl-nx-builder:latest)
#   SCBL_LOCAL=1      build the builder image here from docker/Dockerfile instead of pulling it
#   SCBL_JOBS         parallel compiles (default: about one per 2 GB of free memory)
#   SCBL_ANY_RELEASE=1  build from a release other than the tested one
#   WIIU_COMMON_KEY   your console's Wii U common key (32 hex digits), if no common.key lies beside the image
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${OUT:-$REPO/out}"
IMAGE="${SCBL_IMAGE:-ghcr.io/itouchdennis/scbl-nx-builder:latest}"

fail() { printf 'error: %s\n' "$*" >&2; exit 1; }

[ $# -eq 1 ] || { sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
INPUT="$(realpath -e -- "$1" 2>/dev/null)" || fail "no such file or folder: $1"
command -v docker >/dev/null || fail "Docker is not installed (https://docs.docker.com/engine/install/)"
docker info >/dev/null 2>&1 || fail "Docker does not answer: is it running, and may you use it? (add yourself to the docker group: sudo usermod -aG docker \$USER, then log in again)"

if [ "${SCBL_LOCAL:-0}" = 1 ]; then
    [ -f "$REPO/docker/Dockerfile" ] || fail "SCBL_LOCAL=1 needs the whole repository (git clone https://github.com/itouchdennis/scbl-nx.git)"
    IMAGE=scbl-nx-builder:local
    echo "== building the builder image from docker/Dockerfile"
    docker build -t "$IMAGE" -f "$REPO/docker/Dockerfile" "$REPO"
else
    echo "== builder image $IMAGE: downloading it, or its updates (the first time is about 2 GB)"
    if ! docker pull "$IMAGE"; then
        docker image inspect "$IMAGE" >/dev/null 2>&1 || fail "could not download $IMAGE; build it here instead with SCBL_LOCAL=1"
        echo "could not check for updates, using the image already here"
    fi
fi

# the folder holding the game (an image's keys lie beside it), mounted read only
DIR="$(dirname "$INPUT")"
NAME="$(basename "$INPUT")"

mkdir -p "$OUT"
# the volume belongs to root when Docker makes it: hand it to this user once, so the build may run as you
docker run --rm -v scbl-nx-cache:/cache --entrypoint chown "$IMAGE" "$(id -u):$(id -g)" /cache

docker run --rm -t --user "$(id -u):$(id -g)" \
    -e SCBL_INPUT="$NAME" -e SCBL_ANY_RELEASE="${SCBL_ANY_RELEASE:-0}" -e SCBL_JOBS="${SCBL_JOBS:-}" \
    -e WIIU_COMMON_KEY="${WIIU_COMMON_KEY:-}" \
    -v "$DIR:/input:ro" -v "$OUT:/out" -v scbl-nx-cache:/cache "$IMAGE"
echo
echo "Your SD card folder: $OUT/switch"
