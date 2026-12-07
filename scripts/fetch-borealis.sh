#!/usr/bin/env bash
# Clones borealis (xfangfang's fork, Apache 2.0), the settings app's UI
# library, to external/borealis at a fixed commit. bootstrap.sh runs it.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
URL=https://github.com/xfangfang/borealis
COMMIT=a130966b0f8069f38397ccde5c14b0e9d64ae63e
DIR="$ROOT/external/borealis"
if [ ! -d "$DIR/.git" ]; then
    mkdir -p "$ROOT/external"
    git clone --quiet "$URL" "$DIR"
fi
if [ "$(git -C "$DIR" rev-parse HEAD 2>/dev/null)" != "$COMMIT" ]; then
    git -C "$DIR" fetch --quiet origin "$COMMIT" 2>/dev/null || git -C "$DIR" fetch --quiet origin
    git -C "$DIR" checkout --quiet --force "$COMMIT"
fi
# Ounce2NX's MSVC fixes (tools/borealis/o2n-borealis.patch): upstream builds
# Windows with MinGW only; without them cl has no unistd.h/strings.h and its
# C++17 rejects borealis's designated initializers. A checkout that resets
# (above) loses the patch, so it goes back on after every checkout.
PATCH="$ROOT/tools/borealis/o2n-borealis.patch"
if ! git -C "$DIR" apply --reverse --check "$PATCH" >/dev/null 2>&1; then
    git -C "$DIR" apply --whitespace=nowarn "$PATCH"
fi
echo "  borealis:  $(git -C "$DIR" rev-parse --short HEAD) +o2n (external/borealis)"
