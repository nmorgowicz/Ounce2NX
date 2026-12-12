#!/usr/bin/env bash
# Decompile functions of a game module with Ghidra, by module-relative offsets.
#
#   decomp.sh <module> <off>[,<off>...]
#
# <module> names a module: main, sdk, runtime, or any <name>.elf already
# imported into a Ghidra project. <off> is a module offset (the same as in a
# crash report, main+0x373e04); prefix it with @ to (re)create a function at
# exactly that address (code reached only through vtables has none). Ghidra
# loads the module at 0x100000, so the script adds that base (override with
# $GHIDRA_BASE).
#
# Projects live under $GFE: main in $GFE/ghidra (project fe), sdk and runtime
# in $GFE/ghidra-sdk (project sdk), because the fe project stays locked while
# main is analysed. The first run of a module analyses it (AArch64, minutes
# for main); later runs are seconds. JAVA_HOME must point at a JDK Ghidra 12.2
# accepts (25 on Debian trixie); GHIDRA_MAXMEM sets the heap (8G by default).
set -euo pipefail
GFE=${GFE:-/srv/games/fe}
GHIDRA=${GHIDRA:-/opt/ghidra}
JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-25-openjdk-amd64}
export JAVA_HOME
GHIDRA_MAXMEM=${GHIDRA_MAXMEM:-8G}
export GHIDRA_MAXMEM
here=$(dirname "$0")
mod=${1:?usage: decomp.sh <module> <off>[,<off>...]}
offs=${2:?usage: decomp.sh <module> <off>[,<off>...]}
case $mod in
  main) proj=$GFE/ghidra; project=fe;;
  sdk|runtime) proj=$GFE/ghidra-sdk; project=sdk;;
  *) echo "decomp.sh: unknown module $mod (main, sdk, runtime)" >&2; exit 1;;
esac
[[ -f $proj/$mod.elf ]] || { echo "decomp.sh: no $proj/$mod.elf" >&2; exit 1; }
exec "$GHIDRA/support/analyzeHeadless" "$proj" "$project" -process "$mod.elf" \
  -scriptPath "$here" -postScript Decompile.java "$offs"
