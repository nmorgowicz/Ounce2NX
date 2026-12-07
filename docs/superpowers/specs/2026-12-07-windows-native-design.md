# Ounce2NX Native Windows (`x86_64`) Support — Design

## Intent & Why

Ounce2NX currently ships a Linux AppImage and asks Windows users to run it inside WSL2 (which suffers from memory caps, slow `/mnt/c` I/O, extra OpenGL/ffmpeg setup, and no USB copying). The goal is a first-class native Windows x86-64 build that launches like a normal Windows application (`Ounce2NX.exe`) with every desktop feature working out of the box—no WSL2, no separate Python or .NET installation required.

## Goals

1. **Double-click portable Windows app (`Ounce2NX.exe`)**:
   - Native Windows x86-64 GUI built with MSVC + SDL2 + OpenGL (borealis), embedded application icon, no background console window flash, native Windows file/folder pickers.
   - Distributed as a runnable portable folder (`dist/Ounce2NX-windows-x86_64/`) and zip archive (`dist/Ounce2NX-windows-x86_64.zip`), plus the standalone toolkit archive (`dist/ounce2nx-toolkit-windows-x86_64.zip`) and `SHA256SUMS`.
   - Zero first-run copy overhead: the portable bundle contains the unpacked app, embedded Python (with `lz4` and `backports.zstd`), checkout source, and Windows prebuilt tools ready to run immediately.
2. **All desktop features working natively on Windows**:
   - **Setup & Doctor**: accurate Windows checks (keys, runtime, settings app, hacBrewPack, switch-tools, shader tools, bundled .NET runtime, shader Python, RAM, free disk space, output/work dirs, optional ffmpeg, native USB MTP).
   - **Games**: dump folder selection, `.nup` extraction, NSP title building (with icon conversion), module fetching, shader pack building (extract, translate, compile, pack, stop & resume, memory throttling), and movie pack re-encoding (when `ffmpeg` is available).
   - **Console**: Wi-Fi (FTP), SD card folder / drive letter, **and** native USB cable (MTP) via Windows Portable Devices (WPD), plus fetching runtime logs and pushing `Ounce2NX.nro`.
   - **Activity & Settings**: log streaming/redaction, thread/memory/best-of-two shader settings.
3. **Full native Windows host toolchain + Switch runtime**:
   - `o2n-uam.exe`: devkitPro `uam` at pinned commit with `tools/shaders/uam/o2n-uam.patch`.
   - `hacbrewpack.exe`: pinned `hacBrewPack` (GPL-2.0) built strictly against Mbed TLS 2.16.12 (never the bundled Apache-2.0-only 2.6.1 copy), with source zip `hacbrewpack-source-<commit>.zip`.
   - `npdmtool.exe`, `nacptool.exe`: devkitPro `switch-tools` Windows binaries (built or collected standalone with no missing MinGW/MSYS2 DLLs).
   - `o2n_xlate.exe`: self-contained `.NET 10` (`win-x64`, `InvariantGlobalization=true`) publish with .NET license texts.
   - `o2n-mtp.exe`: small native C++17 Windows Portable Devices (WPD) helper for Switch USB MTP transfers.
   - Switch binaries: `build/o2n-game.nso` (built with patched `o2n-uam.exe` so present upscalers stay enabled) and `build/Ounce2NX.nro`.
4. **Zero-C-drive-bloat constraint**:
   - Local builds keep **all** temporary files, downloads, caches, and portable build tools inside the repository folder (`.tmp/`, `.tools/`, `external/`, `build/`, `dist/`) by explicitly setting `TEMP`, `TMP`, `TMPDIR`, `PIP_CACHE_DIR`, `NUGET_PACKAGES`, `DOTNET_CLI_HOME`, and `XDG_CACHE_HOME`.
   - Portable runtime mode in `Ounce2NX.exe`: when a marker file (`portable.txt`) exists beside `Ounce2NX.exe` (or `O2N_DATA_DIR` is set), settings (`desktop.ini`), data/checkouts, default shader `work/` dir, and temp files live under `<exe_dir>/data/` instead of `%APPDATA%` / `%LOCALAPPDATA%` / `%TEMP%` on `C:`.
5. **CI & Fork delivery**:
   - Update `.github/workflows/release.yml` to build `ounce2nx-toolkit-windows-x86_64.zip` and `Ounce2NX-windows-x86_64.zip` on `windows-latest` alongside the existing Linux jobs and include them in the draft release and `SHA256SUMS`.
   - Commit clean source changes (passing `scripts/check-public-tree.sh`) and push to `BanhMi93P/Ounce2NX`.

## Non-Goals

- Windows ARM64 builds (x86-64 only).
- Windows installer (MSI / InnoSetup / NSIS); portable folder + `.zip` is the target format.
- Bundling `ffmpeg.exe` in the zip (remains optional on `PATH`, matching Linux AppImage).
- Modifying Switch-side runtime behavior (`src/runtime/`, `src/game/`), beyond build-system detection of `o2n-uam.exe`.

## Anti-Goals

- Writing build caches, downloaded toolchains, temp files, or portable app data onto drive `C:`.
- Shipping `o2n-game.nso` built with stock `uam` (upscalers disabled).
- Shipping `hacbrewpack.exe` linked against Mbed TLS 2.6.1 or missing license/GPL-source artifacts.
- Shipping Windows binaries with stray non-system DLL dependencies (e.g. `msys-2.0.dll`, unbundled `libstdc++-6.dll`, `VCRUNTIME` mismatches).
- Breaking existing Linux builds or AppImage packaging.
- Committing tokens, secrets, console keys, local machine paths, or build outputs to git.

## Constraints

- **Licensing compliance**: `scripts/collect-licenses.py` must accurately index and bundle all licenses for Windows builds (`winbundle` target: borealis + SDL2 + IBM Plex + portable-file-dialogs + stb + Windows Python + `lz4` + `backports.zstd` + `o2n-mtp` MIT + toolkit licenses), and `hacbrewpack-source-<commit>.zip` must accompany `hacbrewpack.exe`.
- **Public tree hygiene**: `scripts/check-public-tree.sh` must pass; `.tools/`, `.tmp/`, `dist/` must be gitignored and no local filesystem paths or secrets may appear in tracked files.
- **No console window flashes**: All GUI-spawned subprocesses (engine, Python tools, `o2n-uam.exe`, `o2n_xlate.exe`, `hacbrewpack.exe`, `o2n-mtp.exe`) must run with `CREATE_NO_WINDOW` when launched from the GUI/engine on Windows.

## Architecture & Decided Parts

### 1. Desktop App (`src/gui/`)

- **Build**: MSVC (VS 2022) + CMake + Ninja, `O2N_GUI_SYSTEM_SDL2=OFF`, `SDL_AUDIO=OFF`, `WIN32_TERMINAL=OFF`, static CRT or bundled MSVC runtime DLLs (or `/MT` where compatible with SDL2/borealis; builder chooses cleanest zero-missing-DLL approach and verifies PE imports).
- **Executable name & icon**: On Windows, embed a `.rc` resource with `Ounce2NX.ico` (generated from `src/settings/res/img/o2n_icon.png` or `src/settings/icon.jpg`) and version metadata; package as `Ounce2NX.exe`.
- **Portable mode (`src/gui/engine.cpp`)**:
  - Detect portable mode if `O2N_DATA_DIR` is set or `<appDir>/portable.txt` exists.
  - In portable mode:
    - `dataDir()` -> `<appDir>/data` (or `O2N_DATA_DIR`).
    - `settingsFile()` -> `<dataDir>/desktop.ini`.
    - When spawning `o2n_engine.py`, pass default `O2N_WORK=<dataDir>/work` and `O2N_OUTPUT=<dataDir>/output` (unless user explicitly chose another folder in settings) and `TEMP`/`TMP=<dataDir>/tmp` (ensuring directory exists) so titles, shader builds, and MTP temp splits stay inside the portable folder rather than `C:` `[Our call]`.
  - **Bundled Python & Checkout discovery (`[Our call]`)**:
    - `pythonCommand()`: if `settings().python` is empty, check `<appDir>/python/python.exe` first before falling back to `py -3` / `python`.
    - `findRepo()`: check `<appDir>/checkout` first (when portable), before walking up from `<appDir>` and `current_path()`.
    - The bundled `<appDir>/checkout` does not carry `.o2n-source.json` (it is trusted automatically like a local clone, avoiding an untrusted-download prompt on first start), and in portable mode if `settings().repo` points to a missing folder (e.g. after moving the portable folder to another drive/path), startup automatically re-resolves to `<appDir>/checkout`.
    - Thus the portable bundle (`Ounce2NX.exe` + `resources/` + `engine/` + `python/` + `checkout/` + `source/hacbrewpack-source-<commit>.zip` + `portable.txt`) starts immediately with zero first-run unpacking, zero duplication, and survives folder relocation.
- **Setup tab (`src/gui/setup_tab.cpp`)**:
  - Keep `"Build Ounce2NX itself"` (`build-app`) Linux/macOS-only inside the GUI (preserving the existing `platform != "windows"` guard), since the Windows bundle ships prebuilt `o2n-game.nso` and `Ounce2NX.nro`, and Windows source builds use `python scripts/build-windows.py` `[Our call]`.
- **Console tab (`src/gui/console_tab.cpp`)**:
  - Enable the `"usb"` ("USB cable") transfer mode on `_WIN32` alongside `__linux__`, with Windows-accurate help text explaining MTP via Switch USB file transfer app (e.g. DBI / Haze) with no extra tools required.

### 2. Native Windows USB (MTP) Helper (`src/mtp/` + `scripts/o2n_card.py`)

- **New native helper `src/mtp/` -> `external/bin/o2n-mtp.exe`**:
  - Small C++17 console utility built with CMake + MSVC linking only standard Windows system libraries (`ole32`, `oleaut32`, `portabledeviceguids`).
  - Uses Windows Portable Devices COM API (`IPortableDeviceManager`, `IPortableDevice`, `IPortableDeviceContent`, `IPortableDeviceProperties`, `IPortableDeviceResources`).
  - CLI subcommands (UTF-8 stdin/stdout/args, structured JSON or simple line protocol, non-zero exit + clear stderr on error):
    - `storages`: list available MTP storages (`<device_id>\t<storage_id>\t<friendly_name>`).
    - `info <device_id> <storage_id> <path>`: report whether `<path>` exists, `file` or `dir`, and byte size.
    - `list <device_id> <storage_id> <path>`: list child entry names in `<path>`.
    - `mkdir <device_id> <storage_id> <path>`: create missing directory chain recursively.
    - `get <device_id> <storage_id> <path> <local_file>`: stream remote object to local file.
    - `put <device_id> <storage_id> <local_file> <path>`: create/replace remote file at `<path>` streaming from local file.
    - `rm <device_id> <storage_id> <path>`: delete remote object.
    - `rename <device_id> <storage_id> <path> <new_name>`: rename remote object in place via `WPD_OBJECT_ORIGINAL_FILE_NAME` / `WPD_OBJECT_NAME` property update.
- **Python integration (`scripts/o2n_card.py`)**:
  - Add `WinMtpCard(Card)` mirroring `GioCard` semantics (same `pick_storage` logic checking `/switch/ounce2nx` or sole storage with `/switch`, same `.part` + verify + rename pattern, same `tmpdir` for split parts > 4 GiB and `--full` readback verification).
  - On `os.name == "nt"`, `open_card("usb", tmpdir)` and `open_card("mtp", tmpdir)` use `WinMtpCard`.
  - Locate `o2n-mtp.exe` in `external/bin/o2n-mtp.exe`, next to executable, or on `PATH`.
- **Doctor check (`tools/engine/o2n_engine.py`)**:
  - On Windows, `"usb"` check verifies `o2n-mtp.exe` is present and reports `"Ready"` instead of `"not available on this system"`.

### 3. Engine, Shader Pipeline & Cross-Platform Fixes

- **`tools/shaders/o2n_shbuild.py`**:
  - Default `--uam`: resolve `o2n-uam.exe` on Windows (`EXE = ".exe" if os.name == "nt" else ""`).
  - `free_memory()`: implement Windows support via `ctypes` `GlobalMemoryStatusEx` (`ullAvailPhys`).
  - Crash detection in `Compiler._compile()`: treat `rc < 0 or (os.name == "nt" and rc >= 0x80000000)` as a crash to trigger the no-`precise` retry.
  - Guard `os.sync()` with `if hasattr(os, "sync"): os.sync()`.
  - Pass `creationflags=subprocess.CREATE_NO_WINDOW` on Windows for `uam` / `xlate` / `o2n_shpack` subprocesses when no console is attached.
- **`tools/host/o2n_shpack.py`**:
  - Replace `p.split(":", 1)` with a Windows-safe splitter (e.g. split on `:` that is not preceded by a single drive letter followed by `\` or `/`, so `G:\work\dksh:G:\work\glsl` parses cleanly as `("G:\\work\\dksh", "G:\\work\\glsl")`, while keeping Linux `a:b` unchanged).
- **`tools/engine/o2n_engine.py`**:
  - Ensure `o2n-uam.exe` is handled cleanly in `doctor_checks()` and `tool_paths()`.
  - Ensure `shader_python()` detects bundled `<exe_dir>/python/python.exe` (when running under bundled Python that already has `lz4` + `backports.zstd`) in addition to `external/shader-venv/Scripts/python.exe`, so a portable user doesn't have to create a separate venv!
  - Verify `JobLock` on Windows handles stale locks, process-alive checks, and concurrent `job-watch`/`job-stop` reliably without file-handle locking conflicts.
  - Ensure `run_tool()` and other subprocess spawns use `CREATE_NO_WINDOW` on Windows and respect `O2N_WORK` / `TEMP` for temporary directories (`sdftp.py` / `o2n_card.py` `--tmp` defaults to `<work_root>/.tmp` if `O2N_WORK` is set so huge 4 GiB RomFS part splits never hit `C:\Users\...\Temp`).
- **`app/Makefile`**:
  - Check for `external/bin/o2n-uam.exe` as well as `external/bin/o2n-uam` so Switch runtime builds on Windows enable `-DO2N_UAM_PATCHED=1` and compile upscaler shaders with the patched `uam`.

### 4. Windows Build, Toolkit & Packaging Scripts

- **`scripts/build-windows.py`**:
  - Pure Python build orchestrator for Windows x86-64 (runnable locally on Windows and on GitHub Actions `windows-latest`).
  - Sets repo-local `TEMP`, `TMP`, `TMPDIR`, `PIP_CACHE_DIR`, `NUGET_PACKAGES`, `DOTNET_CLI_HOME` inside `<repo>/.tmp` and `<repo>/.tools`.
  - Supports targeted flags (`--uam`, `--hacbrewpack`, `--xlate`, `--mtp`, `--switch-tools`, `--switch-runtime`, `--gui`, `--toolkit`, `--bundle`, `--all`, `--skip-switch-runtime`) so both local end-to-end builds and CI multi-job builds work cleanly.
  - Bootstraps missing build-only tools into `<repo>/.tools/` (never installing globally or to `C:`):
    - Portable `.NET 10 SDK` (if `dotnet --list-sdks` has no `10.x`).
    - Portable `winflexbison` (`win_bison.exe`, `win_flex.exe`) for building `uam`.
    - Local build venv (`.tools/build-venv`) with `mako` and `meson`.
  - Builds native binaries with verified standalone PE imports:
    - `o2n-uam.exe` (patched `uam` via Meson + Ninja + MSVC or static MinGW).
    - `hacbrewpack.exe` (pinned commit + Mbed TLS 2.16.12 with `MBEDTLS_CMAC_C`, `MBEDTLS_CHECK_PARAMS`, `MBEDTLS_PARAM_FAILED`, symbol-verified against `mbedtls_platform_zeroize` and no `mbedtls_gf128mul_x_ble`).
    - `npdmtool.exe`, `nacptool.exe` (copied from `DEVKITPRO/tools/bin` when present, or built natively from devkitPro `switch-tools` on CI where devkitPro isn't installed on the Windows runner).
    - `o2n-mtp.exe` (MSVC CMake build).
    - `o2n_xlate.exe` (`dotnet publish -r win-x64 --self-contained true -p:InvariantGlobalization=true`, copies .NET license texts, runs `o2n_xlate.exe selftest`).
    - `build/o2n-game.nso` + `build/Ounce2NX.nro` (locally invoked via `C:\devkitPro\msys2\usr\bin\bash.exe` with repo-local `TMPDIR` and `o2n-uam.exe`; on CI downloaded from `switch` job).
    - `build/gui/Ounce2NX.exe` + `resources/` + `engine/`.
  - Packages:
    - `dist/ounce2nx-toolkit-windows-x86_64.zip` + `dist/hacbrewpack-source-<commit>.zip` + `dist/SHA256SUMS` (via `scripts/build-toolkit.py`).
    - `dist/Ounce2NX-windows-x86_64/` and `dist/Ounce2NX-windows-x86_64.zip` (portable app with pinned Windows `python-build-standalone` + `lz4` + `backports.zstd`, stripped of `tkinter`/Tcl/Tk, unpacked checkout + toolkit, `source/hacbrewpack-source-<commit>.zip` embedded for GPL-2.0 compliance, `portable.txt`, and complete `resources/licenses/`). `[Our call]`
- **`scripts/build-toolkit.py` & `scripts/collect-licenses.py`**:
  - Include `external/bin/o2n-mtp.exe` on Windows; verify Windows PE imports (no non-system DLLs missing from the binary's own directory).
  - Include both `build-hacbrewpack.sh` and `build-windows.py` inside `hacbrewpack-source-<commit>.zip` (deterministic timestamps from the pinned commit) so Linux and Windows CI jobs produce byte-identical GPL-2.0 source archives with no filename collision in `release.yml` `[Our call]`.
  - Add `"winbundle"` license collection target (Windows Python + SDL2 without Wayland/AppImage/FUSE + `o2n-mtp`).
  - Allow Windows self-contained .NET runtime DLLs in `check_xlate()`.
- **`.github/workflows/release.yml` & Git Delivery (`[Our call]`)**:
  - Add `windows` job (`runs-on: windows-latest`, `needs: switch`, `.NET 10`, MSVC + MinGW-w64, downloads `switch` artifact, builds Windows tools, runs `o2n_xlate.exe selftest`, builds toolkit + portable `Ounce2NX-windows-x86_64.zip`, runs headless smoke tests verifying GUI/engine/doctor/MTP helper/PE imports).
  - Include Windows toolkit zip and `Ounce2NX-windows-x86_64.zip` in the draft GitHub release and combined `SHA256SUMS` (deduplicating the shared `hacbrewpack-source-<commit>.zip`).
  - Commit all clean source changes (including `docs/superpowers/` specs/plans, verified clean by `scripts/check-public-tree.sh`, never committing secrets or build outputs) and push directly to `main` on `BanhMi93P/Ounce2NX` after local Windows build and smoke-test verification pass. Live GitHub Actions `workflow_dispatch` / tag release runs are left to the user unless requested.

## What's Left to the Builder

- Choice between MSVC vs statically-linked MinGW-w64 for compiling `o2n-uam.exe` and `hacbrewpack.exe` (whichever compiles upstream Meson/Makefile sources cleanest with zero non-system DLL dependencies).
- Exact pinning of the Windows `python-build-standalone` release archive (matching the Linux AppImage's `cpython-3.12.16+20261026` `x86_64-pc-windows-msvc-install_only.tar.gz` and its SHA-256) and `winflexbison` / `switch-tools` versions for CI.
- Exact Windows PE import checker implementation (e.g. parsing PE import directory directly in pure Python so it requires no external `dumpbin`/`objdump`).
- Exact MSVC CRT linking choice (`/MT` vs bundling UCRT/VCRUNTIME redist DLLs) for `Ounce2NX.exe` and `o2n-mtp.exe`.
- Smoke test suite design to verify the portable bundle locally on Windows (doctor checks, NUP/profile/shader-pack dry tests, `o2n_xlate.exe selftest`, `o2n-uam.exe` compile test, `o2n-mtp.exe storages`, launching `Ounce2NX.exe` with `O2N_UI_SCRIPT` headless/windowed test).
