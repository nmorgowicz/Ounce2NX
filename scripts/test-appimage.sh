#!/usr/bin/env bash
# Checks an AppImage from scripts/build-appimage.sh on a computer without
# Python, .NET or devkitPro (none are on the PATH while it runs): unpacked,
# its payload installed into an empty data folder as the app's first start
# does it, then the checkout's own checks (doctor), the extractor's
# packages, a compute shader through the translator's self-test and the
# compiler, and the libraries the app and the tools load. No window opens:
# that part is checked by hand (docs/gui.md, "AppImage").
#
# usage: scripts/test-appimage.sh <Ounce2NX-x86_64.AppImage>
set -euo pipefail

IMG="$(readlink -f "${1:?usage: $0 <AppImage>}")"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
fail() {
    echo "test-appimage: FAIL: $*" >&2
    exit 1
}

cd "$T"
"$IMG" --appimage-extract >/dev/null || fail "the AppImage does not unpack"
R="$T/squashfs-root"
PAY="$R/usr/share/ounce2nx/payload"
L=usr/bin/resources/licenses
for f in AppRun ounce2nx.desktop usr/bin/ounce2nx-gui usr/bin/engine/o2n_fetch.py \
         $L/README.txt $L/Ounce2NX.txt $L/borealis-NOTICE.txt $L/SDL2.txt \
         $L/SDL2-wayland-protocols.txt $L/python/LICENSE.cpython.txt \
         $L/python/LICENSE.openssl-3.txt $L/lz4-library.txt $L/libfuse.txt \
         usr/share/ounce2nx/source/README.txt usr/share/ounce2nx/source/fuse-3.15.0.tar.xz \
         usr/share/ounce2nx/source/type2-runtime-20251108.tar.gz \
         usr/share/ounce2nx/payload/payload.json; do
    [ -e "$R/$f" ] || fail "$f is missing"
done
[ -z "$(find "$PAY/python" \( -name '_dbm*' -o -name '_tkinter*' -o -name 'libtcl*' \) -print)" ] ||
    fail "the bundled Python still holds dbm or tkinter"
if ldd "$R/usr/bin/ounce2nx-gui" | grep -q "not found"; then
    ldd "$R/usr/bin/ounce2nx-gui" >&2
    fail "the app needs a library this system lacks"
fi

# Nothing of the computer's own but basic commands: no Python, no .NET, no
# devkitPro on the PATH, an empty home.
mkdir -p "$T/bin" "$T/user"
for u in bash sh cat grep sed ldd rm mktemp readlink dirname uname head env; do
    p="$(command -v "$u" || true)"
    if [ -n "$p" ]; then ln -s "$p" "$T/bin/$u"; fi
done
export PATH="$T/bin" HOME="$T/user" XDG_DATA_HOME="$T/user/.local/share"
export XDG_CONFIG_HOME="$T/user/.config"
unset PYTHONPATH PYTHONHOME DOTNET_ROOT

py0="$PAY/python/bin/python3"
"$py0" -I -X utf8 "$R/usr/bin/engine/o2n_fetch.py" bundled "$PAY" "$XDG_DATA_HOME/ounce2nx" \
    > "$T/bundled.jsonl" || { cat "$T/bundled.jsonl" >&2; fail "the payload does not install"; }
read -r CO PY < <("$py0" -I -c '
import json, sys
for l in open(sys.argv[1]):
    d = json.loads(l)
    if d["t"] == "result":
        print(d["data"]["dir"], d["data"]["python"])
' "$T/bundled.jsonl")
[ -d "$CO" ] && [ -x "$PY" ] || fail "no checkout or Python after the install"
case "$PY$CO" in *squashfs-root*) fail "the install points into the AppImage" ;; esac
# The toolkit's licence texts (scripts/build-toolkit.py).
for f in README.txt libnx.txt newlib.txt libvpx-PATENTS.txt hacBrewPack.txt mbedtls.txt \
         uam.txt switch-tools.txt Ryujinx.txt MsgPack-Cli.txt dotnet.txt; do
    [ -f "$CO/build/licenses/$f" ] || fail "the toolkit lacks build/licenses/$f"
done

"$PY" -I -X utf8 "$CO/tools/engine/o2n_engine.py" --repo "$CO" doctor > "$T/doctor.jsonl" || true
"$PY" -I - "$T/doctor.jsonl" <<'EOF' || fail "doctor"
import json, sys
checks = {}
for l in open(sys.argv[1]):
    d = json.loads(l)
    if d["t"] == "result":
        checks = {c["id"]: c for c in d["data"]["checks"]}
need = ("python", "runtime", "settings_app", "hacbrewpack", "switch_tools", "shader_tools",
        "shader_python")
bad = ["%s: %s (%s)" % (n, checks.get(n, {}).get("status"), checks.get(n, {}).get("detail"))
       for n in need if checks.get(n, {}).get("status") != "ok"]
# The translator carries its .NET: the row is ready, bundled.
dn = checks.get("dotnet", {})
if dn.get("status") != "ok" or dn.get("detail") != "bundled":
    bad.append("dotnet: %s (%s), not bundled" % (dn.get("status"), dn.get("detail")))
for n in sorted(checks):
    print("  %-14s %-8s %s" % (n, checks[n]["status"], checks[n].get("detail", "")[:90]))
if bad:
    print("not ready: " + "; ".join(bad), file=sys.stderr)
    sys.exit(1)
EOF

"$PY" -I -c 'import lz4.block
try:
    from compression import zstd
except ImportError:
    from backports import zstd' || fail "the extractor's packages do not import"
"$CO/external/xlate/o2n_xlate" selftest >/dev/null || fail "the translator's self-test"
cat > "$T/t.comp" <<'EOF'
#version 460
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { float v[]; };
void main() { v[gl_GlobalInvocationID.x] *= 2.0; }
EOF
"$CO/external/bin/o2n-uam" -s comp -o "$T/t.dksh" "$T/t.comp" >/dev/null ||
    fail "the compiler does not compile a compute shader"
[ -s "$T/t.dksh" ] || fail "the compiler wrote nothing"
# Shader pack builds keep the shaders a new uam does not change by its source
# id (tools/shaders/uam/changes.json): the bundled uam must print the newest.
want="$("$PY" -I -c 'import json, sys
print(json.load(open(sys.argv[1]))["changes"][-1]["id"])' "$CO/tools/shaders/uam/changes.json")" ||
    fail "the installed checkout has no tools/shaders/uam/changes.json"
got="$("$CO/external/bin/o2n-uam" --o2n-id)" || true
[ "$got" = "$want" ] ||
    fail "the compiler prints source id '$got', changes.json's newest is $want"
for f in "$CO"/external/bin/* "$CO"/external/xlate/o2n_xlate "$CO"/external/xlate/*.so; do
    if ldd "$f" 2>/dev/null | grep -q "not found"; then
        ldd "$f" >&2
        fail "$f needs a library this system lacks"
    fi
done
echo "test-appimage: ok ($(. /etc/os-release 2>/dev/null; echo "${PRETTY_NAME:-this system}"))"
