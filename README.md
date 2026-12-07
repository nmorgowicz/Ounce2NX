# Ounce2NX

Ounce2NX runs Switch 2 games natively on a Switch 1, from your own game
dumps. Each game gets its own installable NSP.

The game's code runs directly on the Switch 1. Ounce2NX fills in what the
Switch 1 is missing and converts the game's shaders for its GPU.

## Games (work in progress)

- Pokopia
- Mario Tennis Fever
- Fast Fusion

Other games are untested.

## What you need

- A Switch 1 with Atmosphère, signature patches and an NSP installer
- Your own dump of the game: its `exefs` and `romfs` folders, or a `.nup`
  file
- Your console's keys (`prod.keys`)
- A PC with Windows (x86-64) or Linux (x86-64)
- A way to copy files to the SD card: an FTP app on the Switch, USB, or a
  card reader
- ffmpeg, if you want to re-encode a game's movies

## Getting started

1. **Windows**: Download `Ounce2NX-windows-x86_64.zip` from [Releases](../../releases),
   unzip it to any folder with enough free space, and double-click `Ounce2NX.exe`.
   (Portable mode keeps settings, shader work files, and outputs in `data/` next to `Ounce2NX.exe`.)

   **Linux**: Download `Ounce2NX-x86_64.AppImage` from [Releases](../../releases) and
   start it:

   ```bash
   chmod +x Ounce2NX-x86_64.AppImage
   ./Ounce2NX-x86_64.AppImage
   ```

2. In **Setup**, choose your keys file.
3. In **Console**, choose how to reach the SD card and test the connection.
4. In **Games**, open your game (or add one with **New game…**) and follow
   its steps: choose the dump, build the title, build the shader pack, copy
   everything to the console.
5. On the Switch, install `/switch/ounce2nx/install/<Name>.nsp` with your
   NSP installer. Then start the game from the home screen.

You can change each game's settings in the **Ounce2NX** app in the homebrew
menu.

To copy the files yourself, see
[docs/usage.md](docs/usage.md#copying-by-hand).

## Windows

The recommended way on Windows 10/11 (x86-64) is the native portable zip
(`Ounce2NX-windows-x86_64.zip`): unzip it and run `Ounce2NX.exe`. It bundles
Python, the .NET runtime, all shader and NSP tools, and native USB (MTP)
copying via Windows Portable Devices — no WSL2, Python, or .NET install
needed. Keep `portable.txt` next to `Ounce2NX.exe` to store all settings,
outputs, and shader work files in `data/` inside the unzipped folder.

To build natively on Windows from source:

```powershell
git clone https://github.com/nmorgowicz/Ounce2NX
cd Ounce2NX
scripts\bootstrap.cmd
```

`scripts\bootstrap.cmd` (which runs `python scripts/build-windows.py --all`)
fetches everything the build needs into the checkout — a MinGW gcc, meson,
WinFlexBison, the .NET SDK, a CPython for the bundle — and produces
`build\gui\Ounce2NX.exe`, the shader tools, hacBrewPack and the USB
helper. One step at a time: `scripts\build-gui.cmd`,
`scripts\build-shader-tools.cmd`, `scripts\build-hacbrewpack.cmd`. Only git
and Python 3 must be on the PATH.

- The runtime and the settings app (built with devkitPro) come with a
  release's prebuilt tools; the app offers to install them. To build them
  yourself: [devkitPro for Windows](https://devkitpro.org/wiki/Getting_Started)
  and the `make` targets in
  [docs/building.md](docs/building.md#build-targets) (those run in a bash
  shell, for example git-bash).
- Movie re-encoding needs ffmpeg on the PATH (`winget install ffmpeg`).
- A shader pack build wants memory and disk: as much RAM as you can spare
  and about 30 GB free on the work drive (Setup chooses it).

## Building from source

With devkitPro installed:

```bash
./scripts/bootstrap.sh
source scripts/env.sh
make shader-tools
make gui
```

Details in [docs/building.md](docs/building.md). The command line tools are
in [docs/usage.md](docs/usage.md).

## Documentation

- [docs/gui.md](docs/gui.md): the desktop app
- [docs/usage.md](docs/usage.md): the command line tools
- [docs/building.md](docs/building.md): building from source
- [docs/profile.md](docs/profile.md): game profiles
- [docs/faq.md](docs/faq.md): questions and answers
- [docs/licences.md](docs/licences.md): third-party licences

## Legal

Only use dumps of games you own, on a console you own.

Ounce2NX contains no game files, keys or Nintendo code. Your keys stay on
your PC and are only used to pack the title. What you build from your dump
(titles, shader packs, movie packs) contains game data, so don't share it.

Questions about getting games, keys or dumps will be closed.

Ounce2NX is not affiliated with Nintendo. Nintendo Switch is a trademark of
Nintendo. Game names belong to their owners.

## Credits

- [devkitPro](https://devkitpro.org/), [libnx](https://github.com/switchbrew/libnx),
  deko3d and uam: toolchain, system library and graphics
- [nxnative](https://github.com/seedds/nxnative): the video decoder
  protocol, the Switch 2 shader decoder, the shader extractor's design and
  the CRA archive reader
- Ryujinx's shader library: shader translation
- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere): kernel
  reference
- [nx-hbloader](https://github.com/switchbrew/nx-hbloader): how game code is
  loaded
- [libvpx](https://chromium.googlesource.com/webm/libvpx): movie decoding
- [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR):
  upscaling
- Timothy Lottes' FXAA 3.11: the anti-aliasing algorithm
- [borealis](https://github.com/xfangfang/borealis): the settings app and
  desktop app UI
- [hacBrewPack](https://github.com/gayhearts/hacBrewPack) and
  [Mbed TLS](https://github.com/Mbed-TLS/mbedtls): NSP packing
- [IBM Plex](https://github.com/IBM/plex), [stb](https://github.com/nothings/stb),
  [SDL2](https://libsdl.org),
  [python-build-standalone](https://github.com/astral-sh/python-build-standalone),
  the [AppImage runtime](https://github.com/AppImage/type2-runtime) and the
  .NET runtime

Licence texts: [docs/licences.md](docs/licences.md).

## License

MIT, see [LICENSE](LICENSE).
