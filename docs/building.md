# Building

## Windows

The desktop app, the shader tools and hacBrewPack build natively, without
a bash shell:

- On the PATH: Python 3.10 or newer, git, cmake, ninja, a MinGW gcc and a
  make (`mingw32-make`, or Strawberry Perl's `gmake`), and the .NET 10 SDK.
- Visual Studio 2022 (Build Tools) with the C++ workload.

Each `scripts\*.cmd` runs `scripts/build-windows.py`:

| Command | Result |
|---|---|
| `scripts\bootstrap.cmd` | everything below, and `.env` from `.env.example` |
| `scripts\build-gui.cmd` | `build/gui-win/ounce2nx-gui.exe` and its `resources\` |
| `scripts\build-shader-tools.cmd` | `external/bin/o2n-uam.exe`, `external/xlate/` (with its own .NET runtime), `external/shader-venv/` |
| `scripts\build-hacbrewpack.cmd` | `external/bin/hacbrewpack.exe` |

`python scripts/build-windows.py <command>` runs the same steps one at a
time (`deps`, `gui`, `uam`, `xlate`, `venv`, `hacbrewpack`); `--force`
rebuilds what is up to date. The pinned downloads (borealis with
[tools/borealis/o2n-borealis.patch](../tools/borealis/o2n-borealis.patch),
WinFlexBison, Mbed TLS, the fonts) are fetched into `external\` and checked
against their hashes. The GUI builds with the Visual Studio 2022 generator;
borealis carries a small MSVC patch (upstream builds Windows with MinGW
only), applied by the fetch.

The Switch-side builds (the runtime, the settings app, the cave checks)
still need devkitPro: install [devkitPro for
Windows](https://devkitpro.org/wiki/Getting_Started) with devkitA64,
libnx, deko3d, uam and switch-tools, and run the `make` targets in a bash
shell such as git-bash (`make`, `make game PROFILE=…`, `make check-cave`).
A release's prebuilt tools carry the runtime and the settings app already.

## Prerequisites (Linux)

- Linux x86-64.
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
| `make` | `build/o2n-game.nso` (the runtime) and `build/Ounce2NX.nro` (the settings app) |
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

## Troubleshooting

| Problem | Fix |
|---|---|
| `Please set DEVKITPRO` | `source scripts/env.sh` |
| deko3d or uam not found | install the devkitPro packages `deko3d` and `uam` |
| `make game` says keys are missing | set `O2N_KEYS` to your keyset |
| `hacbrewpack not found` | run `scripts/build-hacbrewpack.sh` |
| The install stays at "checking" | the console lacks signature patches |
| "No game files for this title" | copy the game (`sdftp.py push-game`) |
