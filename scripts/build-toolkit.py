#!/usr/bin/env python3
"""Packs the prebuilt tools of this checkout for one system, for a GitHub
release: dist/ounce2nx-toolkit-<os>-<arch>.zip and dist/SHA256SUMS. The
desktop app's download helper (tools/engine/o2n_fetch.py) installs it into a
checkout of the same commit.

usage: scripts/build-toolkit.py [--commit SHA] [--out DIR] [--allow-libs]
       scripts/build-toolkit.py --check FILE...   (the Linux checks below on
                                                   other binaries: the app's)

It holds what a user would otherwise build with devkitPro, meson and the
.NET SDK:

  build/o2n-game.nso, build/Ounce2NX.nro      the runtime and the settings app
                                              (make; the same on every system).
                                              A runtime built without
                                              Ounce2NX's uam (its present
                                              upscalers off) is refused
  external/bin/hacbrewpack, npdmtool,         the NSP tools (scripts/
  nacptool                                    build-hacbrewpack.sh, devkitPro's
                                              switch-tools)
  external/bin/o2n-uam                        the shader compiler (make
                                              shader-tools)
  external/xlate/                             the shader translator with the .NET
                                              runtime beside it (O2N_XLATE_SELF_
                                              CONTAINED=1 make shader-tools): it
                                              needs no .NET on the user's system
  build/licenses/                             the licence texts of all of these,
                                              with an index (scripts/collect-
                                              licenses.py)
  manifest.json                              the commit, the system, a SHA-256
                                              per file, the sources of the
                                              third-party binaries

Beside it, dist/hacbrewpack-source-<commit>.zip: the source of the
hacBrewPack the binary was built from (GPL-2.0: it goes into the same
release as the binary): its commit, the Mbed TLS archive it was built
against and scripts/build-hacbrewpack.sh.

The extractor's Python is not in it: a venv holds absolute paths. The app
makes it on the user's machine from tools/shaders/requirements.txt, or
brings its own (the AppImage, scripts/build-appimage.sh).

On Linux every binary may link only the C and C++ runtimes (a plain system
has nothing else), and may need no newer glibc and libstdc++ than Ubuntu
22.04 has (GLIBC_2.35, GLIBCXX_3.4.30; checked with binutils' objdump). So
build a release's tools on such a system, without jemalloc (uam links it
only where it is installed; its output is the same). --allow-libs skips
both checks, for a local test only.
"""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = ".exe" if os.name == "nt" else ""
# Libraries every Linux system has.
PLAIN_LIBS = re.compile(r"^(linux-vdso\.so\.1|linux-gate\.so\.1|ld-linux[-\w.]*\.so\.\d|"
                        r"libc\.so\.6|libm\.so\.6|libstdc\+\+\.so\.6|libgcc_s\.so\.1|"
                        r"libpthread\.so\.0|libdl\.so\.2|librt\.so\.1)$")
# Standard DLLs present on every Windows 10/11 system.
WIN_SYSTEM_DLLS = re.compile(
    r"^(kernel32|kernelbase|ntdll|user32|gdi32|shell32|ole32|oleaut32|advapi32|ws2_32|"
    r"bcrypt|bcryptprimitives|crypt32|comdlg32|comctl32|shlwapi|version|winmm|imm32|"
    r"setupapi|opengl32|uxtheme|dwmapi|rpcrt4|secur32|iphlpapi|netapi32|userenv|"
    r"powrprof|cfgmgr32|propsys|winhttp|wininet|psapi|dbghelp|cabinet|ncrypt|wintrust|wlanapi|"
    r"mscoree|sspicli|"
    r"msvcrt|ucrtbase|api-ms-win-[-\w.]+|ext-ms-win-[-\w.]+)\.dll$",
    re.IGNORECASE,
)


def die(msg):
    sys.exit("build-toolkit: " + msg)


# The runtime says this when built with the stock uam (app/Makefile builds
# its upscaler shaders with external/bin/o2n-uam only when that exists).
STOCK_UAM_TEXT = b"built without Ounce2NX's uam"


def lz4_block(src, size):
    """An LZ4 block, decompressed (the NSO's segments; stdlib only)."""
    dst = bytearray()
    i, n = 0, len(src)
    while i < n:
        tok = src[i]
        i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        dst += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | src[i + 1] << 8
        i += 2
        ml = tok & 15
        if ml == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        ml += 4
        start = len(dst) - off
        if off <= 0 or start < 0:
            raise ValueError("bad LZ4 offset")
        if off >= ml:
            dst += dst[start:start + ml]
        else:
            for k in range(ml):
                dst.append(dst[start + k])
    if len(dst) != size:
        raise ValueError("LZ4 block of the wrong size")
    return bytes(dst)


def nso_segments(path):
    """The text, ro and data segments of an NSO, decompressed."""
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"NSO0" or len(d) < 0x100:
        raise ValueError("not an NSO")
    flags = int.from_bytes(d[0xc:0x10], "little")
    out = b""
    for s in range(3):
        off = int.from_bytes(d[0x10 + 0x10 * s:0x14 + 0x10 * s], "little")
        size = int.from_bytes(d[0x18 + 0x10 * s:0x1c + 0x10 * s], "little")
        csize = int.from_bytes(d[0x60 + 4 * s:0x64 + 4 * s], "little")
        seg = d[off:off + csize]
        out += lz4_block(seg, size) if flags & (1 << s) else seg
    return out


def system_tag():
    # The same spelling as o2n_fetch.system_tag().
    sys.path.insert(0, os.path.join(ROOT, "tools", "engine"))
    import o2n_fetch
    return o2n_fetch.system_tag()


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def devkitpro_tool(name):
    own = os.path.join(ROOT, "external", "bin", name + EXE)
    if os.path.isfile(own):
        return own
    found = shutil.which(name)
    if found:
        return found
    dkp = os.environ.get("DEVKITPRO", "/opt/devkitpro")
    p = os.path.join(dkp, "tools", "bin", name + EXE)
    return p if os.path.isfile(p) else None


def pinned_hacbrewpack():
    """(url, commit, Mbed TLS version) that scripts/build-hacbrewpack.sh builds."""
    with open(os.path.join(ROOT, "scripts", "build-hacbrewpack.sh")) as f:
        text = f.read()
    url = re.search(r"^HBP_URL=(\S+)$", text, re.M)
    commit = re.search(r"^HBP_COMMIT=([0-9a-f]{40})$", text, re.M)
    mbed = re.search(r"^MBED_VERSION=([0-9.]+)$", text, re.M)
    if not url or not commit or not mbed:
        die("scripts/build-hacbrewpack.sh names no HBP_URL, HBP_COMMIT and MBED_VERSION")
    return url.group(1), commit.group(1), mbed.group(1)


HBP_SOURCE_README = """The source of the hacBrewPack in the Ounce2NX toolkit (GPL-2.0).

  hacBrewPack-{commit12}/      hacBrewPack at commit {commit} of
                              {url}, without src/mbedtls/
                              (its copy of Mbed TLS 2.6.1, which is not
                              built)
  mbedtls-{mbed}.tar.gz      Mbed TLS {mbed}, the official release archive
                              (Apache-2.0 OR GPL-2.0-or-later)
  build-hacbrewpack.sh        how the binary was built from these two: the
                              settings it turns on in Mbed TLS's config.h,
                              and the make calls
"""


def hacbrewpack_source(out):
    """Writes the source of the hacBrewPack the toolkit holds; its record."""
    url, commit, mbed = pinned_hacbrewpack()
    bin_dir = os.path.join(ROOT, "external", "bin")

    def stamp(ext):
        try:
            with open(os.path.join(bin_dir, "hacbrewpack" + EXE + ext)) as f:
                return f.read().strip()
        except OSError:
            return ""
    if stamp(".commit") != commit or stamp(".mbedtls") != mbed:
        die("external/bin/hacbrewpack was not built from commit %s with Mbed TLS %s (run "
            "scripts/build-hacbrewpack.sh)" % (commit[:12], mbed))
    src = os.path.join(ROOT, "external", "hacBrewPack-src")
    r = subprocess.run(["git", "-C", src, "rev-parse", "HEAD"], capture_output=True, text=True)
    if r.stdout.strip() != commit:
        die("external/hacBrewPack-src is not at commit %s" % commit[:12])
    tar = os.path.join(ROOT, "external", "mbedtls-%s.tar.gz" % mbed)
    if not os.path.isfile(tar):
        die("%s is missing (run scripts/build-hacbrewpack.sh)" % os.path.relpath(tar, ROOT))
    name = "hacbrewpack-source-%s.zip" % commit[:12]
    path = os.path.join(out, name)
    r = subprocess.run(["git", "-C", src, "archive", "--format=zip",
                        "--prefix=hacBrewPack-%s/" % commit[:12], "-o", path + ".tmp", commit,
                        "--", ".", ":(exclude)src/mbedtls"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        die("git archive of hacBrewPack failed: %s" % r.stderr.strip())
    # The added files carry the commit's time, so the zip is the same each build.
    r = subprocess.run(["git", "-C", src, "log", "-1", "--format=%ct", commit],
                       capture_output=True, text=True)
    when = time.gmtime(int(r.stdout.strip() or 0))[:6]
    readme = HBP_SOURCE_README.format(commit=commit, commit12=commit[:12], url=url, mbed=mbed)
    extras = [("README.txt", readme.encode()),
              ("build-hacbrewpack.sh",
               open(os.path.join(ROOT, "scripts", "build-hacbrewpack.sh"), "rb").read()),
              (os.path.basename(tar), open(tar, "rb").read())]
    win_script = os.path.join(ROOT, "scripts", "build-windows.py")
    if os.path.isfile(win_script):
        extras.append(("build-windows.py", open(win_script, "rb").read()))
    with zipfile.ZipFile(path + ".tmp", "a", zipfile.ZIP_DEFLATED) as z:
        for arc, data in extras:
            zi = zipfile.ZipInfo(arc, when)
            zi.create_system = 3
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            z.writestr(zi, data)
    os.replace(path + ".tmp", path)
    return name, {"url": url, "commit": commit, "license": "GPL-2.0", "source": name,
                  "mbedtls": mbed}


def collect():
    """[(path in the toolkit, file on disk)]."""
    out = []

    def need(rel, src, how):
        if not src or not os.path.isfile(src):
            die("%s is missing (%s)" % (rel, how))
        out.append((rel, src))

    need("build/o2n-game.nso", os.path.join(ROOT, "build", "o2n-game.nso"), "make")
    try:
        stock = STOCK_UAM_TEXT in nso_segments(out[-1][1])
    except (OSError, ValueError, IndexError) as e:
        die("build/o2n-game.nso cannot be read (%s)" % e)
    if stock:
        die("build/o2n-game.nso was built without Ounce2NX's uam, so its present upscalers are "
            "off: build external/bin/o2n-uam (scripts/build-shader-tools.sh --uam-only), then "
            "make clean and make")
    need("build/Ounce2NX.nro", os.path.join(ROOT, "build", "Ounce2NX.nro"), "make app")
    need("external/bin/hacbrewpack" + EXE,
         os.path.join(ROOT, "external", "bin", "hacbrewpack" + EXE), "scripts/build-hacbrewpack.sh")
    for t in ("npdmtool", "nacptool"):
        need("external/bin/" + t + EXE, devkitpro_tool(t), "devkitPro's switch-tools")
    need("external/bin/o2n-uam" + EXE, os.path.join(ROOT, "external", "bin", "o2n-uam" + EXE),
         "make shader-tools")
    if os.name == "nt":
        need("external/bin/o2n-mtp.exe", os.path.join(ROOT, "external", "bin", "o2n-mtp.exe"),
             "scripts/build-windows.py --mtp")
    xlate = os.path.join(ROOT, "external", "xlate")
    if not os.path.isfile(os.path.join(xlate, "o2n_xlate.dll")):
        die("external/xlate/o2n_xlate.dll is missing (make shader-tools)")
    if not any(os.path.isfile(os.path.join(xlate, n))
               for n in ("libcoreclr.so", "coreclr.dll", "libcoreclr.dylib")):
        die("external/xlate does not carry the .NET runtime (O2N_XLATE_SELF_CONTAINED=1 "
            "make shader-tools)")
    for dirpath, dirs, files in os.walk(xlate):
        dirs.sort()
        for f in sorted(files):
            if f.endswith(".pdb") or f == ".o2n-stamp":
                continue
            src = os.path.join(dirpath, f)
            out.append(("external/xlate/" + os.path.relpath(src, xlate).replace(os.sep, "/"),
                        src))
    return out


# Run as programs, outside external/bin.
EXECUTABLES = ("external/xlate/o2n_xlate", "external/xlate/o2n_xlate.exe")

# The oldest Linux a toolkit is for: Ubuntu 22.04.
OLDEST = {"GLIBC": (2, 35), "GLIBCXX": (3, 4, 30)}


def newest_versions(path):
    """{"GLIBC": (2, 34), ...}: the newest symbol version the ELF needs."""
    r = subprocess.run(["objdump", "-T", path], capture_output=True, text=True)
    if r.returncode != 0:
        die("objdump -T %s failed: %s" % (path, r.stderr.strip()))
    out = {}
    for lib, ver in re.findall(r"\b(GLIBC|GLIBCXX)_(\d+(?:\.\d+)+)\b", r.stdout):
        v = tuple(int(x) for x in ver.split("."))
        out[lib] = max(out.get(lib, v), v)
    return out


def check_libs(files):
    """Linux: each ELF links only PLAIN_LIBS, of versions Ubuntu 22.04 has."""
    if not shutil.which("objdump"):
        die("objdump (binutils) is needed to check the binaries' glibc versions")
    bad = []
    for rel, src in files:
        with open(src, "rb") as f:
            if f.read(4) != b"\x7fELF":
                continue
        r = subprocess.run(["ldd", src], capture_output=True, text=True)
        for line in r.stdout.splitlines():
            lib = line.strip().split(" ", 1)[0]
            # A library beside it goes with it (the .NET runtime's own).
            found = re.search(r"=> (\S+)", line)
            beside = found and os.path.dirname(os.path.abspath(found.group(1))) == \
                os.path.dirname(os.path.abspath(src))
            if lib and not PLAIN_LIBS.match(os.path.basename(lib)) and \
                    "statically" not in line and not beside:
                bad.append("%s links %s" % (rel, lib))
        for lib, v in sorted(newest_versions(src).items()):
            if v > OLDEST[lib]:
                bad.append("%s needs %s_%s (Ubuntu 22.04 has %s_%s)" % (
                    rel, lib, ".".join(map(str, v)), lib, ".".join(map(str, OLDEST[lib]))))
    if bad:
        die("not every Linux system has these:\n  " + "\n  ".join(bad) +
            "\n(build on an older system without them, or --allow-libs for a local test)")


def pe_imports(path):
    """DLL names imported by a Windows PE32/PE32+ binary, or [] for non-PE files."""
    try:
        with open(path, "rb") as f:
            d = f.read()
    except OSError:
        return []
    if len(d) < 0x40 or d[:2] != b"MZ":
        return []
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if pe + 24 > len(d) or d[pe:pe + 4] != b"PE\0\0":
        return []
    nsect = struct.unpack_from("<H", d, pe + 6)[0]
    optsz = struct.unpack_from("<H", d, pe + 20)[0]
    if pe + 24 + optsz > len(d) or optsz < 104:
        return []
    magic = struct.unpack_from("<H", d, pe + 24)[0]
    dd_off = pe + 24 + (112 if magic == 0x20B else 96)
    if dd_off + 16 > len(d):
        return []
    imp_rva, imp_size = struct.unpack_from("<II", d, dd_off + 8)
    if not imp_rva or not imp_size:
        return []
    sects = []
    soff = pe + 24 + optsz
    for i in range(nsect):
        if soff + i * 40 + 40 > len(d):
            break
        vsize, vrva, rsz, rptr = struct.unpack_from("<IIII", d, soff + i * 40 + 8)
        sects.append((vrva, max(vsize, rsz), rptr))

    def rva2off(rva):
        for vrva, vsz, rptr in sects:
            if vrva <= rva < vrva + vsz:
                return rptr + (rva - vrva)
        return None

    ioff = rva2off(imp_rva)
    if ioff is None:
        return []
    out = []
    while ioff + 20 <= len(d):
        orig, ts, fwd, name_rva, ft = struct.unpack_from("<IIIII", d, ioff)
        if not orig and not ts and not fwd and not name_rva and not ft:
            break
        if name_rva:
            no = rva2off(name_rva)
            if no is not None:
                end = d.find(b"\0", no)
                if end > no:
                    out.append(d[no:end].decode("ascii", "replace"))
        ioff += 20
    return out


def check_win_libs(files):
    """Windows: each PE binary links only WIN_SYSTEM_DLLS or DLLs beside it."""
    bad = []
    for rel, src in files:
        imps = pe_imports(src)
        if not imps:
            continue
        folder = os.path.dirname(os.path.abspath(src))
        try:
            beside = {n.lower() for n in os.listdir(folder)}
        except OSError:
            beside = set()
        for dll in imps:
            if not WIN_SYSTEM_DLLS.match(dll) and dll.lower() not in beside:
                bad.append("%s links %s" % (rel, dll))
    if bad:
        die("not every Windows system has these:\n  " + "\n  ".join(bad) +
            "\n(link statically or bundle the DLL beside it, or --allow-libs for a local test)")


def licences(files):
    """Adds build/licenses/: the licence texts of what the toolkit holds,
    with their index (scripts/collect-licenses.py)."""
    tmp = os.path.join(ROOT, "build", "toolkit-licenses")
    shutil.rmtree(tmp, ignore_errors=True)
    r = subprocess.run([sys.executable, "-I", os.path.join(ROOT, "scripts", "collect-licenses.py"),
                        "settings", "runtime", "tools", "--out", tmp])
    if r.returncode:
        die("the licence texts are incomplete (scripts/collect-licenses.py)")
    for dirpath, dirs, names in os.walk(tmp):
        dirs.sort()
        for n in sorted(names):
            src = os.path.join(dirpath, n)
            files.append(("build/licenses/" + os.path.relpath(src, tmp).replace(os.sep, "/"), src))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--commit", help="the checkout's commit (default: git rev-parse HEAD)")
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"))
    ap.add_argument("--allow-libs", action="store_true")
    ap.add_argument("--check", nargs="+", metavar="FILE")
    a = ap.parse_args()
    if a.check:
        if os.name == "nt":
            check_win_libs([(f, f) for f in a.check])
            print("build-toolkit: %d file(s) link only Windows system or bundled DLLs" % len(a.check))
        else:
            check_libs([(f, f) for f in a.check])
            print("build-toolkit: %d file(s) run on Ubuntu 22.04 and newer" % len(a.check))
        return
    a.out = os.path.abspath(a.out)  # git -C runs elsewhere
    commit = a.commit
    if not commit:
        r = subprocess.run(["git", "-C", ROOT, "rev-parse", "HEAD"], capture_output=True,
                           text=True)
        commit = r.stdout.strip()
    if not re.fullmatch(r"[0-9a-f]{40}", commit or ""):
        die("no commit (give --commit SHA)")
    osn, arch = system_tag()
    files = collect()
    if osn == "linux" and not a.allow_libs:
        check_libs(files)
    elif osn == "windows" and not a.allow_libs:
        check_win_libs(files)
    licences(files)
    os.makedirs(a.out, exist_ok=True)
    hbp_name, hbp = hacbrewpack_source(a.out)
    manifest = {"commit": commit, "os": osn, "arch": arch,
                "built": time.strftime("%Y-%m-%dT%H:%M:%S"),
                "files": {rel: sha256(src) for rel, src in files},
                "sources": {"hacbrewpack": hbp}}
    name = "ounce2nx-toolkit-%s-%s.zip" % (osn, arch)
    path = os.path.join(a.out, name)
    with zipfile.ZipFile(path + ".tmp", "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", json.dumps(manifest, indent=1))
        for rel, src in files:
            zi = zipfile.ZipInfo.from_file(src, rel)
            zi.compress_type = zipfile.ZIP_DEFLATED
            mode = 0o755 if rel.startswith("external/bin/") or rel in EXECUTABLES else 0o644
            zi.external_attr = (0o100000 | mode) << 16
            with open(src, "rb") as f:
                z.writestr(zi, f.read())
    os.replace(path + ".tmp", path)
    # SHA256SUMS: this system's line replaces its old one; others stay
    # (each system's job adds its own).
    sums = os.path.join(a.out, "SHA256SUMS")
    lines = {}
    if os.path.isfile(sums):
        for line in open(sums):
            parts = line.split()
            if len(parts) == 2:
                lines[parts[1]] = parts[0]
    lines[name] = sha256(path)
    lines[hbp_name] = sha256(os.path.join(a.out, hbp_name))
    with open(sums, "w") as f:
        for n in sorted(lines):
            f.write("%s  %s\n" % (lines[n], n))
    print("build-toolkit: %s (%d files, %.1f MiB) for commit %s" % (
        path, len(files), os.path.getsize(path) / 1048576, commit[:12]))


if __name__ == "__main__":
    main()
