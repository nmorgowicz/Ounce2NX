#!/usr/bin/env python3
"""The Windows build driver: scripts/*.sh without a bash shell.

The .cmd files next to the .sh ones call this with one command:

    scripts\\build-gui.cmd              -> gui
    scripts\\build-shader-tools.cmd     -> shader-tools (uam, xlate, venv)
    scripts\\build-hacbrewpack.cmd      -> hacbrewpack
    scripts\\bootstrap.cmd              -> deps + gui + shader-tools + hacbrewpack

What a Windows build needs on the PATH: git, cmake, ninja, a MinGW-w64 gcc
(Strawberry Perl's C toolchain has one), and the .NET 10 SDK for the
translator. meson, mako, WinFlexBison and every pinned download are fetched
into external/ by this script.

    python scripts/build-windows.py <command> [--force]
commands:
    deps         fetch borealis (+ the o2n patch and its SDL submodule),
                 portable-file-dialogs and the IBM Plex fonts into external/
    gui          configure and build the desktop app into build/gui-win/
                 (ounce2nx-gui.exe; cmake, the Visual Studio 2022 generator)
    uam          external/bin/o2n-uam.exe: uam at a pinned commit with the
                 o2n patch (meson, ninja, bison/flex, mingw gcc)
    xlate        external/xlate: the shader translator, self-contained
                 (its own .NET runtime; needs the .NET 10 SDK)
    venv         external/shader-venv: the extractor's Python (lz4, zstd)
    hacbrewpack  external/bin/hacbrewpack.exe (mingw gcc, Mbed TLS 2.16.12)
    shader-tools uam + xlate + venv
    all          deps + gui + shader-tools + hacbrewpack
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXT = os.path.join(ROOT, "external")

UAM_URL = "https://github.com/devkitPro/uam"
UAM_COMMIT = "5a5afc2bae8b55409ab36ba45be63fcb73f68993"

BOREALIS_URL = "https://github.com/xfangfang/borealis"
BOREALIS_COMMIT = "a130966b0f8069f38397ccde5c14b0e9d64ae63e"
BOREALIS_PATCH = os.path.join(ROOT, "tools", "borealis", "o2n-borealis.patch")

UAM_PATCH = os.path.join(ROOT, "tools", "shaders", "uam", "o2n-uam.patch")
REQUIREMENTS = os.path.join(ROOT, "tools", "shaders", "requirements.txt")

WFB_VERSION = "2.5.25"
WFB_URL = ("https://github.com/lexxmark/winflexbison/releases/download/"
           "v%s/win_flex_bison-%s.zip" % (WFB_VERSION, WFB_VERSION))
WFB_SHA256 = "8d324b62be33604b2c45ad1dd34ab93d722534448f55a16ca7292de32b6ac135"

# scripts/fetch-pfd.sh: the header and its licence, at a pinned commit.
PFD_COMMIT = "c12ea8c9a727f5320a2b4570aee863bbede2a204"
PFD_BASE = ("https://raw.githubusercontent.com/samhocevar/portable-file-dialogs/"
            + PFD_COMMIT)
PFD_HEADER_SHA256 = "5cb1e6e63af588a274c676519be4cd763ce77904632c58a5b1393b438d1c7c6a"
PFD_LICENCE_SHA256 = "d20ad7990610153b563c52681da860b8302afcf0778f75237f8815c07d05141f"

# scripts/fetch-fonts.sh: IBM Plex at a pinned commit, each file hashed.
FONTS_COMMIT = "ba3013d72a8419a22c758cc51c44e04ac7ea565b"
FONTS_BASE = "https://raw.githubusercontent.com/IBM/plex/" + FONTS_COMMIT + "/packages"
FONTS = [
    ("IBMPlexSans-Regular.ttf", "plex-sans/fonts/complete/ttf/IBMPlexSans-Regular.ttf",
     "b47ebd72b5ce53b60f909033ff84d6fc12358cc147e2981f8c321ad3f36246b6"),
    ("IBMPlexSans-SemiBold.ttf", "plex-sans/fonts/complete/ttf/IBMPlexSans-SemiBold.ttf",
     "c51119b25f4a296da2b66edf3201b9aa1735091ed7efc1fca0313346f3851a4d"),
    ("IBMPlexMono-Regular.ttf", "plex-mono/fonts/complete/ttf/IBMPlexMono-Regular.ttf",
     "7c6fbddca4b700be918f5f6183d9bd4464fa427fe435f0b480d77fe2bb8c5a43"),
    ("OFL.txt", "plex-sans/fonts/complete/ttf/license.txt",
     "91c25c350d3cac39da2736d74f7ba37ef648f5237a4e330a240615bc8d8c4360"),
]

# scripts/build-hacbrewpack.sh: hacBrewPack at a pinned commit against
# Mbed TLS 2.16.12 (its 2.6.1 is Apache-2.0 only).
HBP_URL = "https://github.com/gayhearts/hacBrewPack"
HBP_COMMIT = "1a5f378c1b5747c603f4a50a4a97d86cc7c05fd4"
MBED_VERSION = "2.16.12"
MBED_URL = "https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/v%s.tar.gz" % MBED_VERSION
MBED_SHA256 = "294871ab1864a65d0b74325e9219d5bcd6e91c34a3c59270c357bb9ae4d5c393"


def die(msg):
    sys.exit("build-windows: " + msg)


def run(argv, cwd=ROOT, env=None, capture=False):
    e = dict(os.environ)
    if env:
        e.update(env)
    r = subprocess.run(argv, cwd=cwd, env=e,
                       stdout=subprocess.PIPE if capture else None,
                       stderr=subprocess.STDOUT if capture else None, text=True)
    if r.returncode != 0 and not capture:
        sys.exit(r.returncode)
    return r


def out(r):
    return r.stdout.strip() if r.stdout else ""


def need(name, why):
    if shutil.which(name) is None:
        die("%s is required (%s)" % (name, why))


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def download(url, path, sha=None):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    print("build-windows: fetching %s" % url)
    urllib.request.urlretrieve(url, tmp)
    if sha and sha256(tmp) != sha:
        die("the download of %s does not have the pinned SHA-256" % url)
    os.replace(tmp, path)


def git_commit(path):
    r = run(["git", "-C", path, "rev-parse", "HEAD"], capture=True)
    return out(r)


def venv_python():
    return os.path.join(ROOT, ".venv", "Scripts", "python.exe")


def ensure_build_venv(force=False):
    """A venv with meson and mako for uam's build (and lz4 for convenience):
    the checkout's .venv, made when it is not there."""
    py = venv_python()
    if force or not os.path.isfile(py):
        base = shutil.which("python") or shutil.which("py")
        if base is None:
            die("no Python on the PATH: install Python 3.10 or newer")
        run([base, "-m", "venv", os.path.join(ROOT, ".venv")])
    probe = run([py, "-c", "import meson.version; import mako"], capture=True)
    if probe.returncode != 0:
        run([py, "-m", "pip", "install", "--disable-pip-version-check", "--no-input",
             "-r", REQUIREMENTS, "meson", "mako"])
    return py


# --- deps ---------------------------------------------------------------------

def borealis_ready():
    d = os.path.join(EXT, "borealis")
    if not os.path.isdir(os.path.join(d, ".git")):
        return False
    if git_commit(d) != BOREALIS_COMMIT:
        return False
    # The patch on, and the SDL submodule checked out.
    r = run(["git", "-C", d, "apply", "--reverse", "--check", BOREALIS_PATCH], capture=True)
    if r.returncode != 0:
        return False
    return os.path.isfile(os.path.join(d, "library", "lib", "extern", "SDL", "CMakeLists.txt"))


def fetch_borealis():
    d = os.path.join(EXT, "borealis")
    if not os.path.isdir(os.path.join(d, ".git")):
        os.makedirs(EXT, exist_ok=True)
        run(["git", "clone", "--quiet", BOREALIS_URL, d])
    if git_commit(d) != BOREALIS_COMMIT:
        run(["git", "-C", d, "fetch", "--quiet", "origin", BOREALIS_COMMIT])
        run(["git", "-C", d, "checkout", "--quiet", "--force", BOREALIS_COMMIT])
    run(["git", "-C", d, "submodule", "update", "--init", "--depth", "1",
         "library/lib/extern/SDL"])
    # Ounce2NX's MSVC fixes (tools/borealis/o2n-borealis.patch); a checkout
    # resets the tree, so the patch goes on after every one.
    r = run(["git", "-C", d, "apply", "--reverse", "--check", BOREALIS_PATCH], capture=True)
    if r.returncode != 0:
        run(["git", "-C", d, "apply", "--whitespace=nowarn", BOREALIS_PATCH])
    print("build-windows: borealis %s +o2n (external/borealis)"
          % git_commit(d)[:7])


def fetch_pfd():
    d = os.path.join(EXT, "portable-file-dialogs")
    h = os.path.join(d, "portable-file-dialogs.h")
    if os.path.isfile(h) and sha256(h) == PFD_HEADER_SHA256:
        return
    os.makedirs(d, exist_ok=True)
    download(PFD_BASE + "/portable-file-dialogs.h", h, PFD_HEADER_SHA256)
    download(PFD_BASE + "/COPYING", os.path.join(d, "COPYING"), PFD_LICENCE_SHA256)
    print("build-windows: pfd %s (external/portable-file-dialogs)" % PFD_COMMIT[:7])


def fetch_fonts():
    d = os.path.join(EXT, "fonts")
    ok = all(os.path.isfile(os.path.join(d, n)) and sha256(os.path.join(d, n)) == h
             for n, _, h in FONTS)
    if ok:
        return
    os.makedirs(d, exist_ok=True)
    for name, path, h in FONTS:
        download(FONTS_BASE + "/" + path, os.path.join(d, name), h)
    print("build-windows: fonts IBM Plex %s (external/fonts)" % FONTS_COMMIT[:7])


def deps():
    need("git", "to fetch the dependencies")
    fetch_borealis()
    fetch_pfd()
    fetch_fonts()


# --- gui ----------------------------------------------------------------------

def gui(force=False):
    deps()
    b = os.path.join(ROOT, "build", "gui-win")
    if force and os.path.isdir(b):
        shutil.rmtree(b)
    run(["cmake", "-S", os.path.join(ROOT, "src", "gui"), "-B", b,
         "-G", "Visual Studio 17 2022", "-A", "x64"])
    run(["cmake", "--build", b, "--config", "Release", "--target", "ounce2nx-gui"])
    print("build-windows: %s" % os.path.join(b, "ounce2nx-gui.exe"))


# --- uam ----------------------------------------------------------------------

def uam_stamp():
    h = hashlib.sha256()
    h.update(UAM_COMMIT.encode())
    with open(UAM_PATCH, "rb") as f:
        h.update(f.read())
    return h.hexdigest()[:16]


def ensure_winflexbison():
    d = os.path.join(EXT, "winflexbison")
    if os.path.isfile(os.path.join(d, "bison.exe")) and os.path.isfile(os.path.join(d, "flex.exe")):
        return d
    z = os.path.join(EXT, "win_flex_bison-%s.zip" % WFB_VERSION)
    if not os.path.isfile(z) or sha256(z) != WFB_SHA256:
        download(WFB_URL, z, WFB_SHA256)
    if os.path.isdir(d):
        shutil.rmtree(d)
    os.makedirs(d)
    with zipfile.ZipFile(z) as f:
        f.extractall(d)
    shutil.copyfile(os.path.join(d, "win_bison.exe"), os.path.join(d, "bison.exe"))
    shutil.copyfile(os.path.join(d, "win_flex.exe"), os.path.join(d, "flex.exe"))
    return d


def uam(force=False):
    need("git", "to fetch uam")
    need("ninja", "to build uam")
    need("gcc", "to build uam")
    need("g++", "to build uam")
    py = ensure_build_venv()
    stamp = uam_stamp()
    src = os.path.join(EXT, "uam-src")
    b = os.path.join(src, "build")
    bindir = os.path.join(EXT, "bin")
    binexe = os.path.join(bindir, "o2n-uam.exe")
    stampfile = binexe + ".stamp"
    if not force and os.path.isfile(binexe) and \
            os.path.isfile(stampfile) and open(stampfile).read().strip() == stamp:
        print("build-windows: uam already built at %s" % binexe)
        return
    if not os.path.isdir(os.path.join(src, ".git")):
        run(["git", "clone", "--quiet", UAM_URL, src])
    run(["git", "-C", src, "fetch", "--quiet", "origin"])
    run(["git", "-C", src, "checkout", "--quiet", "--force", UAM_COMMIT])
    run(["git", "-C", src, "clean", "--quiet", "-fdx", "-e", "build"])
    run(["git", "-C", src, "apply", UAM_PATCH])
    # uam --o2n-id prints this source identity (o2n_shbuild.py, changes.json).
    with open(os.path.join(src, "source", "o2n_id.h"), "w", newline="\n") as f:
        f.write('#define O2N_UAM_ID "%s"\n' % stamp)
    wfb = ensure_winflexbison()
    meson_env = {"CC": "gcc", "CXX": "g++",
                 "PATH": wfb + os.pathsep + os.path.dirname(py) + os.pathsep + os.environ["PATH"]}
    if not os.path.isfile(os.path.join(b, "build.ninja")):
        # An absolute meson: Windows resolves the program from this
        # process's PATH, not the env the child gets.
        meson = os.path.join(os.path.dirname(py), "meson.exe")
        if not os.path.isfile(meson):
            die("meson is not in %s (pip install meson)" % os.path.dirname(py))
        r = run([meson, "setup", "--buildtype=release", b, src], env=meson_env, capture=True)
        if r.returncode != 0:
            print(r.stdout, file=sys.stderr)
            # A failed setup can leave a build.ninja that would make the
            # next run skip setup and fail in ninja's regenerate.
            shutil.rmtree(b, ignore_errors=True)
            die("meson could not set up uam's build")
    # The same binary from the same source at any time on this computer: a
    # shader pack build takes a uam of the same binary as the same, without
    # looking at changes.json. GCC's __DATE__ and __TIME__ take this.
    epoch = out(run(["git", "-C", src, "show", "-s", "--format=%ct", "HEAD"], capture=True))
    # meson_env too: ninja regenerates build.ninja with meson, which looks
    # for bison and flex again.
    run(["ninja", "-C", b], env=dict(meson_env, SOURCE_DATE_EPOCH=epoch))
    # The binary this replaces, by the hash shader pack builds keep it under
    # (o2n_shbuild.py file_hash), onto the history list beside the binary.
    if os.path.isfile(binexe) and os.path.getsize(stampfile) > 0:
        line = "%s %s" % (file_hash(binexe), open(stampfile).read().strip())
        hist = binexe + ".history"
        seen = os.path.isfile(hist) and line in open(hist).read().splitlines()
        if not seen:
            with open(hist, "a") as f:
                f.write(line + "\n")
    os.makedirs(bindir, exist_ok=True)
    tmp = binexe + ".tmp"
    shutil.copyfile(os.path.join(b, "uam.exe"), tmp)
    os.replace(tmp, binexe)
    with open(stampfile, "w") as f:
        f.write(stamp)
    print("build-windows: built %s" % binexe)


def file_hash(paths):
    """The same as o2n_shbuild.py file_hash: sha256 over each file's name, a
    NUL and its bytes, of the first 16 hex digits."""
    h = hashlib.sha256()
    for p in sorted(paths):
        h.update(os.path.basename(p).encode() + b"\0")
        with open(p, "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                h.update(block)
    return h.hexdigest()[:16]


# --- xlate --------------------------------------------------------------------

def xlate(force=False):
    need("dotnet", "the .NET 10 SDK, to build the translator")
    outdir = os.path.join(EXT, "xlate")
    stampfile = os.path.join(outdir, ".o2n-stamp")
    stamp = xlate_stamp() + "-sc1"
    if not force and os.path.isfile(os.path.join(outdir, "o2n_xlate.dll")) and \
            os.path.isfile(stampfile) and open(stampfile).read().strip() == stamp:
        print("build-windows: translator already built at %s" % outdir)
        return
    if os.path.isdir(outdir):
        shutil.rmtree(outdir)
    run(["dotnet", "publish", os.path.join(ROOT, "tools", "shaders", "xlate",
                                           "o2n_xlate.csproj"),
         "-c", "Release", "--nologo", "-o", outdir,
         "--artifacts-path", os.path.join(EXT, "xlate-build"),
         "-r", "win-x64", "--self-contained", "true",
         "-p:InvariantGlobalization=true", "-nodeReuse:false",
         "-p:UseSharedCompilation=false",
         "-p:IncludeSourceRevisionInInformationalVersion=false"])
    # The .NET runtime's licence texts go with it.
    dn = os.path.dirname(shutil.which("dotnet"))
    os.makedirs(os.path.join(outdir, "licenses"), exist_ok=True)
    for f in ("LICENSE.txt", "ThirdPartyNotices.txt"):
        src = os.path.join(dn, f)
        if not os.path.isfile(src):
            die("no %s of the .NET runtime: its licence goes with it" % f)
        shutil.copyfile(src, os.path.join(outdir, "licenses", "dotnet-" + f))
    with open(stampfile, "w") as f:
        f.write(stamp)
    print("build-windows: built %s" % os.path.join(outdir, "o2n_xlate.dll"))


def xlate_stamp():
    h = hashlib.sha256()
    for base in ("tools/shaders/xlate", "third_party/ryujinx-shader"):
        for dirpath, dirs, files in os.walk(os.path.join(ROOT, base)):
            dirs[:] = sorted(d for d in dirs if d not in ("bin", "obj"))
            for f in sorted(files):
                if f.endswith(".pyc"):
                    continue
                p = os.path.join(dirpath, f)
                h.update(os.path.relpath(p, ROOT).replace(os.sep, "/").encode())
                h.update(sha256(p).encode())
    return h.hexdigest()[:16]


# --- extractor's Python -------------------------------------------------------

def shader_venv(force=False):
    v = os.path.join(EXT, "shader-venv")
    vpy = os.path.join(v, "Scripts", "python.exe")
    if not force and os.path.isfile(vpy):
        print("build-windows: extractor Python already in %s" % v)
        return
    if os.path.isdir(v):
        shutil.rmtree(v)
    run([venv_python(), "-m", "venv", v])
    r = run([vpy, "-m", "pip", "install", "--quiet", "--disable-pip-version-check",
             "--no-input", "-r", REQUIREMENTS], capture=True)
    if r.returncode != 0:
        print(r.stdout, file=sys.stderr)
        print("build-windows: warning: tools/shaders/requirements.txt was not installed; "
              "the extractor falls back to a slow pure-Python LZ4 and skips zstd-compressed "
              "files (and lists them)", file=sys.stderr)
    print("build-windows: Python for the extractor in %s" % v)


# --- hacbrewpack --------------------------------------------------------------

HBP_CONFIG_PATCHES = [
    (r"^//#define MBEDTLS_CMAC_C$", "#define MBEDTLS_CMAC_C"),
    (r"^//#define MBEDTLS_CHECK_PARAMS$", "#define MBEDTLS_CHECK_PARAMS"),
    (r"^//#define MBEDTLS_PARAM_FAILED\( cond \)[ \t]*\*?[ \t]*assert\( cond \)$",
     "#define MBEDTLS_PARAM_FAILED( cond ) ((void) 0)"),
]
HBP_REQUIRED = ("MBEDTLS_CMAC_C", "MBEDTLS_CHECK_PARAMS", "MBEDTLS_CIPHER_MODE_XTS",
                "MBEDTLS_CIPHER_MODE_CTR", "MBEDTLS_PKCS1_V21")


def hacbrewpack(force=False):
    need("git", "to fetch hacBrewPack")
    need("gcc", "to build hacBrewPack")
    make = shutil.which("mingw32-make") or shutil.which("gmake") or shutil.which("make")
    if make is None:
        die("a make is required to build hacBrewPack (mingw32-make, gmake)")
    src = os.path.join(EXT, "hacBrewPack-src")
    mbed = os.path.join(EXT, "mbedtls-src")
    bindir = os.path.join(EXT, "bin")
    binexe = os.path.join(bindir, "hacbrewpack.exe")
    stampc = binexe + ".commit"
    stampm = binexe + ".mbedtls"
    if not force and os.path.isfile(binexe) and \
            os.path.isfile(stampc) and open(stampc).read().strip() == HBP_COMMIT and \
            os.path.isfile(stampm) and open(stampm).read().strip() == MBED_VERSION:
        print("build-windows: hacbrewpack already built at %s" % binexe)
        return
    if not os.path.isdir(os.path.join(src, ".git")):
        run(["git", "init", "--quiet", src])
        run(["git", "-C", src, "remote", "add", "origin", HBP_URL])
    if git_commit(src) != HBP_COMMIT:
        run(["git", "-C", src, "fetch", "--quiet", "--depth", "1", "origin", HBP_COMMIT])
        run(["git", "-C", src, "checkout", "--quiet", "--force", "FETCH_HEAD"])
    # Mbed TLS 2.16.12, with hacBrewPack's CMAC/XTS needs and the parameter
    # checks it expects, exactly as scripts/build-hacbrewpack.sh sets them.
    tgz = os.path.join(EXT, "mbedtls-%s.tar.gz" % MBED_VERSION)
    if not os.path.isfile(tgz) or sha256(tgz) != MBED_SHA256:
        download(MBED_URL, tgz, MBED_SHA256)
    if os.path.isdir(mbed):
        shutil.rmtree(mbed)
    with tarfile.open(tgz) as t:
        t.extractall(EXT, filter="tar")
    top = os.path.join(EXT, "mbedtls-%s" % MBED_VERSION)
    if not os.path.isdir(top):
        die("the Mbed TLS archive does not hold mbedtls-%s" % MBED_VERSION)
    os.rename(top, mbed)
    cfg = os.path.join(mbed, "include", "mbedtls", "config.h")
    with open(cfg, encoding="utf-8") as f:
        text = f.read()
    for pat, repl in HBP_CONFIG_PATCHES:
        text, n = re.subn(pat, repl, text, flags=re.M)
        if n != 1:
            die("Mbed TLS's config.h does not have %s" % pat)
    with open(cfg, "w", encoding="utf-8", newline="") as f:
        f.write(text)
    for opt in HBP_REQUIRED:
        if not re.search(r"^#define %s$" % opt, text, flags=re.M):
            die("Mbed TLS's config.h does not turn on %s" % opt)
    run([make, "-C", mbed, "-j", str(os.cpu_count()), "lib", "CC=gcc"])
    # hacBrewPack's src build needs its config.mk: the template, with the
    # link against the new Mbed TLS via INCLUDE and LIBDIR. Its own objects
    # rebuild every time.
    cfgmk = os.path.join(src, "src", "config.mk")
    if not os.path.isfile(cfgmk):
        shutil.copyfile(os.path.join(src, "src", "config.mk.template"), cfgmk)
    srcdir = os.path.join(src, "src")
    for f in os.listdir(srcdir):
        if f.endswith(".o") or f == "hacbrewpack" or f == "hacbrewpack.exe":
            os.remove(os.path.join(srcdir, f))
    # The Makefile's target has no .exe; mingw gcc writes the PE under that
    # name and it is renamed into place (the extension is what makes it
    # startable from the desktop).
    run([make, "-C", srcdir, "-j", str(os.cpu_count()), "hacbrewpack", "CC=gcc",
         "INCLUDE=-I %s" % mbed.replace("\\", "/") + "/include",
         "LIBDIR=%s" % mbed.replace("\\", "/") + "/library"])
    # mingw gcc appends .exe to the output name when it has none.
    built = os.path.join(srcdir, "hacbrewpack.exe")
    if not os.path.isfile(built):
        built = os.path.join(srcdir, "hacbrewpack")
    if not os.path.isfile(built):
        die("hacbrewpack's build wrote no binary")
    os.makedirs(bindir, exist_ok=True)
    tmp = binexe + ".tmp"
    shutil.copyfile(built, tmp)
    os.replace(tmp, binexe)
    with open(stampc, "w") as f:
        f.write(HBP_COMMIT)
    with open(stampm, "w") as f:
        f.write(MBED_VERSION)
    print("build-windows: built %s (commit %s, Mbed TLS %s)"
          % (binexe, HBP_COMMIT[:12], MBED_VERSION))


# --- main ---------------------------------------------------------------------

def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("command",
                    choices=("deps", "gui", "uam", "xlate", "venv", "hacbrewpack",
                             "shader-tools", "all"))
    ap.add_argument("--force", action="store_true", help="rebuild even when up to date")
    a = ap.parse_args(argv)
    if a.command == "deps":
        deps()
    elif a.command == "gui":
        gui(a.force)
    elif a.command == "uam":
        uam(a.force)
    elif a.command == "xlate":
        xlate(a.force)
    elif a.command == "venv":
        shader_venv(a.force)
    elif a.command == "hacbrewpack":
        hacbrewpack(a.force)
    elif a.command == "shader-tools":
        uam(a.force)
        xlate(a.force)
        shader_venv(a.force)
    elif a.command == "all":
        deps()
        gui(a.force)
        uam(a.force)
        xlate(a.force)
        shader_venv(a.force)
        hacbrewpack(a.force)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
