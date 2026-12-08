# Building

## Prerequisites

- Linux x86-64, or Windows x86-64 (see [Building on Windows](#building-on-windows)).
- [devkitPro](https://devkitpro.org/) at `/opt/devkitpro` with devkitA64,
  libnx, deko3d, uam and switch-tools.
- `make`, `git`, `patch`, `curl`, `sha256sum`, `python3` (with `venv`), a C
  and C++ compiler, `cmake` and `ninja`.
- For the shader tools: `meson`, `bison`, `flex`, Python's `mako` module and
  the .NET 10 SDK.
- For the desktop app: a C++17 compiler and SDL2 with its development files.
- For `make game`: your own console's keyset.

## First setup (Linux)

```bash
./scripts/bootstrap.sh
source scripts/env.sh
```

`bootstrap.sh` checks the toolchain, writes `.env` from `.env.example`,
builds hacBrewPack and fetches borealis into `external/`, and builds the
runtime and the settings app. Install the shader tools' prerequisites
first: the runtime's upscalers are compiled with Ounce2NX's uam, and
without it they stay off. Then edit `.env`:

| Variable | Meaning |
|---|---|
| `O2N_KEYS` | your keyset (default `~/.switch/prod.keys`) |
| `O2N_VIA` | how `sdftp.py` reaches the SD card: `ftp` (default), `usb` or a card folder |
| `O2N_FTP_HOST`, `O2N_FTP_PORT`, `O2N_FTP_USER`, `O2N_FTP_PASS` | the console's FTP server |
| `O2N_OUTPUT` | a folder for titles and shader packs, outside the checkout |

## Build targets

| Command | Result |
|---|---|
| `make` | `build/o2n-game.nso` (the runtime) and `build/Ounce2NX.nro` (the settings app). The runtime's log names it by its build ID, so titles need building again only when its code changed |
| `make shader-tools` | uam with Ounce2NX's patch, the shader translator and the extractor's Python, under `external/` |
| `make gui` | the desktop app, `build/gui/ounce2nx-gui` |
| `make game PROFILE=games/<folder>` | one game's title, `build/games/<Name>.nsp` |
| `make check-cave` | checks that a profile's cave code (`games/*/asm`) matches its patch files |
| `make check-public` | checks the tree for keys, game files and local paths |
| `make clean` | removes build output |

Downloads, all into `external/`: borealis and hacBrewPack at fixed commits,
Mbed TLS 2.16.12, portable-file-dialogs and the IBM Plex fonts (checked
against their hashes), the uam source, the translator's NuGet packages, and
the Python packages in `tools/shaders/requirements.txt`. No game data, keys
or firmware.

## Release builds

```bash
make
O2N_XLATE_SELF_CONTAINED=1 make shader-tools
python3 scripts/build-toolkit.py --out dist
scripts/build-appimage.sh
scripts/test-appimage.sh dist/Ounce2NX-x86_64.AppImage
```

`build-toolkit.py` packs the prebuilt tools, `build-appimage.sh` the
AppImage, and `test-appimage.sh` checks it with no tools on the PATH.
`build-appimage.sh` also needs `mksquashfs` and the development files SDL2
needs for X11, Wayland and OpenGL (its header lists them).

A release must be built on a system as old as Ubuntu 22.04: newer glibc
versions are refused. The release workflow does this on GitHub Actions
([gui.md](gui.md#prebuilt-tools)). For a local test on a newer system, add
`--allow-libs` to `build-toolkit.py` and `build-appimage.sh`.

Release builds need a git checkout (a clone, not a downloaded archive):
the toolkit and the AppImage are made for the commit checked out. Without
a GitHub `origin` remote, set `O2N_APPIMAGE_REPO=<owner>/<repo>` first: the
AppImage records it as the repository its source comes from.

## Building on Windows

The `scripts\*.cmd` wrappers run the driver step by step (each fetches
everything it needs into the checkout; only git and Python 3 must be on the
PATH):

| Command | Result |
|---|---|
| `scripts\bootstrap.cmd` | the app, the shader tools, hacBrewPack, the USB helper, and `.env` from `.env.example` |
| `scripts\build-gui.cmd` | `build/gui/Ounce2NX.exe` and its `resources\` |
| `scripts\build-shader-tools.cmd` | `external/bin/o2n-uam.exe`, `external/xlate/` (with its own .NET runtime), `external/shader-venv/` |
| `scripts\build-hacbrewpack.cmd` | `external/bin/hacbrewpack.exe` |

With Visual Studio 2022 (C++ x64 workload), Python 3.10+, Git, and devkitPro
(`devkitA64`, `libnx`, `deko3d`, `uam`, `switch-tools`) installed, the
driver does everything, including the Switch-side binaries:

```powershell
python scripts/build-windows.py --all
python scripts/test-win-bundle.py dist/Ounce2NX-windows-x86_64.zip
```

Without devkitPro, pass `--skip-switch-runtime`: the runtime and the
settings app then come from a release's prebuilt tools, which the app
offers to install.

`scripts/build-windows.py` keeps all downloads, portable build-only tools
(`w64devkit`, `winflexbison`, portable `.NET 10 SDK` if needed, and a local
`mako`/`meson` venv), caches, and temporary files strictly inside the checkout
(`.tools/` and `.tmp/`). It outputs the runnable portable folder
`dist/Ounce2NX-windows-x86_64/`, `dist/Ounce2NX-windows-x86_64.zip`,
`dist/ounce2nx-toolkit-windows-x86_64.zip`, and `dist/SHA256SUMS`. Pass
`--skip-switch-runtime` if `build/o2n-game.nso` and `build/Ounce2NX.nro` are
already built.

## Troubleshooting

| Problem | Fix |
|---|---|
| `Please set DEVKITPRO` | `source scripts/env.sh` |
| deko3d or uam not found | install the devkitPro packages `deko3d` and `uam` |
| `make game` says keys are missing | set `O2N_KEYS` to your keyset |
| `hacbrewpack not found` | run `scripts/build-hacbrewpack.sh` |
| The install stays at "checking" | the console lacks signature patches |
| "No game files for this title" | copy the game (`sdftp.py push-game`) |

## Host compatibility tests

With Unicorn in a Python environment, `python3 -m unittest discover -s tests`
executes generated CASP and PACGA stubs over register aliases, SP and NZCV.
The rest of the suite covers the host tools: ZBIC preparation, the shader
build cache, the desktop engine and the Windows bundle.

For ARMv8.0 execution and atomic contention tests, install an AArch64 Linux
cross compiler and qemu-user, then run:

```bash
aarch64-linux-gnu-gcc -O2 -march=armv8-a -static -pthread -I include \
  tests/rewrite_casp_aarch64.c src/runtime/rewrite.c src/common/util.c -o /tmp/o2n-casp
qemu-aarch64 -cpu cortex-a57 /tmp/o2n-casp
aarch64-linux-gnu-gcc -O2 -march=armv8-a -mgeneral-regs-only -static -I include \
  tests/rewrite_pacga_aarch64.c src/runtime/rewrite.c src/runtime/pacga.c \
  src/common/util.c -o /tmp/o2n-pacga
qemu-aarch64 -cpu cortex-a57 /tmp/o2n-pacga
```

PACGA uses an implementation-defined generic authenticator (SipHash-2-4,
upper 32 bits) with a per-process key installed before game threads start.
This preserves the SDK's context-integrity comparisons across threads and
fibres; it does not reproduce the Switch 2 hardware key or its signatures.
The helper is built with `-mgeneral-regs-only` so a rewritten instruction
does not clobber the game's SIMD/FP state.
