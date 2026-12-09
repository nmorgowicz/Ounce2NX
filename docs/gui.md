# The desktop app

The desktop app takes a game from your dump to a title on the console and
copies everything to the SD card. It runs natively on Windows (x86-64) and Linux.

## Windows portable bundle

`Ounce2NX-windows-x86_64.zip` is self-contained: unzip it anywhere and open
`Ounce2NX.exe`. It carries the checkout, prebuilt Windows tools (`o2n-uam.exe`,
`hacbrewpack.exe`, `npdmtool.exe`, `nacptool.exe`, `o2n-mtp.exe`, `o2n_xlate.exe`
with its .NET runtime), the Switch runtime/settings app, and an embedded Python
with `lz4` and `backports.zstd`.

While `portable.txt` sits next to `Ounce2NX.exe`, all settings (`desktop.ini`),
outputs, shader work files, and temporary files stay under `data/` beside the
executable rather than `%APPDATA%` / `%LOCALAPPDATA%`. USB cable copying works
natively via Windows Portable Devices (MTP). Optional: `ffmpeg` on `PATH` for
re-encoding movies.

## AppImage

`Ounce2NX-x86_64.AppImage` needs nothing else installed: it carries the
source of its own version, that version's prebuilt tools and a Python for
the shader extractor. At its first start it installs them into
`~/.local/share/ounce2nx/` and runs from there.

It needs a graphics driver with OpenGL, glibc 2.35 or newer (Ubuntu 22.04
and later) and FUSE. Without FUSE, start it with
`--appimage-extract-and-run`. Optional: `ffmpeg` (movies), `gio` with
gvfs-mtp (USB copies), and zenity or kdialog for file dialogs (without one,
paths are typed).

On Windows it is a native app: build it with `scripts\bootstrap.cmd`, or
unzip the portable bundle from a release
([README](../README.md#windows)); the page's features are the same, USB
copying included.

To run a build from source instead: `make gui` on Linux or
`scripts\build-gui.cmd` on Windows, then
`build/gui/ounce2nx-gui` or `build\gui-win\ounce2nx-gui.exe`
([building.md](building.md)).

## The pages

- **Setup**: what this PC has, and what is missing with how to get it. Choose
  your keyset here. **Where files go** sets the output folder (titles and
  packs) and the work folder (where shader packs are built).
- **Games**: the game profiles. **New game…** adds a game without a profile
  from a dump folder or a `.nup` file. A game's page shows its steps:
  1. **Game dump**: your dump folder, holding `base/` and/or
     `updates/<version>/`, each with `exefs` and `romfs`. A dump of another
     update than the profile's is refused. **Extract a NUP…** writes a dump
     folder out of a `.nup` file.
  2. **Title (NSP)**: builds the title with the runtime. It needs building
     again only when the runtime's code changed. **Choose an icon…** takes
     any picture and converts it.
  3. **Game modules**: only for games that load code at run time. Copy the
     game, install the title, let it run for a minute (without a shader pack
     the screen stays black), then **Fetch the modules**.
  4. **Shader pack**: extracts, translates and compiles the game's shaders.
     **Stop** and **Continue** pick up where it stopped. Before it starts or
     goes on, the step shows the work folder it will use (the resolved path,
     including a portable or chosen one) and what the next build reuses:
     the found shaders, the translation and the compilation are each kept
     while the dump, extractor, translator and compiler that made them are
     unchanged. A new translator translates every shader again; a new
     compiler compiles only the shaders its changes reach, or every shader
     when its version is unknown. While translating and compiling, the
     progress says how many shaders are done and, after the first half
     minute, about how long the rest takes (from the rate so far; while
     compiling it is weighted by shader size, since the largest shaders go
     first). It also says how many sources are new, reused and failed.
     After an app update whose shader compiler changes some of the pack's
     shaders, the step opens again: the new build compiles only those. A
     pack you picked yourself gets the same check.
  5. **Copy to the console**: what was copied, and what changed since.
     **Copy what changed** sends only that.

  **Handheld clocks** (before the title) picks the clocks the game asks for
  in handheld mode. **Movie pack** (after the shader pack) re-encodes movies
  larger or faster than the size and frame rate you choose (needs ffmpeg).
  A game whose profile requires a movie pack gets it when the title is
  built, and a copy without a current pack is refused.

  **Remove…** at the top of a game's page deletes parts of the game on the
  SD card, or all of them (**Uninstall game**), and what the app made for it
  on this PC: the title, its own shader pack, the shader work files and the
  movie pack. Your dump and the game's profile are never deleted. Parts
  removed from the card are sent again by the next copy.
- **Console**: how files reach the SD card (Wi-Fi with an FTP app, USB, or a
  card folder), a connection test, fetching logs, and copying the settings
  app. To copy the files yourself: [usage.md](usage.md#copying-by-hand).
- **Activity**: what the tools printed. IP addresses, console serials and
  title IDs are hidden, so it can be shared.
- **Settings**: how shader packs are built.
  - **Threads**: how many compiles run at once. Default: every CPU thread
    but two.
  - **Memory**: how many GiB the compiles may use. Default: the free memory
    minus 2 GiB.
  - **Best of two**: builds each shader two ways and keeps the faster one.
    The build takes much longer and the game gets only a little faster.
    Off by default.
  - **Rebuilds**: what happens when a pack is built again, for example
    after an update of the tools.
    - **Full pack** (default): the whole pack is written and copied again.
      Uses less space on the SD card.
    - **Fix pack**: only the changed shaders go into a small extra file,
      `shaders.fix.pack`, and only that file is copied. Copies faster, uses
      more space on the card.

After copying, install `sdmc:/switch/ounce2nx/install/<Name>.nsp` with an
NSP installer. A title with a new icon or name may keep the old one on the
home screen until the icon cache is emptied (the settings app, **System**).

The app's settings are kept in `~/.config/ounce2nx/desktop.ini`.

## Prebuilt tools

A release carries the AppImage and the prebuilt tools it contains: the
runtime, the settings app, hacBrewPack, npdmtool, nacptool, uam and the
shader translator with its own .NET runtime. The release workflow
(`.github/workflows/release.yml`) builds them on Ubuntu 22.04 — and, with
`scripts/build-windows.py`, the same set as Windows executables — and tests
the AppImage there and on Debian, Fedora and Arch Linux. It runs for a
pushed `v*` tag (a draft release) and by hand. The desktop app installs
its system's toolkit on first start. See
[building.md](building.md#release-builds).
