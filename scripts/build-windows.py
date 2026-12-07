#!/usr/bin/env python3
"""Build Ounce2NX natively on Windows x86-64 and package the portable bundle.

All downloads, caches, temporary files, and build-only tools stay strictly
inside this repository (.tools/, .tmp/, external/, build/, dist/) so drive C:
is not filled up.

usage:
  python scripts/build-windows.py --all
  python scripts/build-windows.py --all --skip-switch-runtime   (CI windows job)
  python scripts/build-windows.py --uam --hacbrewpack --mtp --xlate --gui --toolkit --bundle
"""
import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TMP_DIR = os.path.join(ROOT, ".tmp")
TOOLS_DIR = os.path.join(ROOT, ".tools")
CACHE_DIR = os.path.join(TOOLS_DIR, "cache")

# Pinned downloads (verified by hash).
W64_URL = "https://github.com/skeeto/w64devkit/releases/download/v2.12.0/w64devkit-x64-2.12.0.7z.exe"
W64_SHA256 = "1d4842404cc394b15e49978707e8995c8ba29da366bcd2c34561381ddd556d5e"

WFB_URL = "https://github.com/lexxmark/winflexbison/releases/download/v2.5.26/win_flex_bison-2.5.26.zip"
WFB_SHA256 = "d6b348e63ef2a1101298ace92f70db4ce917af9ac85afd4e822bea9aa7f9e18a"

DOTNET10_URL = "https://builds.dotnet.microsoft.com/dotnet/Sdk/10.0.404/dotnet-sdk-10.0.404-win-x64.zip"
DOTNET10_SHA512 = (
    "330ddd2665b43cd2e428216a0d8ea1ac7bb19b5434fdc530e62010dc3b52823a"
    "620bf95489d628e1ed6f5122401793ee4887cca4a019122361a1231497f632ee"
)

PY_REL = "20261026"
PY_NAME = f"cpython-3.12.16+{PY_REL}"
PY_FILE = f"{PY_NAME}-x86_64-pc-windows-msvc-install_only.tar.gz"
PY_URL = (
    f"https://github.com/astral-sh/python-build-standalone/releases/download/"
    f"{PY_REL}/{PY_FILE.replace('+', '%2B')}"
)
PY_SHA256 = "590dfcbe3a34c07301e6332e13e2188b98655cd072b08afa45a7998dc4c22bc5"

UAM_URL = "https://github.com/devkitPro/uam"
UAM_COMMIT = "5a5afc2bae8b55409ab36ba45be63fcb73f68993"

HBP_URL = "https://github.com/gayhearts/hacBrewPack"
HBP_COMMIT = "1a5f378c1b5747c603f4a50a4a97d86cc7c05fd4"
MBED_VERSION = "2.16.12"
MBED_URL = f"https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/v{MBED_VERSION}.tar.gz"
MBED_SHA256 = "294871ab1864a65d0b74325e9219d5bcd6e91c34a3c59270c357bb9ae4d5c393"

SWITCH_TOOLS_URL = "https://github.com/switchbrew/switch-tools"
SWITCH_TOOLS_COMMIT = "22756068dd0ed6ff9734c59cb4f99ebd3f62555b"

BOREALIS_URL = "https://github.com/xfangfang/borealis"
BOREALIS_COMMIT = "a130966b0f8069f38397ccde5c14b0e9d64ae63e"

GLM_URL = "https://github.com/g-truc/glm/archive/refs/tags/0.9.9.7.tar.gz"
GLM_SHA256 = "2ec9e33a80b548892af64fbd84a947f93f0e725423b1b7bec600f808057a8239"

PFD_COMMIT = "c12ea8c9a727f5320a2b4570aee863bbede2a204"
PFD_BASE = f"https://raw.githubusercontent.com/samhocevar/portable-file-dialogs/{PFD_COMMIT}"
PFD_FILES = [
    ("portable-file-dialogs.h", "5cb1e6e63af588a274c676519be4cd763ce77904632c58a5b1393b438d1c7c6a"),
    ("COPYING", "d20ad7990610153b563c52681da860b8302afcf0778f75237f8815c07d05141f"),
]

FONTS_COMMIT = "ba3013d72a8419a22c758cc51c44e04ac7ea565b"
FONTS_BASE = f"https://raw.githubusercontent.com/IBM/plex/{FONTS_COMMIT}/packages"
FONTS_FILES = [
    ("IBMPlexSans-Regular.ttf", "plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf",
     "b47ebd72b5ce53b60f909033ff84d6fc12358cc147e2981f8c321ad3f36246b6"),
    ("IBMPlexSans-SemiBold.ttf", "plex-sans/fonts/complete/ttf/IBMPlexSans-SemiBold.ttf",
     "c51119b25f4a296da2b66edf3201b9aa1735091ed7efc1fca0313346f3851a4d"),
    ("IBMPlexMono-Regular.ttf", "plex-mono/fonts/complete/ttf/IBMPlexMono-Regular.ttf",
     "7c6fbddca4b700be918f5f6183d9bd4464fa427fe435f0b480d77fe2bb8c5a43"),
    ("OFL.txt", "plex-sans/fonts/complete/ttf/license.txt",
     "91c25c350d3cac39da2736d74f7ba37ef648f5237a4e330a240615bc8d8c4360"),
]


def die(msg):
    sys.exit("build-windows: " + msg)


def base_env():
    """Environment with every cache and temp directory confined to this repo."""
    for d in (TMP_DIR, TOOLS_DIR, CACHE_DIR,
              os.path.join(TOOLS_DIR, "pip-cache"),
              os.path.join(TOOLS_DIR, "nuget"),
              os.path.join(TOOLS_DIR, "dotnet-home"),
              os.path.join(TOOLS_DIR, "xdg-cache")):
        os.makedirs(d, exist_ok=True)
    e = dict(os.environ)
    e["TEMP"] = TMP_DIR
    e["TMP"] = TMP_DIR
    e["TMPDIR"] = TMP_DIR
    e["PIP_CACHE_DIR"] = os.path.join(TOOLS_DIR, "pip-cache")
    e["NUGET_PACKAGES"] = os.path.join(TOOLS_DIR, "nuget")
    e["DOTNET_CLI_HOME"] = os.path.join(TOOLS_DIR, "dotnet-home")
    e["XDG_CACHE_HOME"] = os.path.join(TOOLS_DIR, "xdg-cache")
    e["DOTNET_SKIP_FIRST_TIME_EXPERIENCE"] = "1"
    e["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
    return e


def file_hash(path, algo="sha256"):
    h = hashlib.new(algo)
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def download(url, dst, want_hash, algo="sha256"):
    if os.path.isfile(dst) and file_hash(dst, algo) == want_hash:
        return dst
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    print(f"build-windows: downloading {os.path.basename(dst)}", flush=True)
    part = dst + ".part"
    req = urllib.request.Request(url, headers={"User-Agent": "Ounce2NX-build"})
    with urllib.request.urlopen(req, timeout=300) as r, open(part, "wb") as f:
        shutil.copyfileobj(r, f, 1 << 16)
    got = file_hash(part, algo)
    if got != want_hash:
        os.remove(part)
        die(f"{os.path.basename(dst)} {algo} mismatch: got {got}, want {want_hash}")
    os.replace(part, dst)
    return dst


def run(cmd, cwd=None, env=None, check=True, capture=False):
    e = env if env is not None else base_env()
    r = subprocess.run(cmd, cwd=cwd or ROOT, env=e, capture_output=capture, text=capture)
    if check and r.returncode != 0:
        if capture:
            sys.stderr.write((r.stdout or "")[-4000:] + "\n" + (r.stderr or "")[-4000:] + "\n")
        die(f"command failed ({r.returncode}): {' '.join(cmd)}")
    return r


def stamp_of(extra, paths):
    h = hashlib.sha256()
    h.update((extra + "\n").encode())
    files = []
    for p in paths:
        if os.path.isfile(p):
            files.append(p)
        elif os.path.isdir(p):
            for dp, dns, fns in os.walk(p):
                dns[:] = sorted(d for d in dns if d not in ("bin", "obj", "__pycache__"))
                for fn in sorted(fns):
                    if not fn.endswith(".pyc"):
                        files.append(os.path.join(dp, fn))
    for f in sorted(files):
        rel = os.path.relpath(f, ROOT).replace(os.sep, "/")
        h.update(f"{file_hash(f)}  {rel}\n".encode())
    return h.hexdigest()[:16]


def is_stale(target, stamp_file, want, force):
    if force or not os.path.exists(target):
        return True
    try:
        return open(stamp_file, encoding="utf-8").read().strip() != want
    except OSError:
        return True


def check_pe(*paths):
    run([sys.executable, "-I", os.path.join(ROOT, "scripts", "build-toolkit.py"), "--check", *paths])


# --- toolchain discovery & repo-local bootstrap -----------------------------

_VS_CACHE = None


def find_vs_env():
    """Return (vs_env, cmake_exe, ninja_exe) for native MSVC x64 builds."""
    global _VS_CACHE
    if _VS_CACHE is not None:
        return _VS_CACHE
    candidates = []
    vswhere = r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if os.path.isfile(vswhere):
        r = subprocess.run(
            [vswhere, "-all", "-products", "*",
             "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
             "-property", "installationPath"],
            capture_output=True, text=True,
        )
        for line in r.stdout.splitlines():
            if line.strip():
                candidates.append(line.strip())
    for p in (
        r"D:\Visual Studio",
        r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise",
        r"C:\Program Files\Microsoft Visual Studio\2022\Professional",
        r"C:\Program Files\Microsoft Visual Studio\2022\Community",
        r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools",
        r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools",
    ):
        if os.path.isdir(p) and p not in candidates:
            candidates.append(p)
    vcvars = None
    vs_root = None
    for c in candidates:
        b = os.path.join(c, "VC", "Auxiliary", "Build", "vcvars64.bat")
        if os.path.isfile(b):
            vcvars = b
            vs_root = c
            break
    if not vcvars:
        die("Visual Studio C++ x64 build tools (vcvars64.bat) not found")

    e = base_env()
    r = subprocess.run(f'call "{vcvars}" && set', shell=True, env=e, capture_output=True, text=True)
    if r.returncode != 0:
        die(f"vcvars64.bat failed: {r.stderr}")
    vs_env = {}
    for line in r.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            vs_env[k] = v
    vs_env.update({k: e[k] for k in ("TEMP", "TMP", "TMPDIR", "PIP_CACHE_DIR", "NUGET_PACKAGES",
                                     "DOTNET_CLI_HOME", "XDG_CACHE_HOME")})

    # Prefer VS's native Windows cmake/ninja over any MSYS2/Cygwin cmake on PATH.
    cmake_exe = os.path.join(
        vs_root, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "CMake", "bin",
        "cmake.exe",
    )
    ninja_exe = os.path.join(
        vs_root, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "Ninja", "ninja.exe",
    )
    if not os.path.isfile(cmake_exe):
        for p in (r"C:\Program Files\CMake\bin\cmake.exe", shutil.which("cmake", path=vs_env.get("PATH", ""))):
            if p and os.path.isfile(p) and "msys2" not in p.lower():
                cmake_exe = p
                break
    if not os.path.isfile(ninja_exe):
        venv_ninja = os.path.join(ensure_build_venv(), "Scripts", "ninja.exe")
        if os.path.isfile(venv_ninja):
            ninja_exe = venv_ninja
        else:
            p = shutil.which("ninja", path=vs_env.get("PATH", ""))
            if p and "msys2" not in p.lower():
                ninja_exe = p
    if not os.path.isfile(cmake_exe) or not os.path.isfile(ninja_exe):
        die(f"native Windows cmake/ninja not found (cmake={cmake_exe}, ninja={ninja_exe})")
    _VS_CACHE = (vs_env, cmake_exe, ninja_exe)
    return _VS_CACHE


def ensure_w64devkit():
    """Return bin dir of portable w64devkit MinGW-w64 inside .tools/."""
    dest = os.path.join(TOOLS_DIR, "w64devkit")
    for cand in (os.path.join(dest, "w64devkit", "bin"), os.path.join(dest, "bin")):
        if os.path.isfile(os.path.join(cand, "gcc.exe")):
            return cand
    sfx = download(W64_URL, os.path.join(CACHE_DIR, "w64devkit-x64-2.12.0.7z.exe"), W64_SHA256)
    os.makedirs(dest, exist_ok=True)
    print("build-windows: unpacking w64devkit into .tools/w64devkit", flush=True)
    run([sfx, "-y", f"-o{dest}"])
    for cand in (os.path.join(dest, "w64devkit", "bin"), os.path.join(dest, "bin")):
        if os.path.isfile(os.path.join(cand, "gcc.exe")):
            return cand
    die("w64devkit did not unpack gcc.exe")


def ensure_winflexbison():
    """Return dir containing bison.exe and flex.exe inside .tools/winflexbison."""
    dest = os.path.join(TOOLS_DIR, "winflexbison")
    if os.path.isfile(os.path.join(dest, "bison.exe")) and os.path.isfile(os.path.join(dest, "flex.exe")):
        return dest
    zp = download(WFB_URL, os.path.join(CACHE_DIR, "win_flex_bison-2.5.26.zip"), WFB_SHA256)
    os.makedirs(dest, exist_ok=True)
    with zipfile.ZipFile(zp) as zf:
        zf.extractall(dest)
    shutil.copy2(os.path.join(dest, "win_bison.exe"), os.path.join(dest, "bison.exe"))
    shutil.copy2(os.path.join(dest, "win_flex.exe"), os.path.join(dest, "flex.exe"))
    return dest


def ensure_build_venv():
    """Local Python venv inside .tools/build-venv with mako, meson, ninja, setuptools."""
    venv = os.path.join(TOOLS_DIR, "build-venv")
    py = os.path.join(venv, "Scripts", "python.exe")
    mark = os.path.join(venv, ".o2n-ready")
    if os.path.isfile(py) and os.path.isfile(mark):
        return venv
    print("build-windows: setting up .tools/build-venv (mako, meson, ninja, setuptools)", flush=True)
    if not os.path.isfile(py):
        run([sys.executable, "-m", "venv", venv])
    run([py, "-m", "pip", "install", "--quiet", "--disable-pip-version-check",
         "mako", "meson", "ninja", "setuptools"])
    with open(mark, "w", encoding="utf-8") as f:
        f.write("ok\n")
    return venv


def ensure_dotnet10():
    """Return (dotnet_exe, dotnet_root) with .NET 10 SDK (portable in .tools/dotnet if needed)."""
    e = base_env()
    sys_dn = shutil.which("dotnet")
    if sys_dn:
        r = subprocess.run([sys_dn, "--list-sdks"], capture_output=True, text=True, env=e)
        if re.search(r"^10\.", r.stdout, re.M):
            return sys_dn, os.path.dirname(os.path.realpath(sys_dn))
    dest = os.path.join(TOOLS_DIR, "dotnet")
    dn = os.path.join(dest, "dotnet.exe")
    if not os.path.isfile(dn):
        zp = download(DOTNET10_URL, os.path.join(CACHE_DIR, "dotnet-sdk-10.0.404-win-x64.zip"),
                      DOTNET10_SHA512, algo="sha512")
        print("build-windows: unpacking portable .NET 10 SDK into .tools/dotnet", flush=True)
        os.makedirs(dest, exist_ok=True)
        with zipfile.ZipFile(zp) as zf:
            zf.extractall(dest)
    if not os.path.isfile(dn):
        die("portable .NET 10 SDK did not unpack dotnet.exe")
    return dn, dest


def fetch_gui_deps():
    bdir = os.path.join(ROOT, "external", "borealis")
    if not os.path.isdir(os.path.join(bdir, ".git")):
        os.makedirs(os.path.join(ROOT, "external"), exist_ok=True)
        run(["git", "clone", "--quiet", BOREALIS_URL, bdir])
    cur = run(["git", "-C", bdir, "rev-parse", "HEAD"], capture=True, check=False).stdout.strip()
    if cur != BOREALIS_COMMIT:
        run(["git", "-C", bdir, "fetch", "--quiet", "origin", BOREALIS_COMMIT], check=False)
        run(["git", "-C", bdir, "checkout", "--quiet", "--force", BOREALIS_COMMIT])
    run(["git", "-C", bdir, "submodule", "update", "--init", "--depth", "1", "library/lib/extern/SDL"])

    pfd_dir = os.path.join(ROOT, "external", "portable-file-dialogs")
    for name, h in PFD_FILES:
        download(f"{PFD_BASE}/{name}", os.path.join(pfd_dir, name), h)

    fonts_dir = os.path.join(ROOT, "external", "fonts")
    for name, rel, h in FONTS_FILES:
        download(f"{FONTS_BASE}/{rel}", os.path.join(fonts_dir, name), h)


# --- build targets ----------------------------------------------------------

def build_uam(force=False):
    patch = os.path.join(ROOT, "tools", "shaders", "uam", "o2n-uam.patch")
    out_bin = os.path.join(ROOT, "external", "bin", "o2n-uam.exe")
    stamp = stamp_of(UAM_COMMIT, [patch])
    if not is_stale(out_bin, out_bin + ".stamp", stamp, force):
        print(f"build-windows: o2n-uam.exe already built ({out_bin})", flush=True)
        return
    print("build-windows: building external/bin/o2n-uam.exe", flush=True)
    w64 = ensure_w64devkit()
    wfb = ensure_winflexbison()
    venv = ensure_build_venv()
    vscripts = os.path.join(venv, "Scripts")

    src = os.path.join(ROOT, "external", "uam-src")
    if not os.path.isdir(os.path.join(src, ".git")):
        os.makedirs(os.path.join(ROOT, "external"), exist_ok=True)
        run(["git", "clone", "--quiet", UAM_URL, src])
    run(["git", "-C", src, "fetch", "--quiet", "origin"])
    run(["git", "-C", src, "checkout", "--quiet", "--force", UAM_COMMIT])
    run(["git", "-C", src, "clean", "--quiet", "-fdx", "-e", "build"])
    run(["git", "-C", src, "apply", patch])
    # uam --o2n-id prints this source identity (not tracked: git clean removes it).
    with open(os.path.join(src, "source", "o2n_id.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f'#define O2N_UAM_ID "{stamp}"\n')

    e = base_env()
    e["PATH"] = os.pathsep.join([w64, wfb, vscripts, r"C:\Windows\System32", r"C:\Windows"])
    e["CC"] = os.path.join(w64, "gcc.exe")
    e["CXX"] = os.path.join(w64, "g++.exe")
    e["AR"] = os.path.join(w64, "ar.exe")
    e["STRIP"] = os.path.join(w64, "strip.exe")

    bdir = os.path.join(src, "build")
    if force and os.path.isdir(bdir):
        shutil.rmtree(bdir)
    if not os.path.isfile(os.path.join(bdir, "build.ninja")):
        run([
            os.path.join(vscripts, "meson.exe"), "setup", "--buildtype=release",
            "-Dc_link_args=-static -static-libgcc",
            "-Dcpp_link_args=-static -static-libgcc -static-libstdc++",
            bdir, src,
        ], env=e)
    epoch = run(["git", "-C", src, "show", "-s", "--format=%ct", "HEAD"], capture=True).stdout.strip()
    e["SOURCE_DATE_EPOCH"] = epoch
    run([os.path.join(vscripts, "ninja.exe"), "-C", bdir], env=e)

    built = os.path.join(bdir, "uam.exe")
    if not os.path.isfile(built):
        die("uam.exe was not produced by ninja")
    os.makedirs(os.path.dirname(out_bin), exist_ok=True)
    # Record the outgoing binary's shbuild file_hash + stamp in .history so
    # earlier work dirs built on this machine keep unaffected shaders.
    if os.path.isfile(out_bin) and os.path.isfile(out_bin + ".stamp"):
        old_stamp = open(out_bin + ".stamp", encoding="utf-8").read().strip()
        if old_stamp:
            h = hashlib.sha256()
            h.update(os.path.basename(out_bin).encode() + b"\0")
            with open(out_bin, "rb") as f:
                for block in iter(lambda: f.read(1 << 20), b""):
                    h.update(block)
            line = f"{h.hexdigest()[:16]} {old_stamp}"
            hist = out_bin + ".history"
            existing = set()
            if os.path.isfile(hist):
                existing = {ln.strip() for ln in open(hist, encoding="utf-8")}
            if line not in existing:
                with open(hist, "a", encoding="utf-8", newline="\n") as f:
                    f.write(line + "\n")
    shutil.copy2(built, out_bin + ".tmp")
    os.replace(out_bin + ".tmp", out_bin)
    with open(out_bin + ".stamp", "w", encoding="utf-8", newline="\n") as f:
        f.write(stamp + "\n")
    got_id = run([out_bin, "--o2n-id"], capture=True).stdout.strip()
    if got_id != stamp:
        die(f"built {out_bin} printed --o2n-id '{got_id}', expected '{stamp}'")
    check_pe(out_bin)
    print(f"build-windows: built {out_bin} (id {got_id})", flush=True)


def build_hacbrewpack(force=False):
    out_bin = os.path.join(ROOT, "external", "bin", "hacbrewpack.exe")
    def read_s(ext):
        try:
            return open(out_bin + ext, encoding="utf-8").read().strip()
        except OSError:
            return ""
    if not force and os.path.isfile(out_bin) and read_s(".commit") == HBP_COMMIT and read_s(".mbedtls") == MBED_VERSION:
        print(f"build-windows: hacbrewpack.exe already built ({out_bin})", flush=True)
        return
    print("build-windows: building external/bin/hacbrewpack.exe (Mbed TLS 2.16.12)", flush=True)
    w64 = ensure_w64devkit()
    e = base_env()
    e["PATH"] = os.pathsep.join([w64, r"C:\Windows\System32", r"C:\Windows"])

    src = os.path.join(ROOT, "external", "hacBrewPack-src")
    if not os.path.isdir(os.path.join(src, ".git")):
        os.makedirs(src, exist_ok=True)
        run(["git", "init", "--quiet", src])
        run(["git", "-C", src, "remote", "add", "origin", HBP_URL])
    cur = run(["git", "-C", src, "rev-parse", "-q", "--verify", "HEAD"], capture=True, check=False).stdout.strip()
    if cur != HBP_COMMIT:
        run(["git", "-C", src, "fetch", "--quiet", "--depth", "1", "origin", HBP_COMMIT])
        run(["git", "-C", src, "checkout", "--quiet", "--force", "FETCH_HEAD"])

    cfg_mk = os.path.join(src, "src", "config.mk")
    if not os.path.isfile(cfg_mk):
        shutil.copy2(os.path.join(src, "src", "config.mk.template"), cfg_mk)

    mbed_tar = os.path.join(ROOT, "external", f"mbedtls-{MBED_VERSION}.tar.gz")
    download(MBED_URL, mbed_tar, MBED_SHA256)
    mbed_dir = os.path.join(ROOT, "external", "mbedtls-src")
    if os.path.isdir(mbed_dir):
        shutil.rmtree(mbed_dir)
    os.makedirs(mbed_dir, exist_ok=True)
    with tarfile.open(mbed_tar, "r:gz") as tf:
        for member in tf.getmembers():
            parts = member.name.split("/", 1)
            if len(parts) < 2 or not parts[1]:
                continue
            member.name = parts[1]
            tf.extract(member, mbed_dir)

    config_h = os.path.join(mbed_dir, "include", "mbedtls", "config.h")
    text = open(config_h, encoding="utf-8").read()
    text = re.sub(r"^//#define MBEDTLS_CMAC_C$", "#define MBEDTLS_CMAC_C", text, flags=re.M)
    text = re.sub(r"^//#define MBEDTLS_CHECK_PARAMS$", "#define MBEDTLS_CHECK_PARAMS", text, flags=re.M)
    text = re.sub(
        r"^//#define MBEDTLS_PARAM_FAILED\( cond \) *assert\( cond \)$",
        "#define MBEDTLS_PARAM_FAILED( cond ) ((void) 0)",
        text, flags=re.M,
    )
    with open(config_h, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    for opt in ("MBEDTLS_CMAC_C", "MBEDTLS_CHECK_PARAMS", "MBEDTLS_CIPHER_MODE_XTS",
                "MBEDTLS_CIPHER_MODE_CTR", "MBEDTLS_PKCS1_V21"):
        if not re.search(rf"^#define {opt}$", text, re.M):
            die(f"Mbed TLS config.h does not enable {opt}")
    if not re.search(r"^#define MBEDTLS_PARAM_FAILED\( cond \) \(\(void\) 0\)$", text, re.M):
        die("Mbed TLS config.h does not set MBEDTLS_PARAM_FAILED")

    jobs = str(os.cpu_count() or 4)
    make = os.path.join(w64, "make.exe")
    run([make, "-C", os.path.join(mbed_dir, "library"), f"-j{jobs}", "libmbedcrypto.a",
         "CC=gcc", "AR=ar"], env=e)

    hbp_src = os.path.join(src, "src")
    for p in glob.glob(os.path.join(hbp_src, "*.o")) + [
        os.path.join(hbp_src, "hacbrewpack"), os.path.join(hbp_src, "hacbrewpack.exe")
    ]:
        if os.path.isfile(p):
            os.remove(p)

    # Compile all hacBrewPack objects against Mbed TLS 2.16.12 and link statically.
    objs = ["sha.o", "aes.o", "extkeys.o", "pki.o", "utils.o", "main.o", "filepath.o",
            "ConvertUTF.o", "nca.o", "romfs.o", "pfs0.o", "ivfc.o", "nacp.o", "npdm.o",
            "cnmt.o", "rsa.o"]
    inc = os.path.join(mbed_dir, "include").replace("\\", "/")
    libdir = os.path.join(mbed_dir, "library").replace("\\", "/")
    run([make, "-C", hbp_src, f"-j{jobs}", *objs, "CC=gcc",
         f"INCLUDE=-I{inc}"], env=e)
    built = os.path.join(hbp_src, "hacbrewpack.exe")
    run([os.path.join(w64, "gcc.exe"), "-static", "-o", built, *objs,
         f"-L{libdir}", "-lmbedcrypto"], cwd=hbp_src, env=e)

    syms = run([os.path.join(w64, "nm.exe"), built], env=e, capture=True).stdout
    if (not re.search(r" T mbedtls_platform_zeroize$", syms, re.M)
            or re.search(r" T mbedtls_gf128mul_x_ble$", syms, re.M)):
        die("hacbrewpack.exe is not linked against Mbed TLS 2.16.12")

    os.makedirs(os.path.dirname(out_bin), exist_ok=True)
    shutil.copy2(built, out_bin + ".tmp")
    os.replace(out_bin + ".tmp", out_bin)
    with open(out_bin + ".commit", "w", encoding="utf-8") as f:
        f.write(HBP_COMMIT + "\n")
    with open(out_bin + ".mbedtls", "w", encoding="utf-8") as f:
        f.write(MBED_VERSION + "\n")
    check_pe(out_bin)
    print(f"build-windows: built {out_bin}", flush=True)


def build_switch_tools(force=False):
    bin_dir = os.path.join(ROOT, "external", "bin")
    os.makedirs(bin_dir, exist_ok=True)
    npdm_dst = os.path.join(bin_dir, "npdmtool.exe")
    nacp_dst = os.path.join(bin_dir, "nacptool.exe")
    if not force and os.path.isfile(npdm_dst) and os.path.isfile(nacp_dst):
        print("build-windows: npdmtool.exe and nacptool.exe already present", flush=True)
        return
    dkp = os.environ.get("DEVKITPRO") or r"C:\devkitPro"
    if not os.path.isdir(dkp) and os.path.isdir(r"C:\devkitPro"):
        dkp = r"C:\devkitPro"
    dkp_npdm = os.path.join(dkp, "tools", "bin", "npdmtool.exe")
    dkp_nacp = os.path.join(dkp, "tools", "bin", "nacptool.exe")
    if os.path.isfile(dkp_npdm) and os.path.isfile(dkp_nacp):
        print("build-windows: copying npdmtool.exe and nacptool.exe from devkitPro", flush=True)
        shutil.copy2(dkp_npdm, npdm_dst)
        shutil.copy2(dkp_nacp, nacp_dst)
        check_pe(npdm_dst, nacp_dst)
        return

    print("build-windows: building npdmtool.exe and nacptool.exe from switch-tools", flush=True)
    w64 = ensure_w64devkit()
    e = base_env()
    e["PATH"] = os.pathsep.join([w64, r"C:\Windows\System32", r"C:\Windows"])
    src = os.path.join(ROOT, "external", "switch-tools-src")
    if not os.path.isdir(os.path.join(src, ".git")):
        os.makedirs(src, exist_ok=True)
        run(["git", "init", "--quiet", src])
        run(["git", "-C", src, "remote", "add", "origin", SWITCH_TOOLS_URL])
    cur = run(["git", "-C", src, "rev-parse", "-q", "--verify", "HEAD"], capture=True, check=False).stdout.strip()
    if cur != SWITCH_TOOLS_COMMIT:
        run(["git", "-C", src, "fetch", "--quiet", "--depth", "1", "origin", SWITCH_TOOLS_COMMIT])
        run(["git", "-C", src, "checkout", "--quiet", "--force", "FETCH_HEAD"])

    gcc = os.path.join(w64, "gcc.exe")
    sdir = os.path.join(src, "src")
    run([gcc, "-O2", "-static", "-DPACKAGE_VERSION=\"1.14.0\"", f"-I{sdir}",
         os.path.join(sdir, "npdmtool.c"), os.path.join(sdir, "cJSON.c"),
         "-o", npdm_dst, "-lm"], env=e)
    run([gcc, "-O2", "-static", "-DPACKAGE_VERSION=\"1.14.0\"", f"-I{sdir}",
         os.path.join(sdir, "nacptool.c"), "-o", nacp_dst], env=e)
    check_pe(npdm_dst, nacp_dst)
    print("build-windows: built npdmtool.exe and nacptool.exe", flush=True)


def build_mtp(force=False):
    out_bin = os.path.join(ROOT, "external", "bin", "o2n-mtp.exe")
    stamp = stamp_of("mtp-v1", [os.path.join(ROOT, "src", "mtp")])
    if not is_stale(out_bin, out_bin + ".stamp", stamp, force):
        print(f"build-windows: o2n-mtp.exe already built ({out_bin})", flush=True)
        return
    print("build-windows: building external/bin/o2n-mtp.exe", flush=True)
    vs_env, cmake_exe, ninja_exe = find_vs_env()
    bdir = os.path.join(ROOT, "build", "mtp")
    if force and os.path.isdir(bdir):
        shutil.rmtree(bdir)
    if not os.path.isfile(os.path.join(bdir, "build.ninja")):
        run([cmake_exe, "-S", os.path.join(ROOT, "src", "mtp"), "-B", bdir, "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={ninja_exe}", "-DCMAKE_BUILD_TYPE=Release"], env=vs_env)
    run([ninja_exe, "-C", bdir, "o2n-mtp"], env=vs_env)
    os.makedirs(os.path.dirname(out_bin), exist_ok=True)
    shutil.copy2(os.path.join(bdir, "o2n-mtp.exe"), out_bin + ".tmp")
    os.replace(out_bin + ".tmp", out_bin)
    with open(out_bin + ".stamp", "w", encoding="utf-8") as f:
        f.write(stamp + "\n")
    check_pe(out_bin)
    print(f"build-windows: built {out_bin}", flush=True)


def build_xlate(force=False):
    out_dir = os.path.join(ROOT, "external", "xlate")
    stamp = stamp_of("xlate-win-sc1", [
        os.path.join(ROOT, "tools", "shaders", "xlate"),
        os.path.join(ROOT, "third_party", "ryujinx-shader"),
    ])
    dll = os.path.join(out_dir, "o2n_xlate.dll")
    exe = os.path.join(out_dir, "o2n_xlate.exe")
    if not is_stale(exe, os.path.join(out_dir, ".o2n-stamp"), stamp, force) and os.path.isfile(dll):
        print(f"build-windows: o2n_xlate.exe already built ({exe})", flush=True)
        return
    print("build-windows: publishing self-contained external/xlate/o2n_xlate.exe (.NET 10 win-x64)", flush=True)
    dn_exe, dn_root = ensure_dotnet10()
    e = base_env()
    e["DOTNET_ROOT"] = dn_root
    e["PATH"] = dn_root + os.pathsep + e.get("PATH", "")
    if os.path.isdir(out_dir):
        shutil.rmtree(out_dir)
    run([
        dn_exe, "publish", os.path.join(ROOT, "tools", "shaders", "xlate", "o2n_xlate.csproj"),
        "-c", "Release", "--nologo", "-o", out_dir,
        "--artifacts-path", os.path.join(ROOT, "external", "xlate-build"),
        "-r", "win-x64", "--self-contained", "true", "-p:InvariantGlobalization=true",
        "-nodeReuse:false", "-p:UseSharedCompilation=false",
        "-p:IncludeSourceRevisionInInformationalVersion=false",
    ], env=e)

    lic_dir = os.path.join(out_dir, "licenses")
    os.makedirs(lic_dir, exist_ok=True)
    for fname in ("LICENSE.txt", "ThirdPartyNotices.txt"):
        src = os.path.join(dn_root, fname)
        if not os.path.isfile(src):
            die(f"missing .NET runtime licence {fname} in {dn_root}")
        shutil.copy2(src, os.path.join(lic_dir, f"dotnet-{fname}"))

    with open(os.path.join(out_dir, ".o2n-stamp"), "w", encoding="utf-8") as f:
        f.write(stamp + "\n")
    run([exe, "selftest"], env=e)
    print(f"build-windows: built and selftest-passed {exe}", flush=True)


def build_switch_runtime(force=False):
    nso = os.path.join(ROOT, "build", "o2n-game.nso")
    nro = os.path.join(ROOT, "build", "Ounce2NX.nro")
    if not force and os.path.isfile(nso) and os.path.isfile(nro):
        elf = os.path.join(ROOT, "build", "o2n-game.elf")
        if os.path.isfile(elf) and b"built without Ounce2NX's uam" not in open(elf, "rb").read():
            print("build-windows: Switch runtime and settings app already built", flush=True)
            return
    fetch_gui_deps()
    dkp = os.environ.get("DEVKITPRO") or r"C:\devkitPro"
    if not os.path.isdir(dkp) and os.path.isdir(r"C:\devkitPro"):
        dkp = r"C:\devkitPro"
    bash = os.path.join(dkp, "msys2", "usr", "bin", "bash.exe")
    if not os.path.isfile(bash):
        die(f"devkitPro MSYS2 bash not found at {bash} (pass --skip-switch-runtime if prebuilt)")
    print("build-windows: building Switch runtime (o2n-game.nso) and settings app (Ounce2NX.nro)", flush=True)

    def msys_path(p):
        p = os.path.abspath(p).replace("\\", "/")
        if len(p) >= 2 and p[1] == ":":
            return "/" + p[0].lower() + p[2:]
        return p

    e = base_env()
    e["MSYSTEM"] = "MSYS"
    e["CHERE_INVOKING"] = "1"
    e["DEVKITPRO"] = "/opt/devkitpro"
    e["TMPDIR"] = msys_path(TMP_DIR)
    e["TEMP"] = TMP_DIR
    e["TMP"] = TMP_DIR

    # If devkitPro's switch-glm header-only package isn't installed, unpack GLM 0.9.9.7
    # into .tools/glm and expose it via CPLUS_INCLUDE_PATH (no writes to C:\devkitPro).
    if not os.path.isfile(os.path.join(dkp, "portlibs", "switch", "include", "glm", "vec2.hpp")):
        glm_dir = os.path.join(TOOLS_DIR, "glm")
        if not os.path.isfile(os.path.join(glm_dir, "glm", "vec2.hpp")):
            glm_tar = download(GLM_URL, os.path.join(CACHE_DIR, "glm-0.9.9.7.tar.gz"), GLM_SHA256)
            os.makedirs(glm_dir, exist_ok=True)
            with tarfile.open(glm_tar, "r:gz") as tf:
                for member in tf.getmembers():
                    parts = member.name.split("/", 1)
                    if len(parts) < 2 or not parts[1]:
                        continue
                    member.name = parts[1]
                    tf.extract(member, glm_dir)
        e["CPLUS_INCLUDE_PATH"] = glm_dir.replace("\\", "/")

    # devkitPro's MSYS2 often omits GNU patch and MSYS2 python3; provide tiny
    # wrappers in .tools/msys-bin/ so make app works out of the box on Windows.
    shim_dir = os.path.join(TOOLS_DIR, "msys-bin")
    os.makedirs(shim_dir, exist_ok=True)
    if not os.path.isfile(os.path.join(dkp, "msys2", "usr", "bin", "python3.exe")):
        sh_py3 = os.path.join(shim_dir, "python3")
        with open(sh_py3, "w", encoding="utf-8", newline="\n") as f:
            f.write(
                "#!/usr/bin/env bash\n"
                "args=()\n"
                "for a in \"$@\"; do\n"
                "  if [[ \"$a\" =~ ^/[a-zA-Z]/ ]]; then args+=(\"$(cygpath -m \"$a\")\"); else args+=(\"$a\"); fi\n"
                "done\n"
                f'exec "{msys_path(sys.executable)}" "${{args[@]}}"\n'
            )
    if not os.path.isfile(os.path.join(dkp, "msys2", "usr", "bin", "patch.exe")):
        py_patch = os.path.join(shim_dir, "o2n_patch.py")
        with open(py_patch, "w", encoding="utf-8", newline="\n") as f:
            f.write(
                "import re, sys\n"
                "args = sys.argv[1:]\n"
                "out = None; pos = []; i = 0\n"
                "while i < len(args):\n"
                "    a = args[i]\n"
                "    if a == '-o': out = args[i+1]; i += 2\n"
                "    elif a in ('-r', '-i', '-p'): i += 2\n"
                "    elif a.startswith('-'): i += 1\n"
                "    else: pos.append(a); i += 1\n"
                "orig, diff = pos[0], pos[1]\n"
                "src = open(orig, 'r', encoding='utf-8', newline='').readlines()\n"
                "patch_lines = open(diff, 'r', encoding='utf-8', newline='').readlines()\n"
                "res = []; cur = 0; idx = 0\n"
                "while idx < len(patch_lines):\n"
                "    m = re.match(r'^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@', patch_lines[idx])\n"
                "    if not m: idx += 1; continue\n"
                "    s0 = int(m.group(1)) - 1; idx += 1\n"
                "    res.extend(src[cur:s0]); cur = s0\n"
                "    while idx < len(patch_lines) and not patch_lines[idx].startswith(('@@ ', '--- ', '+++ ', 'diff ')):\n"
                "        l = patch_lines[idx]; idx += 1\n"
                "        if l.startswith('\\\\'): continue\n"
                "        tag, body = l[0], l[1:]\n"
                "        if tag == ' ':\n"
                "            assert src[cur].rstrip('\\r\\n') == body.rstrip('\\r\\n'), f'ctx mismatch at {cur+1}'\n"
                "            res.append(src[cur]); cur += 1\n"
                "        elif tag == '-':\n"
                "            assert src[cur].rstrip('\\r\\n') == body.rstrip('\\r\\n'), f'del mismatch at {cur+1}'\n"
                "            cur += 1\n"
                "        elif tag == '+':\n"
                "            res.append(body)\n"
                "res.extend(src[cur:])\n"
                "with open(out or orig, 'w', encoding='utf-8', newline='') as f: f.writelines(res)\n"
            )
        sh_patch = os.path.join(shim_dir, "patch")
        with open(sh_patch, "w", encoding="utf-8", newline="\n") as f:
            f.write(f'#!/usr/bin/env bash\nexec "{msys_path(sys.executable)}" "{msys_path(py_patch)}" "$@"\n')
    extra_bin = msys_path(shim_dir) + ":"

    cmd = (
        f'export PATH="{extra_bin}/opt/devkitpro/tools/bin:/opt/devkitpro/devkitA64/bin:/usr/bin:$PATH" '
        f'&& cd "{msys_path(ROOT)}" && make app'
    )
    run([bash, "-lc", cmd], env=e)
    elf = os.path.join(ROOT, "build", "o2n-game.elf")
    if not os.path.isfile(elf) or not os.path.isfile(nso) or not os.path.isfile(nro):
        die("make app did not produce build/o2n-game.nso and build/Ounce2NX.nro")
    if b"built without Ounce2NX's uam" in open(elf, "rb").read():
        die("build/o2n-game.elf was built without Ounce2NX's patched uam")
    run([sys.executable, "-I", os.path.join(ROOT, "scripts", "collect-licenses.py"),
         "--check-runtime-map", os.path.join(ROOT, "app", "build", "game", "o2n-game.map")])
    print("build-windows: built Switch runtime (upscalers enabled) and Ounce2NX.nro", flush=True)


def build_gui(force=False):
    fetch_gui_deps()
    vs_env, cmake_exe, ninja_exe = find_vs_env()
    bdir = os.path.join(ROOT, "build", "gui")
    if force and os.path.isdir(bdir):
        shutil.rmtree(bdir)
    if not os.path.isfile(os.path.join(bdir, "build.ninja")):
        print("build-windows: configuring desktop GUI (MSVC + SDL2)", flush=True)
        run([
            cmake_exe, "-S", os.path.join(ROOT, "src", "gui"), "-B", bdir, "-G", "Ninja",
            f"-DCMAKE_MAKE_PROGRAM={ninja_exe}", "-DCMAKE_BUILD_TYPE=Release",
            "-DO2N_GUI_SYSTEM_SDL2=OFF", "-DSDL_AUDIO=OFF",
            "-DCMAKE_POLICY_DEFAULT_CMP0091=NEW",
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
        ], env=vs_env)
    print("build-windows: building build/gui/Ounce2NX.exe", flush=True)
    run([ninja_exe, "-C", bdir, "ounce2nx-gui"], env=vs_env)
    exe = os.path.join(bdir, "Ounce2NX.exe")
    if not os.path.isfile(exe):
        die("build/gui/Ounce2NX.exe was not created")
    check_pe(exe)
    print(f"build-windows: built {exe}", flush=True)


def build_toolkit(out_dir):
    print("build-windows: building Windows toolkit archive", flush=True)
    run([sys.executable, "-I", os.path.join(ROOT, "scripts", "build-toolkit.py"), "--out", out_dir])


def build_bundle(out_dir):
    print("build-windows: assembling portable Ounce2NX-windows-x86_64 bundle", flush=True)
    commit = run(["git", "-C", ROOT, "rev-parse", "HEAD"], capture=True).stdout.strip()
    tk_zip = os.path.join(out_dir, "ounce2nx-toolkit-windows-x86_64.zip")
    if not os.path.isfile(tk_zip):
        die(f"{tk_zip} is missing (run --toolkit first)")
    hbp_zips = sorted(glob.glob(os.path.join(out_dir, "hacbrewpack-source-*.zip")))
    if not hbp_zips:
        die(f"hacbrewpack-source-*.zip is missing in {out_dir}")
    hbp_zip = hbp_zips[0]

    gui_dir = os.path.join(ROOT, "build", "gui")
    gui_exe = os.path.join(gui_dir, "Ounce2NX.exe")
    if not os.path.isfile(gui_exe):
        die(f"{gui_exe} is missing (run --gui first)")

    bundle = os.path.join(out_dir, "Ounce2NX-windows-x86_64")
    if os.path.isdir(bundle):
        shutil.rmtree(bundle)
    os.makedirs(bundle, exist_ok=True)

    # 1. GUI executable, resources, engine fetcher, and winbundle licenses.
    shutil.copy2(gui_exe, os.path.join(bundle, "Ounce2NX.exe"))
    shutil.copytree(os.path.join(gui_dir, "resources"), os.path.join(bundle, "resources"))
    shutil.copytree(os.path.join(gui_dir, "engine"), os.path.join(bundle, "engine"))
    run([
        sys.executable, "-I", os.path.join(ROOT, "scripts", "collect-licenses.py"),
        "gui", "winbundle", "--out", os.path.join(bundle, "resources", "licenses"),
    ])

    # 2. Embedded standalone Python 3.12 with lz4 + backports.zstd, without tkinter/Tcl/Tk.
    py_tar = download(PY_URL, os.path.join(CACHE_DIR, PY_FILE), PY_SHA256)
    with tarfile.open(py_tar, "r:gz") as tf:
        tf.extractall(bundle)
    py_dir = os.path.join(bundle, "python")
    py_exe = os.path.join(py_dir, "python.exe")
    if not os.path.isfile(py_exe):
        die("bundled Python archive did not contain python/python.exe")
    e = base_env()
    run([
        py_exe, "-I", "-m", "pip", "install", "--quiet", "--no-cache-dir",
        "--disable-pip-version-check", "--only-binary=:all:",
        "-r", os.path.join(ROOT, "tools", "shaders", "requirements.txt"),
    ], env=e)
    run([
        py_exe, "-I", "-c",
        "import lz4.block\ntry:\n from compression import zstd\nexcept ImportError:\n from backports import zstd",
    ], env=e)
    # Remove unused tkinter/Tcl/Tk/IDLE and bytecode caches.
    for dp, dns, fns in os.walk(py_dir, topdown=True):
        for d in list(dns):
            if d in ("__pycache__", "tkinter", "idlelib", "turtledemo", "tcl", "tcl8", "tcl8.6", "tcl9", "tcl9.0", "tk8.6", "tk9.0"):
                shutil.rmtree(os.path.join(dp, d), ignore_errors=True)
                dns.remove(d)
        for fn in fns:
            low = fn.lower()
            if low.startswith(("_tkinter", "tcl", "tk", "zlib1")) and low.endswith((".pyd", ".dll")):
                if not low.startswith("zlib"):
                    os.remove(os.path.join(dp, fn))
            elif low == "turtle.py":
                os.remove(os.path.join(dp, fn))
    for dp, _, fns in os.walk(py_dir):
        for fn in fns:
            low = fn.lower()
            if low.startswith(("_tkinter", "tcl", "tk")) and low.endswith((".pyd", ".dll")):
                die(f"bundled Python still holds {os.path.join(dp, fn)}")
    site_pkgs = os.path.join(py_dir, "Lib", "site-packages")
    for d in glob.glob(os.path.join(site_pkgs, "*.dist-info")):
        bn = os.path.basename(d)
        if not bn.startswith(("pip-", "lz4-", "backports_zstd-")):
            die(f"bundled Python holds unexpected package {bn}")

    # 3. Unpacked checkout + Windows toolkit (no .o2n-source.json: auto-trusted).
    co_dir = os.path.join(bundle, "checkout")
    os.makedirs(co_dir, exist_ok=True)
    src_zip = os.path.join(TMP_DIR, f"source-{commit[:12]}.zip")
    run(["git", "-C", ROOT, "archive", "--format=zip", "-o", src_zip, commit])
    with zipfile.ZipFile(src_zip) as zf:
        zf.extractall(co_dir)
    os.remove(src_zip)
    with zipfile.ZipFile(tk_zip) as zf:
        for info in zf.infolist():
            if info.filename == "manifest.json" or info.is_dir():
                continue
            target = os.path.join(co_dir, *info.filename.split("/"))
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with zf.open(info) as src_f, open(target, "wb") as dst_f:
                shutil.copyfileobj(src_f, dst_f)

    # 4. GPL-2.0 source archive for hacbrewpack.exe + portable marker.
    src_dir = os.path.join(bundle, "source")
    os.makedirs(src_dir, exist_ok=True)
    shutil.copy2(hbp_zip, os.path.join(src_dir, os.path.basename(hbp_zip)))
    with open(os.path.join(bundle, "portable.txt"), "w", encoding="utf-8") as f:
        f.write(
            "Portable mode marker for Ounce2NX.\n"
            "While this file is present next to Ounce2NX.exe, settings, work files,\n"
            "outputs, and temporary files are stored in the ./data folder instead of\n"
            "%APPDATA% / %LOCALAPPDATA% / %TEMP%.\n"
        )

    # 5. Compress portable zip and update SHA256SUMS.
    zip_name = "Ounce2NX-windows-x86_64.zip"
    zip_path = os.path.join(out_dir, zip_name)
    with zipfile.ZipFile(zip_path + ".tmp", "w", zipfile.ZIP_DEFLATED) as zf:
        for dp, dns, fns in os.walk(bundle):
            dns.sort()
            for fn in sorted(fns):
                full = os.path.join(dp, fn)
                rel = os.path.relpath(full, out_dir).replace(os.sep, "/")
                zf.write(full, rel)
    os.replace(zip_path + ".tmp", zip_path)

    sums_path = os.path.join(out_dir, "SHA256SUMS")
    lines = {}
    if os.path.isfile(sums_path):
        for line in open(sums_path, encoding="utf-8"):
            parts = line.split()
            if len(parts) == 2:
                lines[parts[1]] = parts[0]
    lines[zip_name] = file_hash(zip_path)
    with open(sums_path, "w", encoding="utf-8", newline="\n") as f:
        for n in sorted(lines):
            f.write(f"{lines[n]}  {n}\n")
    print(f"build-windows: packaged {zip_path} ({os.path.getsize(zip_path) / 1048576:.1f} MiB)", flush=True)


def main():
    ap = argparse.ArgumentParser(description="Build Ounce2NX native Windows x86-64")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--uam", action="store_true")
    ap.add_argument("--hacbrewpack", action="store_true")
    ap.add_argument("--switch-tools", action="store_true")
    ap.add_argument("--mtp", action="store_true")
    ap.add_argument("--xlate", action="store_true")
    ap.add_argument("--switch-runtime", action="store_true")
    ap.add_argument("--gui", action="store_true")
    ap.add_argument("--toolkit", action="store_true")
    ap.add_argument("--bundle", action="store_true")
    ap.add_argument("--skip-switch-runtime", action="store_true")
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"))
    a = ap.parse_args()

    out_dir = os.path.abspath(a.out)
    os.makedirs(out_dir, exist_ok=True)
    if a.all:
        a.uam = a.hacbrewpack = a.switch_tools = a.mtp = a.xlate = True
        a.switch_runtime = not a.skip_switch_runtime
        a.gui = a.toolkit = a.bundle = True

    if not any((a.uam, a.hacbrewpack, a.switch_tools, a.mtp, a.xlate,
                a.switch_runtime, a.gui, a.toolkit, a.bundle)):
        ap.print_help()
        return 2

    if a.uam:
        build_uam(a.force)
    if a.hacbrewpack:
        build_hacbrewpack(a.force)
    if a.switch_tools:
        build_switch_tools(a.force)
    if a.mtp:
        build_mtp(a.force)
    if a.xlate:
        build_xlate(a.force)
    if a.switch_runtime:
        build_switch_runtime(a.force)
    if a.gui:
        build_gui(a.force)
    if a.toolkit:
        build_toolkit(out_dir)
    if a.bundle:
        build_bundle(out_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
