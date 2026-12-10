#!/usr/bin/env bash
# runtime-build-id.sh <o2n-game.nso>: adds the runtime build's ID and its
# commit to private/runtime-builds.txt, so a log's "runtime (build <id>)" can
# be looked up. app/Makefile runs it after each runtime build.
#
# The ID is the first 8 bytes of the NSO's module ID (the linker's build ID,
# which the runtime prints). The commit is the last one that changed the
# runtime's sources, with "-dirty" when they have uncommitted changes.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
NSO=$1
LIST="$ROOT/private/runtime-builds.txt"
# The folders the runtime is built from (app/Makefile SOURCES, the headers,
# the build files and the vendored libraries).
SRC=(src/runtime src/game src/common include app config third_party/libvpx third_party/deko3d third_party/lz4)

# Bytes 0x40 to 0x47 of the NSO header: the start of the module ID.
id=$(od -An -tx1 -j64 -N8 "$NSO" | tr -d ' \n')

commit=unknown
last=$(git -C "$ROOT" log -1 --format=%H -- "${SRC[@]}" 2>/dev/null || true)
if [ -n "$last" ]; then
    commit=$(git -C "$ROOT" describe --always --abbrev=7 "$last")
    if ! git -C "$ROOT" diff --quiet HEAD -- "${SRC[@]}"; then
        commit="$commit-dirty"
    fi
fi

line="$id $commit"
mkdir -p "$(dirname "$LIST")"
if ! grep -qxF "$line" "$LIST" 2>/dev/null; then
    echo "$line" >> "$LIST"
fi
echo "runtime build $line"
