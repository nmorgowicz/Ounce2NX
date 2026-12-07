# Ounce2NX Native Windows (`x86_64`) Support Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver a self-contained native Windows x86-64 desktop application (`Ounce2NX.exe`) with full feature parity (including native Windows USB MTP, shader pack building, NSP packing, portable zero-C-drive storage, and GitHub Actions Windows release CI), built and verified locally inside the repository folder and pushed to `BanhMi93P/Ounce2NX`.

**Architecture:** Build on Ounce2NX's existing Windows scaffolding in `src/gui/` and `tools/engine/` by fixing remaining Windows bugs in the shader/engine Python pipeline, adding a small native C++17 WPD COM CLI helper (`src/mtp/` -> `o2n-mtp.exe`) wired into `scripts/o2n_card.py` and `console_tab.cpp`, adding portable mode + Windows icon resources to `src/gui/`, compiling all native host tools (`o2n-uam.exe`, `hacbrewpack.exe`, `npdmtool.exe`, `nacptool.exe`, `o2n-mtp.exe`, self-contained `.NET 10` `o2n_xlate.exe`, `Ounce2NX.exe`) via a unified repo-local orchestrator (`scripts/build-windows.py`), and packaging a zero-copy portable bundle verified by `scripts/test-win-bundle.py`.

**Tech Stack:** C++17 (MSVC VS 2022 + Windows SDK WPD COM + borealis/SDL2), C/C++ (MinGW-w64 `w64devkit` for `uam`/`hacBrewPack`/`switch-tools`), C#/.NET 10 (`win-x64` self-contained), Python 3.12 (`python-build-standalone` + `lz4` + `backports.zstd`), devkitPro `devkitA64`/`libnx`/`deko3d`, CMake, Ninja, Meson, GitHub Actions.

**Spec:** `docs/superpowers/specs/2026-12-07-windows-native-design.md`

## Global Constraints

- **Zero-C-drive-bloat (build):** All local temporary files, downloaded portable tools, pip/NuGet/.NET caches, and build outputs MUST stay inside the repository folder (`.tmp/`, `.tools/`, `external/`, `build/`, `dist/`), with `TEMP`, `TMP`, `TMPDIR`, `PIP_CACHE_DIR`, `NUGET_PACKAGES`, `DOTNET_CLI_HOME`, and `XDG_CACHE_HOME` explicitly redirected.
- **Zero-C-drive-bloat (runtime):** When `<appDir>/portable.txt` exists (or `O2N_DATA_DIR` is set), `desktop.ini`, `data/`, default `O2N_WORK`, default `O2N_OUTPUT`, and `TEMP`/`TMP` MUST reside under `<appDir>/data/` instead of `%APPDATA%` / `%LOCALAPPDATA%` / `%TEMP%`.
- **Standalone PE binaries:** Every shipped `.exe`/`.dll` MUST depend only on standard Windows system DLLs or DLLs shipped beside it (no `msys-2.0.dll`, unbundled `libstdc++-6.dll`, or missing MSVC CRT DLLs).
- **Patched `uam` required for runtime:** `build/o2n-game.nso` MUST be compiled with `external/bin/o2n-uam.exe` (`-DO2N_UAM_PATCHED=1`) and verified not to contain `"built without Ounce2NX's uam"`.
- **GPL-2.0 compliance:** `hacbrewpack.exe` MUST link Mbed TLS 2.16.12 (`mbedtls_platform_zeroize` present, `mbedtls_gf128mul_x_ble` absent), and `hacbrewpack-source-<commit>.zip` (with both `build-hacbrewpack.sh` and `build-windows.py`) MUST ship in `dist/` and inside `Ounce2NX-windows-x86_64.zip` under `source/`.
- **Public tree & secret hygiene:** `scripts/check-public-tree.sh` MUST pass; never commit tokens, keys, local paths, or build outputs; keep Linux builds intact.
- **No console window flashes:** Subprocesses spawned by the GUI/engine on Windows MUST use `CREATE_NO_WINDOW`.

## Review Focus

1. **Windows paths with drive letters, spaces, `!`, and non-ASCII Unicode** (e.g. `D:\!Projects\Ounce2NX` or dumps in `D:\Games\Pokémon\...`) passed through `o2n_shpack.py`, `o2n_shbuild.py`, `o2n-mtp.exe`, and `Process::start` -> must parse and execute without splitting on drive colons or mangling UTF-8. (Pinned in Task 1 & Task 2 tests.)
2. **Relocating the portable folder after first launch** (moving `Ounce2NX-windows-x86_64/` to a new folder/drive after `data/desktop.ini` was written with the old `repo`/`python` path) -> app must automatically re-resolve `<appDir>/checkout` and `<appDir>/python/python.exe` without showing `repo_gone` or `no_python`. (Pinned in Task 3 & Task 5 tests.)
3. **Concurrent `job.json` read/replace on Windows** (`job-watch` reading while `job-run` calls `os.replace`) -> `write_job` must retry transient `PermissionError` rather than crashing the shader build. (Pinned in Task 1 tests.)
4. **Windows MTP edge cases** (no Switch connected, multiple MTP devices plugged in, filenames starting with `-`, nested missing parent directories) -> `WinMtpCard` and `o2n-mtp.exe` must fail cleanly with actionable messages or handle paths safely without hanging. (Pinned in Task 2 tests.)
5. **Stray non-system DLL imports or stock-`uam` runtime** -> `build-toolkit.py` PE checker and `test-win-bundle.py` must reject binaries importing `msys-2.0.dll` / unbundled MinGW/CRT DLLs and reject `o2n-game.nso` built without patched `o2n-uam.exe`. (Pinned in Task 4 & Task 5 tests.)

---

## File Structure Map

| File | Responsibility |
|---|---|
| `.gitignore` | Ignore `.tools/`, `.tmp/`, `dist/` |
| `tools/host/o2n_shpack.py` | Drive-letter-safe `split_pair()` for `<dksh>:<meta>` arguments |
| `tools/shaders/o2n_shbuild.py` | Windows `o2n-uam.exe` default, `GlobalMemoryStatusEx` free RAM, Windows crash code check, guarded `os.sync()`, `CREATE_NO_WINDOW` |
| `tools/engine/o2n_engine.py` | `o2n-uam.exe` discovery, `CREATE_NO_WINDOW` helper, `write_job` Windows `PermissionError` retry, `open_card` `tmpdir` on `O2N_WORK`, Windows `usb` doctor check for `o2n-mtp.exe` |
| `app/Makefile` | Detect `external/bin/o2n-uam.exe` for `O2N_UAM_PATCHED=1` |
| `src/mtp/CMakeLists.txt`, `src/mtp/main.cpp` | Native C++17 WPD COM CLI helper (`o2n-mtp.exe`) |
| `scripts/o2n_card.py` | `WinMtpCard(Card)`, `find_mtp_helper()`, `win_mtp_card()`, Windows `open_card("usb"\|"mtp")` |
| `scripts/make-win-icon.py`, `src/gui/ounce2nx.rc` | Generate `.ico` from `o2n_icon.png` and embed Windows icon/version resource |
| `src/gui/CMakeLists.txt`, `src/gui/engine.hpp`, `src/gui/engine.cpp`, `src/gui/main.cpp`, `src/gui/console_tab.cpp` | Windows `Ounce2NX.exe` output, portable mode (`portable.txt` / `O2N_DATA_DIR`), bundled Python/checkout auto-discovery & relocation recovery, USB cable tab on `_WIN32` |
| `scripts/build-toolkit.py`, `scripts/collect-licenses.py` | Windows PE import validator, `o2n-mtp.exe` in Windows toolkit, `build-windows.py` in `hacbrewpack-source`, `winbundle` license target, Windows `.NET` DLL patterns |
| `scripts/build-windows.py`, `scripts/test-win-bundle.py` | Repo-local Windows build/packaging orchestrator and isolated portable bundle verifier |
| `.github/workflows/release.yml`, `README.md`, `docs/gui.md`, `docs/building.md` | GitHub Actions `windows-latest` job + combined draft release and native Windows docs |
| `tests/test_windows_compat.py`, `tests/test_win_mtp.py`, `tests/test_windows_packaging.py` | Automated unit tests for all Windows compatibility, MTP, and packaging logic |

---

### Task 1: Git hygiene & Python shader/engine Windows compatibility fixes

**Files:**
- Modify: `.gitignore`
- Modify: `tools/host/o2n_shpack.py:375-380`
- Modify: `tools/shaders/o2n_shbuild.py:230-240,810-935,1290-1308`
- Modify: `tools/engine/o2n_engine.py:530-542,1980-1992,2488-2512,2769-2785`
- Modify: `app/Makefile:54-56,235-248`
- Create: `tests/test_windows_compat.py`

**Interfaces:**
- Produces:
  - `o2n_shpack.split_pair(arg: str) -> tuple[str, str]`
  - `o2n_shbuild.free_memory() -> int` (returns available physical bytes on Windows via `GlobalMemoryStatusEx`)
  - `o2n_shbuild.is_crash_returncode(rc: int) -> bool`
  - `o2n_shbuild.default_uam_path() -> str` (prefers `o2n-uam.exe` on Windows)
  - `o2n_engine.popen_kwargs() -> dict` (`{"creationflags": subprocess.CREATE_NO_WINDOW}` on Windows, `{}` elsewhere)
  - `o2n_engine.card_tmpdir() -> str` (returns `<work_root>/.tmp` when `O2N_WORK` is set, else `tempfile.gettempdir()`)

- [ ] **Step 1: Write the failing unit tests in `tests/test_windows_compat.py`**

```python
import os
import sys
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "host"))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))
sys.path.insert(0, os.path.join(ROOT, "tools", "engine"))

import o2n_shpack
import o2n_shbuild
import o2n_engine


class TestWindowsCompat(unittest.TestCase):
    def test_shpack_split_pair_windows_drive_letters_and_unicode(self):
        dk, meta = o2n_shpack.split_pair(
            r"D:\!Projects\Ounce2NX\work\Pokémon\dksh:D:\!Projects\Ounce2NX\work\Pokémon\glsl"
        )
        self.assertEqual(dk, r"D:\!Projects\Ounce2NX\work\Pokémon\dksh")
        self.assertEqual(meta, r"D:\!Projects\Ounce2NX\work\Pokémon\glsl")

    def test_shpack_split_pair_posix_and_relative(self):
        self.assertEqual(o2n_shpack.split_pair("/tmp/a/dksh:/tmp/a/glsl"), ("/tmp/a/dksh", "/tmp/a/glsl"))
        self.assertEqual(o2n_shpack.split_pair("work/dksh:work/glsl"), ("work/dksh", "work/glsl"))

    def test_shbuild_crash_returncode_windows(self):
        self.assertTrue(o2n_shbuild.is_crash_returncode(-1, is_nt=True))
        self.assertTrue(o2n_shbuild.is_crash_returncode(0xC0000005, is_nt=True))
        self.assertFalse(o2n_shbuild.is_crash_returncode(0, is_nt=True))
        self.assertFalse(o2n_shbuild.is_crash_returncode(1, is_nt=True))

    def test_shbuild_free_memory_nonzero_on_windows(self):
        if os.name == "nt":
            self.assertGreater(o2n_shbuild.free_memory(), 0)

    def test_shbuild_default_uam_has_exe_on_nt(self):
        p = o2n_shbuild.default_uam_path(is_nt=True)
        self.assertTrue(p.endswith("o2n-uam.exe"))

    def test_engine_write_job_retries_permission_error(self):
        import tempfile, shutil
        d = tempfile.mkdtemp(dir=os.path.join(ROOT, ".tmp"))
        try:
            real_replace = os.replace
            calls = {"n": 0}
            def flaky_replace(src, dst):
                calls["n"] += 1
                if calls["n"] < 3:
                    raise PermissionError("file in use")
                return real_replace(src, dst)
            with mock.patch.object(o2n_engine, "job_dir", return_value=d), \
                 mock.patch.object(os, "replace", side_effect=flaky_replace):
                res = o2n_engine.write_job("dummy", state="running")
            self.assertEqual(res["state"], "running")
            self.assertEqual(calls["n"], 3)
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def test_engine_card_tmpdir_prefers_work_root(self):
        with mock.patch.dict(os.environ, {"O2N_WORK": os.path.join(ROOT, ".tmp", "work")}):
            td = o2n_engine.card_tmpdir()
            self.assertTrue(td.startswith(os.path.abspath(os.path.join(ROOT, ".tmp", "work"))))
```

- [ ] **Step 2: Run tests to verify they fail**

Run: `New-Item -ItemType Directory -Force .tmp | Out-Null; python -m unittest tests/test_windows_compat.py -v`
Expected: FAIL (`AttributeError` for `split_pair`, `is_crash_returncode`, `default_uam_path`, `card_tmpdir`, etc.)

- [ ] **Step 3: Update `.gitignore`, `tools/host/o2n_shpack.py`, `tools/shaders/o2n_shbuild.py`, `tools/engine/o2n_engine.py`, and `app/Makefile`**

- `.gitignore`: append `.tools/`, `.tmp/`, `dist/`.
- `tools/host/o2n_shpack.py`: add `split_pair(arg)` that scans for `:` at index `i` where `i != 1` (or `arg[0]` is not an ASCII drive letter followed by `\`/`/`), raising `SystemExit` if no separator found; use it at line 378.
- `tools/shaders/o2n_shbuild.py`:
  - Add `default_uam_path(is_nt=None)` returning `external/bin/o2n-uam.exe` on Windows (falling back to `o2n-uam` if only that exists) and use it in `Opts.__init__`.
  - Add `is_crash_returncode(rc, is_nt=None)` returning `rc < 0 or (nt and rc >= 0x80000000)` and use it in `Compiler._compile`.
  - Update `free_memory()` to query `ctypes.windll.kernel32.GlobalMemoryStatusEx` (`avail`) when `os.name == "nt"`.
  - Pass `creationflags=subprocess.CREATE_NO_WINDOW` on Windows in `Compiler.run`, `translate`, and `o2n_shpack` invocation.
  - Guard `os.sync()` with `if hasattr(os, "sync"): os.sync()`.
- `tools/engine/o2n_engine.py`:
  - Add `popen_kwargs()` returning `{"creationflags": getattr(subprocess, "CREATE_NO_WINDOW", 0)}` on `os.name == "nt"`, `{}` otherwise; apply to `subprocess.run`/`Popen` calls in `doctor_checks`, `run_tool`, `cmd_build_nsp`, `cmd_movies`, `nup_tool`, `cmd_setup_python`.
  - Add `card_tmpdir()`: when `O2N_WORK` is set, create and return `<work_root>/.tmp`, else `tempfile.gettempdir()`; pass it to `oc.open_card(via, card_tmpdir())` in `open_card()`.
  - Add short retry loop (up to 10 attempts, 20 ms backoff) around `os.replace(tmp, path)` on `PermissionError` in `write_job()`.
  - In `doctor_checks()`, check `o2n-uam.exe` cleanly so `have` reports the actual binary path.
- `app/Makefile`: check `$(wildcard $(abspath $(TOPDIR)/../external/bin/o2n-uam) $(abspath $(TOPDIR)/../external/bin/o2n-uam.exe))` for both `-DO2N_UAM_PATCHED=1` and `O2N_UAM` / `O2N_UAM_KIND`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `python -m unittest tests/test_windows_compat.py -v`
Expected: All tests PASS.

- [ ] **Step 5: Commit**

```bash
git add .gitignore tools/host/o2n_shpack.py tools/shaders/o2n_shbuild.py tools/engine/o2n_engine.py app/Makefile tests/test_windows_compat.py
git commit -m "fix(windows): compat fixes for shader build, shpack, engine, and Makefile"
```

---

### Task 2: Native Windows USB (MTP) helper (`src/mtp/`) and `WinMtpCard`

**Files:**
- Create: `src/mtp/CMakeLists.txt`
- Create: `src/mtp/main.cpp`
- Modify: `scripts/o2n_card.py:575-591` (add `WinMtpCard`, `find_mtp_helper`, `win_mtp_card`)
- Modify: `tools/engine/o2n_engine.py:432-445,595-605` (Windows `usb` doctor check & fix message)
- Create: `tests/test_win_mtp.py`

**Interfaces:**
- Produces:
  - Executable `external/bin/o2n-mtp.exe` with UTF-8 CLI:
    - `o2n-mtp storages` -> stdout lines `<device_id>\t<storage_id>\t<friendly_name>`
    - `o2n-mtp info <device_id> <storage_id> <posix_path>` -> stdout `file <size>` or `dir 0` (exit 0) or exit 2 if not found
    - `o2n-mtp list <device_id> <storage_id> <posix_path>` -> stdout one child filename per line
    - `o2n-mtp mkdir <device_id> <storage_id> <posix_path>` -> creates missing path segments recursively
    - `o2n-mtp get <device_id> <storage_id> <posix_path> <local_path>`
    - `o2n-mtp put <device_id> <storage_id> <local_path> <posix_path>`
    - `o2n-mtp rm <device_id> <storage_id> <posix_path>`
    - `o2n-mtp rename <device_id> <storage_id> <posix_path> <new_name>`
  - `o2n_card.find_mtp_helper() -> str | None`
  - `o2n_card.WinMtpCard(Card)`
  - `o2n_card.win_mtp_card(tmpdir: str) -> WinMtpCard`

- [ ] **Step 1: Write the failing unit tests in `tests/test_win_mtp.py`**

```python
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import o2n_card


class TestWinMtpCard(unittest.TestCase):
    def test_win_mtp_card_selects_switch_storage_among_multiple_devices(self):
        # Two MTP devices: Android phone (no /switch) and Switch (has /switch/ounce2nx)
        def fake_run(args, check=True):
            cmd = args[0]
            if cmd == "storages":
                return mock.Mock(returncode=0, stdout="dev1\ts1\tPhone\ndev2\ts2\tSwitch SD\n", stderr="")
            if cmd == "info":
                dev, sid, path = args[1], args[2], args[3]
                ok = (dev == "dev2" and sid == "s2" and path in ("/switch/ounce2nx", "/switch"))
                return mock.Mock(returncode=0 if ok else 2, stdout="dir 0\n" if ok else "", stderr="")
            return mock.Mock(returncode=0, stdout="", stderr="")
        with mock.patch.object(o2n_card, "mtp_run", side_effect=fake_run):
            card = o2n_card.win_mtp_card(os.path.join(ROOT, ".tmp"))
        self.assertEqual((card.device_id, card.storage_id), ("dev2", "s2"))

    def test_win_mtp_card_no_devices_raises_clear_error(self):
        with mock.patch.object(o2n_card, "mtp_run",
                               return_value=mock.Mock(returncode=0, stdout="", stderr="")):
            with self.assertRaises(o2n_card.CardError) as ctx:
                o2n_card.win_mtp_card(os.path.join(ROOT, ".tmp"))
        self.assertIn("no console found over USB", str(ctx.exception))

    def test_win_mtp_card_put_dash_filename_and_split_part(self):
        tmp = tempfile.mkdtemp(dir=os.path.join(ROOT, ".tmp"))
        try:
            src = os.path.join(tmp, "sample.bin")
            with open(src, "wb") as f:
                f.write(b"0123456789abcdef")
            calls = []
            def fake_run(args, check=True):
                calls.append(args)
                if args[0] == "info":
                    return mock.Mock(returncode=0 if args[3].endswith(".part") else 2,
                                     stdout="file 8\n" if args[3].endswith(".part") else "", stderr="")
                return mock.Mock(returncode=0, stdout="", stderr="")
            card = o2n_card.WinMtpCard("dev2", "s2", "Switch SD", tmp)
            with mock.patch.object(o2n_card, "mtp_run", side_effect=fake_run):
                card.put(src, "/switch/ounce2nx/games/test/-1234.bin", full=False, base=4, size=8, quiet=True)
            # Uses .part then rename (WPD does not choke on leading '-')
            self.assertTrue(any(c[0] == "put" and c[4].endswith("/-1234.bin.part") for c in calls))
            self.assertTrue(any(c[0] == "rename" and c[4] == "-1234.bin" for c in calls))
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_win_mtp_card_mkdirs_and_unicode_path(self):
        calls = []
        def fake_run(args, check=True):
            calls.append(args)
            return mock.Mock(returncode=0, stdout="", stderr="")
        card = o2n_card.WinMtpCard("dev2", "s2", "Switch SD", os.path.join(ROOT, ".tmp"))
        with mock.patch.object(o2n_card, "mtp_run", side_effect=fake_run):
            card.mkdirs("/switch/ounce2nx/games/Pokémon/romfs")
        self.assertEqual(calls[0][:4], ["mkdir", "dev2", "s2", "/switch/ounce2nx/games/Pokémon/romfs"])
```

- [ ] **Step 2: Run tests to verify they fail**

Run: `python -m unittest tests/test_win_mtp.py -v`
Expected: FAIL (`AttributeError: module 'o2n_card' has no attribute 'WinMtpCard'`).

- [ ] **Step 3: Implement `src/mtp/CMakeLists.txt` and `src/mtp/main.cpp`**

- `src/mtp/CMakeLists.txt`: C++17 MSVC executable `o2n-mtp`, static CRT (`CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded"`), links `ole32`, `oleaut32`, `portabledeviceguids`, `/W4 /utf-8 /DUNICODE /D_UNICODE`.
- `src/mtp/main.cpp`:
  - Uses `wmain(int argc, wchar_t** argv)` + UTF-8 stdout (`SetConsoleOutputCP(CP_UTF8)` / binary UTF-8 output) so Unicode/spaces work cleanly.
  - Initializes COM (`CoInitializeEx(nullptr, COINIT_MULTITHREADED)`), opens `IPortableDeviceManager` / `IPortableDevice` with client info (`WPD_CLIENT_NAME = L"Ounce2NX"`).
  - Implements path resolution from `storage_id` walking children via `IPortableDeviceContent::EnumObjects` matching `WPD_OBJECT_ORIGINAL_FILE_NAME` (falling back to `WPD_OBJECT_NAME`) case-insensitively on FAT32/exFAT Switch SD cards.
  - Implements `storages`, `info`, `list`, `mkdir`, `get` (chunked `IStream::Read` -> `CreateFileW`), `put` (replaces existing object if present, `CreateObjectWithPropertiesAndData` + chunked `IStream::Write` + `Commit`), `rm` (`Delete(PORTABLE_DEVICE_DELETE_NO_RECURSION, ...)`), `rename` (`SetValues` updating `WPD_OBJECT_ORIGINAL_FILE_NAME` and `WPD_OBJECT_NAME`).

- [ ] **Step 4: Implement `WinMtpCard` in `scripts/o2n_card.py` and doctor check in `tools/engine/o2n_engine.py`**

- `scripts/o2n_card.py`:
  - Add `find_mtp_helper()` searching `O2N_MTP`, `<repo>/external/bin/o2n-mtp.exe`, `<sys.executable dir>/../checkout/external/bin/o2n-mtp.exe`, and `shutil.which("o2n-mtp")`.
  - Add `mtp_run(args, check=True)` executing `o2n-mtp.exe` with `CREATE_NO_WINDOW` and UTF-8 decoding.
  - Add `WinMtpCard(Card)` implementing `list`, `exists`, `size`, `get`, `remove`, `mkdirs`, `rename`, `holds`, `send` (with `room()` check and `tmpdir` temp file for partial/readback copies).
  - Add `win_mtp_card(tmpdir)` enumerating `storages` and calling `pick_storage`.
  - In `open_card(via, tmpdir)`: when `via in ("usb", "mtp")` and `os.name == "nt"`, return `win_mtp_card(tmpdir)`.
- `tools/engine/o2n_engine.py`:
  - Update `FIX["usb"]["windows"]` to explain built-in Windows MTP helper (`o2n-mtp.exe`).
  - Update `doctor_checks()` `"usb"` check on Windows to call `o2n_card.find_mtp_helper()`.

- [ ] **Step 5: Build `o2n-mtp.exe` with MSVC and run tests**

Run:
1. Build `src/mtp` via MSVC `vcvars64.bat` + CMake + Ninja into `build/mtp/` and copy to `external/bin/o2n-mtp.exe`.
2. Run `external/bin/o2n-mtp.exe storages` -> verify exit code 0.
3. Run `python -m unittest tests/test_win_mtp.py -v` -> Expected: PASS.

- [ ] **Step 6: Commit**

```bash
git add src/mtp/CMakeLists.txt src/mtp/main.cpp scripts/o2n_card.py tools/engine/o2n_engine.py tests/test_win_mtp.py
git commit -m "feat(windows): add native WPD USB MTP helper (o2n-mtp) and WinMtpCard"
```

---

### Task 3: Desktop GUI Windows portable mode, icon resource, and USB tab (`src/gui/`)

**Files:**
- Create: `scripts/make-win-icon.py`
- Create: `src/gui/ounce2nx.rc`
- Modify: `src/gui/CMakeLists.txt:40-130`
- Modify: `src/gui/engine.hpp:40-75`
- Modify: `src/gui/engine.cpp:255-290,445-605`
- Modify: `src/gui/main.cpp:25-42`
- Modify: `src/gui/console_tab.cpp:24-39`

**Interfaces:**
- Produces:
  - `scripts/make-win-icon.py <input.png> <output.ico>` (pure stdlib PNG-in-ICO writer)
  - `o2n::gui::isPortable() -> bool`
  - `Ounce2NX.exe` on Windows with embedded icon + version info + portable `data/` mode

- [ ] **Step 1: Create `scripts/make-win-icon.py` and `src/gui/ounce2nx.rc`**

- `scripts/make-win-icon.py`: reads PNG dimensions from IHDR (256x256 or <=256x256) and writes a valid Windows `.ico` header + single PNG-compressed icon directory entry (standard Vista+ ICO format, zero third-party deps).
- `src/gui/ounce2nx.rc`: embeds `IDI_APPICON ICON "ounce2nx.ico"` and `VS_VERSION_INFO` using `O2N_UI_VERSION`.

- [ ] **Step 2: Update `src/gui/CMakeLists.txt` for Windows executable name, icon resource, and static CRT**

- On `WIN32`:
  - Generate `${CMAKE_BINARY_DIR}/ounce2nx.ico` via `Python3_EXECUTABLE` + `scripts/make-win-icon.py` from `src/settings/res/img/o2n_icon.png`.
  - Add `ounce2nx.rc` to `ounce2nx-gui` sources with include dir `${CMAKE_BINARY_DIR}` so RC finds `ounce2nx.ico`.
  - Set `set_target_properties(ounce2nx-gui PROPERTIES OUTPUT_NAME "Ounce2NX")` on `WIN32` (producing `Ounce2NX.exe`, while Linux keeps `ounce2nx-gui`).
  - Set `CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"` on `MSVC` (applied before `add_subdirectory(borealis)` so borealis/SDL2/app all link `/MT` consistently with zero `VCRUNTIME140.dll` / `MSVCP140.dll` dependency; verify with PE import check).

- [ ] **Step 3: Implement portable mode, bundled Python/checkout discovery, relocation recovery, and Windows USB tab**

- `src/gui/engine.hpp` & `src/gui/engine.cpp`:
  - `bool isPortable()`: true if `O2N_DATA_DIR` is non-empty or `fs::is_regular_file(u8(appDir()) / "portable.txt", ec)`.
  - `dataDir()`: if `O2N_DATA_DIR` is non-empty return it; else if `isPortable()` return `str(u8(appDir()) / "data")`; else existing OS-specific path.
  - `settingsFile()`: if `isPortable()` return `str(u8(dataDir()) / "desktop.ini")`; else existing OS-specific path.
  - `pythonCommand()`: if `g_settings.python` is set and exists (or is a command name without separators), use it; else on `_WIN32`, if `fs::is_regular_file(u8(appDir()) / "python" / "python.exe", ec)`, return `{str(u8(appDir()) / "python" / "python.exe")}`, else `{"py", "-3"}`.
  - `findRepo()`: if `isPortable()` and `!enginePath(str(u8(appDir()) / "checkout")).empty()`, return `str(u8(appDir()) / "checkout")` immediately; otherwise walk up from `appDir()` and `current_path()` as before.
  - `run()`: in portable mode, when `g_settings.work` is empty set `O2N_WORK = dataDir()/work`; when `g_settings.output` is empty set `O2N_OUTPUT = dataDir()/output`; create `dataDir()/tmp` and pass `TEMP` and `TMP` pointing there so engine and MTP temp files never touch `C:`.
- `src/gui/main.cpp`:
  - After `loadSettings()`, if `isPortable()` and `g_settings.python` is an absolute path that no longer exists (folder relocated), clear `g_settings.python` so `pythonCommand()` picks up `<appDir>/python/python.exe`; if `enginePath(settings().repo).empty()`, `findRepo()` already runs and saves the new relocated checkout path.
- `src/gui/console_tab.cpp`:
  - Change `#ifdef __linux__` at line 29 to `#if defined(__linux__) || defined(_WIN32)`, with `#ifdef _WIN32` description `"Start a USB file transfer app (MTP, e.g. DBI or Haze) on the console and plug the cable in."`.

- [ ] **Step 4: Build `Ounce2NX.exe` with MSVC and verify PE imports and icon**

Run:
1. Fetch `borealis` (+ SDL2 submodule), `portable-file-dialogs`, `IBM Plex` fonts into `external/`.
2. Configure and build `src/gui` via MSVC `vcvars64.bat` + CMake + Ninja into `build/gui/`.
3. Verify `build/gui/Ounce2NX.exe` exists, has embedded icon resource, and imports ONLY standard Windows system DLLs.

- [ ] **Step 5: Commit**

```bash
git add scripts/make-win-icon.py src/gui/ounce2nx.rc src/gui/CMakeLists.txt src/gui/engine.hpp src/gui/engine.cpp src/gui/main.cpp src/gui/console_tab.cpp
git commit -m "feat(gui): add Windows icon, portable mode, relocation recovery, and USB tab"
```

---

### Task 4: Toolkit PE validation, GPL-2.0 source zip update, and Windows license collection

**Files:**
- Modify: `scripts/build-toolkit.py:60-75,180-285,300-409`
- Modify: `scripts/collect-licenses.py:1-285,325-400`
- Create: `tests/test_windows_packaging.py`

**Interfaces:**
- Produces:
  - `build_toolkit.pe_imports(path: str) -> list[str]`
  - `build_toolkit.check_win_libs(files: list[tuple[str, str]]) -> None`
  - `collect-licenses.py gui winbundle --out <dir>` target

- [ ] **Step 1: Write failing tests in `tests/test_windows_packaging.py`**

```python
import importlib.util
import os
import sys
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

def load_script(name, filename):
    spec = importlib.util.spec_from_file_location(name, os.path.join(ROOT, "scripts", filename))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod

bt = load_script("build_toolkit", "build-toolkit.py")
cl = load_script("collect_licenses", "collect-licenses.py")


class TestWindowsPackaging(unittest.TestCase):
    def test_pe_imports_reads_real_windows_exe(self):
        if os.name == "nt":
            imps = bt.pe_imports(sys.executable)
            lower = {i.lower() for i in imps}
            self.assertIn("kernel32.dll", lower)

    def test_check_win_libs_rejects_msys_and_unbundled_dll(self):
        with mock.patch.object(bt, "pe_imports", return_value=["KERNEL32.dll", "msys-2.0.dll"]):
            with self.assertRaises(SystemExit) as ctx:
                bt.check_win_libs([("external/bin/o2n-uam.exe", __file__)])
            self.assertIn("msys-2.0.dll", str(ctx.exception))

    def test_check_win_libs_allows_system_and_beside_dlls(self):
        with mock.patch.object(bt, "pe_imports", return_value=["KERNEL32.dll", "api-ms-win-crt-runtime-l1-1-0.dll"]):
            bt.check_win_libs([("external/bin/o2n-uam.exe", __file__)])

    def test_collect_licenses_has_winbundle_and_windows_dotnet_dlls(self):
        self.assertIn("winbundle", cl.BUILDS)
        for dll in ("coreclr.dll", "clrjit.dll", "hostfxr.dll", "api-ms-win-core-heap-l1-1-0.dll", "ucrtbase.dll"):
            self.assertRegex(dll, cl.XLATE_DOTNET)
```

- [ ] **Step 2: Run tests to verify they fail**

Run: `python -m unittest tests/test_windows_packaging.py -v`
Expected: FAIL (`AttributeError` for `pe_imports`, `check_win_libs`, `"winbundle"` not in `BUILDS`).

- [ ] **Step 3: Update `scripts/build-toolkit.py` and `scripts/collect-licenses.py`**

- `scripts/build-toolkit.py`:
  - Add pure-Python `pe_imports(path)` parsing PE32/PE32+ import directory (returning `[]` for non-MZ/non-PE files).
  - Add `WIN_SYSTEM_DLLS` allowlist regex (case-insensitive: `kernel32`, `kernelbase`, `ntdll`, `user32`, `gdi32`, `shell32`, `ole32`, `oleaut32`, `advapi32`, `ws2_32`, `bcrypt`, `crypt32`, `comdlg32`, `comctl32`, `shlwapi`, `version`, `winmm`, `imm32`, `setupapi`, `opengl32`, `uxtheme`, `dwmapi`, `rpcrt4`, `secur32`, `iphlpapi`, `netapi32`, `userenv`, `powrprof`, `cfgmgr32`, `propsys`, `msvcrt`, `ucrtbase`, `api-ms-win-*`, `ext-ms-win-*`).
  - Add `check_win_libs(files)`: for each `.exe`/`.dll`, allow only `WIN_SYSTEM_DLLS` or DLLs residing in the same directory; fail with clear list otherwise. Run automatically when `osn == "windows"` and not `--allow-libs`, and in `--check` mode on Windows.
  - In `collect()`: on `os.name == "nt"`, include `external/bin/o2n-mtp.exe`.
  - In `hacbrewpack_source()`: also include `scripts/build-windows.py` (if present) alongside `build-hacbrewpack.sh` with the same deterministic commit timestamp, and mention it in `HBP_SOURCE_README`.
- `scripts/collect-licenses.py`:
  - Add `"winbundle"` to `BUILDS`.
  - Tag `Ounce2NX`, `SDL2`, `HIDAPI`, `SDL2-libm`, `yuv2rgb`, `SDL2-qsort`, `dlmalloc`, `Python`, `pip`, `lz4`, `backports.zstd` for `"winbundle"` (excluding `Wayland`, `AppImage`, `libfuse`, `squashfuse`, `musl`, and excluding Linux-only Python libs `libedit`/`libuuid`/`ncurses` on `winbundle` while keeping `bzip2`, `expat`, `libffi`, `liblzma`, `mpdecimal`, `openssl-3`, `sqlite`, `zlib`, `zlib-ng`).
  - Update `XLATE_DOTNET` regex to also match `api-ms-win-`, `ucrtbase\.`, `vcruntime`, `msvcp`, `clretwrc\.`.
  - Include `o2n-mtp` (Ounce2NX, MIT) note in `tools`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `python -m unittest tests/test_windows_packaging.py -v`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add scripts/build-toolkit.py scripts/collect-licenses.py tests/test_windows_packaging.py
git commit -m "feat(packaging): add Windows PE import checks, winbundle licenses, and MTP toolkit entry"
```

---

### Task 5: Unified Windows build orchestrator (`scripts/build-windows.py`) and isolated verifier (`scripts/test-win-bundle.py`)

**Files:**
- Create: `scripts/build-windows.py`
- Create: `scripts/test-win-bundle.py`

**Interfaces:**
- Produces:
  - `python scripts/build-windows.py [--all] [--uam] [--hacbrewpack] [--switch-tools] [--mtp] [--xlate] [--switch-runtime] [--gui] [--toolkit] [--bundle] [--skip-switch-runtime] [--force]`
  - `python scripts/test-win-bundle.py <dist/Ounce2NX-windows-x86_64.zip>`
  - Outputs:
    - `dist/ounce2nx-toolkit-windows-x86_64.zip`
    - `dist/hacbrewpack-source-<commit>.zip`
    - `dist/Ounce2NX-windows-x86_64/` (ready-to-run portable folder with `Ounce2NX.exe`)
    - `dist/Ounce2NX-windows-x86_64.zip`
    - `dist/SHA256SUMS`

- [ ] **Step 1: Implement `scripts/build-windows.py` with strict repo-local temp/cache isolation**

Pinned downloads (all verified by SHA-256 / SHA-512, cached under `.tools/cache/`):
- `w64devkit-x64-2.12.0.7z.exe` (SHA-256 `1d4842404cc394b15e49978707e8995c8ba29da366bcd2c34561381ddd556d5e`) -> `.tools/w64devkit/`
- `win_flex_bison-2.5.26.zip` (SHA-256 `d6b348e63ef2a1101298ace92f70db4ce917af9ac85afd4e822bea9aa7f9e18a`) -> `.tools/winflexbison/` (create `bison.exe`/`flex.exe` copies alongside `win_bison.exe`/`win_flex.exe` so Meson `find_program('bison'/'flex')` finds them!)
- `dotnet-sdk-10.0.404-win-x64.zip` (SHA-512 `330ddd2665b43cd2e428216a0d8ea1ac7bb19b5434fdc530e62010dc3b52823a620bf95489d628e1ed6f5122401793ee4887cca4a019122361a1231497f632ee`) -> `.tools/dotnet/` (only downloaded if system `dotnet` lacks 10.x)
- `cpython-3.12.16+20261026-x86_64-pc-windows-msvc-install_only.tar.gz` (SHA-256 `590dfcbe3a34c07301e6332e13e2188b98655cd072b08afa45a7998dc4c22bc5`) -> `.tools/cache/`
- `switchbrew/switch-tools` commit `22756068dd0ed6ff9734c59cb4f99ebd3f62555b` (used only when `DEVKITPRO/tools/bin/{npdmtool,nacptool}.exe` are absent, e.g. on CI `windows-latest`)

Key behaviors:
- Sets `TEMP`, `TMP`, `TMPDIR`, `PIP_CACHE_DIR`, `NUGET_PACKAGES`, `DOTNET_CLI_HOME`, `DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1`, `DOTNET_CLI_TELEMETRY_OPTOUT=1`, `XDG_CACHE_HOME` inside `<repo>/.tmp/` and `<repo>/.tools/`.
- Discovers Visual Studio `vcvars64.bat` via `vswhere.exe` or standard paths (including `D:\Visual Studio\...` and `C:\Program Files\Microsoft Visual Studio\...`) and captures its environment once via `cmd /c "...vcvars64.bat" && set`.
- Builds:
  - `o2n-uam.exe` (Meson + Ninja + `w64devkit` GCC with `-static -static-libgcc -static-libstdc++`, Python build-venv with `mako` + `setuptools` + `meson`).
  - `hacbrewpack.exe` (`w64devkit` GCC + `make`, Mbed TLS 2.16.12 patched per `build-hacbrewpack.sh`, verified with `nm` for `mbedtls_platform_zeroize` and no `mbedtls_gf128mul_x_ble`, `-static`).
  - `npdmtool.exe`, `nacptool.exe` (from `DEVKITPRO/tools/bin` when present, else compiled statically from pinned `switch-tools` with `w64devkit`).
  - `o2n-mtp.exe` (MSVC + CMake + Ninja from `src/mtp/`).
  - `o2n_xlate.exe` (`dotnet publish -r win-x64 --self-contained true -p:InvariantGlobalization=true`, copies .NET `LICENSE.txt`/`ThirdPartyNotices.txt`, runs `selftest`).
  - `build/o2n-game.nso` + `build/Ounce2NX.nro` (via `C:\devkitPro\msys2\usr\bin\bash.exe` with `DEVKITPRO=/opt/devkitpro` / Windows devkitPro + `TMPDIR` inside `.tmp/`, verifying `o2n-game.elf` was built with patched `o2n-uam.exe` and `collect-licenses.py --check-runtime-map` passes).
  - `build/gui/Ounce2NX.exe` (MSVC + CMake + Ninja from `src/gui/` with borealis SDL2 submodule).
  - `dist/ounce2nx-toolkit-windows-x86_64.zip` via `scripts/build-toolkit.py --out dist`.
  - `dist/Ounce2NX-windows-x86_64/` and `dist/Ounce2NX-windows-x86_64.zip`:
    - `Ounce2NX.exe`, `resources/` (with `collect-licenses.py gui winbundle`), `engine/o2n_fetch.py`, `portable.txt`
    - `python/` (embedded Python 3.12.16 + `lz4==4.4.5` + `backports.zstd==1.8.1`, stripped of `_tkinter`, `tcl*`, `tk*`, `tkinter`, `idlelib`, `turtledemo`, `turtle.py`, `__pycache__`)
    - `checkout/` (clean `git archive` of HEAD + Windows toolkit unpacked into it, no `.o2n-source.json`)
    - `source/hacbrewpack-source-<commit>.zip`
    - Updates `dist/SHA256SUMS`.

- [ ] **Step 2: Implement `scripts/test-win-bundle.py`**

Mirrors `scripts/test-appimage.sh` cleanly for Windows:
- Unpacks `Ounce2NX-windows-x86_64.zip` into a temp folder inside `<repo>/.tmp/` (never `C:`).
- Verifies all required files, licenses (`README.txt`, `Ounce2NX.txt`, `borealis-NOTICE.txt`, `SDL2.txt`, `python/LICENSE.cpython.txt`, `python/LICENSE.openssl-3.txt`, `lz4-library.txt`, toolkit `build/licenses/*`), `portable.txt`, and `source/hacbrewpack-source-*.zip`.
- Verifies bundled `python/` has no `_tkinter`/`tcl`/`tk` files.
- Runs `build-toolkit.py --check` (PE import check) on `Ounce2NX.exe`, `checkout/external/bin/*.exe`, `checkout/external/xlate/o2n_xlate.exe` and all DLLs.
- Strips `PATH` to only `C:\Windows\System32;C:\Windows` (no Python, no .NET, no devkitPro, no MinGW) and points `APPDATA`/`LOCALAPPDATA`/`TEMP`/`TMP` to an isolated canary folder in `.tmp/`:
  - Runs `python/python.exe -I -X utf8 checkout/tools/engine/o2n_engine.py --repo checkout doctor` -> asserts `python`, `runtime`, `settings_app`, `hacbrewpack`, `switch_tools`, `shader_tools`, `shader_python`, `usb` are all `ok`, and `dotnet` is `ok` with detail `bundled`.
  - Verifies `lz4.block` and `backports.zstd` import in bundled Python.
  - Runs `checkout/external/xlate/o2n_xlate.exe selftest`.
  - Runs `checkout/external/bin/o2n-uam.exe -s comp -o <tmp>/t.dksh <tmp>/t.comp` and verifies non-empty `.dksh`.
  - Runs `checkout/external/bin/o2n-mtp.exe storages` and verifies exit code 0.
  - Runs `Ounce2NX.exe` with `O2N_UI_SCRIPT` (a 1-line `quit` script, verifying GUI starts, loads fonts/resources, creates `data/desktop.ini` inside portable folder, writes NOTHING to canary `%APPDATA%`/`%LOCALAPPDATA%`, and exits 0!).
  - Moves the unpacked portable folder to a renamed path (with spaces + `!`), runs `Ounce2NX.exe` with `O2N_UI_SCRIPT` again, and verifies `data/desktop.ini` automatically updates `repo = ...` to the new relocated `checkout` path!

- [ ] **Step 3: Run full local Windows build and verify end-to-end**

Run:
1. Record `C:` free space before build.
2. `python scripts/build-windows.py --all`
3. `python scripts/test-win-bundle.py dist/Ounce2NX-windows-x86_64.zip`
4. Verify `C:` free space has not dropped!

- [ ] **Step 4: Commit**

```bash
git add scripts/build-windows.py scripts/test-win-bundle.py
git commit -m "feat(windows): add repo-local build orchestrator and portable bundle verifier"
```

---

### Task 6: GitHub Actions Windows CI, documentation, public-tree check, and push to `BanhMi93P/Ounce2NX`

**Files:**
- Modify: `.github/workflows/release.yml`
- Modify: `README.md`
- Modify: `docs/gui.md`
- Modify: `docs/building.md`

**Interfaces:**
- Produces:
  - `.github/workflows/release.yml` `windows` job (`runs-on: windows-latest`, `needs: switch`) uploading `toolkit-windows-x86_64` and `winbundle-windows-x86_64`, merged into the `release` draft job + `SHA256SUMS`.

- [ ] **Step 1: Update `.github/workflows/release.yml`**

- Add `windows` job:
  - `needs: switch`, `runs-on: windows-latest`, `timeout-minutes: 60`
  - `actions/checkout@v4`, `actions/setup-dotnet@v4` (`10.0.x`), `actions/setup-python@v5` (`3.12`)
  - Download `switch` artifact (`build/o2n-game.nso`, `build/Ounce2NX.nro`)
  - Run `python scripts/build-windows.py --all --skip-switch-runtime`
  - Run `python scripts/test-win-bundle.py dist/Ounce2NX-windows-x86_64.zip`
  - Upload `toolkit-windows-x86_64` (`dist/ounce2nx-toolkit-windows-x86_64.zip`, `dist/hacbrewpack-source-*.zip`) and `winbundle-windows-x86_64` (`dist/Ounce2NX-windows-x86_64.zip`).
- Update `release` job:
  - `needs: [linux, appimage, windows]`
  - Download `winbundle-windows-x86_64`, copy `*.zip` (deduplicating identical `hacbrewpack-source-*.zip` by verifying SHA-256 match if present from both OSes), compute `sha256sum *.zip *.AppImage > SHA256SUMS`, update release notes to mention both Linux AppImage and Windows portable zip.

- [ ] **Step 2: Update `README.md`, `docs/gui.md`, and `docs/building.md`**

- Document native Windows portable zip (`Ounce2NX-windows-x86_64.zip` -> unzip and run `Ounce2NX.exe`, native USB MTP + FTP + SD card, portable mode via `portable.txt`) alongside Linux AppImage (keeping WSL2 note as secondary fallback).
- Document building on Windows with `python scripts/build-windows.py --all` in `docs/building.md`.

- [ ] **Step 3: Run full verification suite before pushing**

Run:
1. `python -m unittest discover -s tests -v` -> all unit tests PASS.
2. `python scripts/test-win-bundle.py dist/Ounce2NX-windows-x86_64.zip` -> PASS.
3. Run `scripts/check-public-tree.sh` (with `TMPDIR` inside `.tmp/`) -> `public-tree: clean`.
4. Inspect `git status` and `git log --stat` to confirm zero secrets, zero tokens, zero local paths, zero build artifacts tracked.

- [ ] **Step 4: Commit and push to `BanhMi93P/Ounce2NX`**

```bash
git add .github/workflows/release.yml README.md docs/gui.md docs/building.md
git commit -m "ci,docs: add Windows release workflow and native Windows documentation"
```
Push to `https://github.com/BanhMi93P/Ounce2NX` (`main`) using transient in-memory auth header (never storing the token in `.git/config` or any file).
