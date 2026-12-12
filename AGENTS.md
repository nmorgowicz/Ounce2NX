# Working on Ounce2NX

Notes for people and coding agents changing this repository.

## Layout

| Path | What |
|---|---|
| `src/runtime`, `src/common`, `app/` | The console side: runtime, game title, settings app (devkitPro) |
| `src/gui` | The desktop app (borealis, C++), Linux and Windows |
| `tools/engine/o2n_engine.py` | The desktop app's back end: every step it runs |
| `tools/shaders` | Shader extract, translate (C#, `xlate/`), compile (uam), pack |
| `tools/host` | PC tools: shader pack, movies, MTP/WPD copy |
| `scripts/` | Build, pack and check scripts; `.sh` and `.cmd` pairs |
| `games/<folder>` | Game profiles (`docs/profile.md`) |
| `tests/` | Python `unittest` tests of the host tools |
| `docs/` | User docs; `docs/new-game.md` for adding a game |

Each `src/*` folder has a README with its rules. Read it before changing
code there.

## Windows and Linux parity

Every host feature works on both. When changing one side, change the other
in the same commit.

- A script users run gets a `.sh` and a `.cmd`. Windows users have no Git
  Bash: a `.cmd` calls Python or native tools, never bash.
- Windows builds go through `scripts/build-windows.py`
  (`scripts\bootstrap.cmd` runs `--all`, `scripts\build-gui.cmd` the GUI).
  Linux builds through `make` and `scripts/build*.sh`.
- Platform checks live in small helpers (`is_nt` arguments,
  `popen_kwargs()`, `shader_uam()` in the engine and `o2n_shbuild.py`), not
  scattered `sys.platform` tests. Use them, and give them an `is_nt`
  parameter so tests cover both sides on either OS.
- Executables are named with `.exe` on Windows (`o2n-uam.exe`); find them
  through those helpers, never by a hard-coded name.
- The portable Windows build keeps its data under `build/gui/data`
  (`portable.txt` beside the exe). Do not write to LocalAppData or the
  registry.
- Copying to the console is MTP on Linux and Windows Portable Devices on
  Windows (`tools/host`, `tests/test_win_mtp.py`).
- `release.yml` has a Linux and a Windows job; a new tool or file in the
  bundle goes into both.
- Line endings are LF everywhere (`.gitattributes`, `.editorconfig`),
  `.cmd` files included.

## Checks

Run what covers your change, not everything:

```bash
python -m unittest discover -s tests          # host tools, both platforms
make check-cave                               # asm/*.s matches patches/*.ini
make check-public                             # also the pre-commit hook
```

On Windows: `.venv\Scripts\python.exe -m unittest discover -s tests`,
`scripts\check-cave.cmd`, and `scripts\build-gui.cmd` to compile the
desktop app.

- Enable the hook once: `git config core.hooksPath .githooks`.
- Shader builds and GUI builds are long and use every core. Do not run
  them at idle priority on a busy machine: they starve and look hung.
- Do not benchmark while other heavy work runs; the numbers mean nothing.

## Rules that are easy to break

- **No game data in the tree.** Profiles hold names, IDs, offsets, patch
  words, shader keys and short comments only: never code, art, icons, logs
  or dumps. `local.ini` (your paths) is git-ignored.
- **No per-game values in `src/runtime`**: no title IDs or fixed
  addresses. Per-game behaviour goes in the profile.
- **Game threads** (`GAME_THREAD_OBJS` in `app/Makefile`) use no newlib,
  no libnx thread state, no blocking locks and no floating point.
- **Unimplemented operations** in the runtime return a typed error and log
  once; they never hang silently.
- **Shader pack outputs must stay byte-identical** for the same inputs.
  A speed change to the shader build is checked by comparing packs.
- **Icons** are 256x256 baseline JPEGs, 8-bit YCbCr, no metadata
  (`scripts/pack-game.py` `icon_problem`, `src/gui/icon.cpp`). Keep the
  two checks the same.

## Decompiling with Ghidra

`tools/ghidra/decomp.sh <module> <off>[,<off>...]` prints C for the functions
containing module offsets (the same offsets as in a crash report, `main+…`,
`sdk+…`). Prefix an offset with `@` to (re)create a function at exactly that
address; code reached only through vtables has none. The modules live on the
LXC: `main` in `/srv/games/fe/ghidra/` (Ghidra project `fe`), `sdk` and
`runtime` in `/srv/games/fe/ghidra-sdk/` (project `sdk`), because the `fe`
project stays locked while `main` is analysed. Modules load at base 0x100000
like the console. The first run of a module analyses it (AArch64, minutes for
`main`); later runs are seconds. `Decompile.java` is nxnative's (MIT, notice
kept): it clears the non-returning flags Ghidra puts on `nn::os` imports,
which cut functions short. Ghidra 12.2 needs JDK 25 (`/usr/lib/jvm/java-25-
openjdk-amd64`); `GHIDRA_MAXMEM` sets the heap (8G default, `main` needs 12G,
set in `/opt/ghidra/support/analyzeHeadless` `MAXMEM_DEFAULT`).

```bash
ssh ounce2nx-dev '/srv/games/fe/ghidra-sdk/decomp.sh sdk 0x22cf34,0x22f7a0'
```

`main.elf` and `sdk.elf` are the decompressed NSOs of
`/srv/games/fe/dump/updates/131072/exefs/` (ZBIC/LZ4 segments placed at their
memory offsets, wrapped in a minimal ELF header); rebuild them with
`scripts/o2n_zbic.py` the way `INVESTIGATION.md` describes. `runtime.elf` is a
copy of a `/srv/games/fe/runtime-symbols/<build-id>.elf`; its offsets are
already absolute, so pass base 0 by editing the call.

## Writing
- User-facing text (docs, GUI strings, messages, changelog) is plain,
  natural English, short sentences, no em or en dashes.
- User-visible changes get a line in `CHANGELOG.md` under "Unreleased".
- Messages name the file, key or step that failed and what to do next.
