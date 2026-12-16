#!/bin/sh
# Run scripts/build-all.sh (or any command) inside the pinned build image,
# the same one CI uses (.github/workflows/ci.yml).  Works on Linux and on
# macOS (Docker Desktop, arm64 or x86-64 image).
#
#   ./scripts/docker-build.sh                        # full build
#   STEPS="limbo headers dis" ./scripts/docker-build.sh
#   ./scripts/docker-build.sh ./scripts/smoke-qemu.sh out/reterminal-sticky/flash.bin
#
# The tree is mounted at /work.  out/ and the regenerated files belong to
# the container user (root) on Linux; add DOCKER_USER=1 to run as yourself
# (IDF then writes its caches under /work/.home).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${IMAGE:-espressif/idf:v5.5.6}

[ $# -gt 0 ] || set -- ./scripts/build-all.sh
U=
if [ "${DOCKER_USER:-0}" = 1 ]; then
	U="--user $(id -u):$(id -g) -e HOME=/work/.home"
	mkdir -p "$ROOT/.home"
fi
# shellcheck disable=SC2086
exec docker run --rm $U -v "$ROOT":/work -w /work \
	-e STEPS -e BOARDS -e LIMBO -e QEMU \
	"$IMAGE" "$@"
