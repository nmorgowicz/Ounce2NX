# Game profiles

A game profile holds everything specific to one game: its name, title ID,
the update it is made for, and its patches and settings rows. Each is a
folder in `games/`:

```
games/<folder>/
├─ profile.ini        name, title ID, version, memory, settings defaults
├─ patches/*.ini      patches and option sets, read in name order
├─ asm/*.s            cave code, turned into patches/*.ini (optional)
├─ custom_shaders/    replacement shaders (optional)
├─ local.ini          your paths (git-ignored)
└─ copied.json        what the desktop app copied (git-ignored)
```

The files read as one: `profile.ini`, then `patches/*.ini` in name order,
then `local.ini`. A key in the wrong file stops the tools with the file and
line.

## A new profile

The desktop app's **New game…** makes one from a dump. By hand:

```bash
python3 -I scripts/pack-game.py new <dump>/updates/<version>/exefs "<Name>" <folder>
```

This writes `profile.ini` with a new title ID and `local.ini` with the dump
path. A new profile has no patches: whether the game runs is up to the
runtime.

## local.ini

Your own paths, never committed. Copy `games/local.ini.template` to
`games/<folder>/local.ini` and fill in what you need:

| Key | Meaning |
|---|---|
| `exefs` | the dump's `exefs` folder; the `romfs` folder beside it is used too |
| `icon` | the home-screen icon: a 256x256 baseline JPEG, at most 128 KiB |
| `shader_pack` | the game's shader pack |
| `movie_pack` | the game's movie pack |
| `handheld_clocks` | `retail` (default), `memory_1600` or `system` |
| `cpu_boost` | `on` pins the CPU at 1785 MHz in handheld mode; `off` (default) |
| `audio_dump` | seconds of the CPU audio renderer's output to dump (`0`, the default) |
| `movie_size`, `movie_fps` | what the desktop app re-encodes movies to |

The dump must be the update the profile is made for. Its modules are
compared with the profile's `module_id` lines, and another update is
refused.

## Title keys

These go into the title (NSP). After a change, build and install it again.

| Key | Meaning |
|---|---|
| `name` | the home-screen name |
| `folder` | the game's folder on the SD card (letters, digits, `._-`) |
| `title_id` | the title's ID, `0100xxxxxxxxx000`. Keep it: save data follows it |
| `version` | the update the patches are made for (`0` for the base game) |
| `module_id` | `<module> <build ID>`: the code the patches are made for |
| `author`, `display_version` | shown in the title's details |
| `save_size`, `save_journal_size` | save data sizes in bytes |

## Movie packs

A game whose movies cannot play on the Switch 1 as shipped, for example
AV1 movies, needs them re-encoded into a pack. Set this in `profile.ini`:

| Key | Meaning |
|---|---|
| `movie_pack_required` | `yes`: the game needs a movie pack; `no` (the default): the pack is optional |

With `yes`, the desktop app runs the movie step as part of building the
title when no pack is chosen, or when the chosen pack was made with other
`movie_size` or `movie_fps` choices (the `.json` beside the pack records
them). A build or copy of the game without a current pack is refused: its
movies cannot play on the Switch 1 without one. The size and frame rate
choices stay in `local.ini`.

## Game keys

Everything else goes to the console in `game.ini` (`sdftp.py push-ini`, no
new title needed):

- memory: `memory = lazy | real`, `lazy_heap_mib`, `lazy_chunk_kib`, and
  `memory_compress = on | off` (off by default, with `memory = lazy` only):
  when memory runs short, the runtime also compresses cold non-zero 64 KiB
  chunks of the memory the game maps itself (not touched for 8 passes or
  more, and two scans of its bytes at least 8 s apart read the same hash,
  oldest first, only if they compress to half their bytes or better) and
  gives them back; a touch of that memory, an SVC argument naming it or a
  pool made over it restores it first, with the game's other threads
  paused until its bytes are whole. The compressed store takes at most
  48 MiB of the runtime's heap, counted against the gain; the reclaim log
  lines report what it held, the ratio and the restores;
- settings defaults: `render`, `dynamic_floor`, `texture_size` and the
  like, as in `config/settings.ini.example`;
- patches, options, scene sizes, shader swaps and GPU switches, including
  diagnostic `sync_trace = on | off` (off by default; adds bounded wait/fence
  generation details to stall reports).
- `audio_dump = <seconds>` (diagnostic, off by default; 0 to 3600, and only
  with `audio_renderer = cpu`): the CPU renderer writes the first N seconds
  of its final 48 kHz stereo PCM16 output to the game's `logs/audio.raw`,
  and the log gets the peak and RMS of every second of it, before and after
  the int16 conversion, for listening to the output offline;
- `target_snapshot = <shader key> [sticks | after <present>]` (diagnostic,
  off by default; up to 4 lines with different keys): once armed, just
  before the next draw using that shader, GPU copies of every render target
  (color and depth) drawn earlier in that frame and of the draw's uniform
  buffers, and just after it, copies of its color targets, written to
  `logs/target-snapshot-<key>.bin` once the GPU has finished them
  (`scripts/drawdump.py tsnap` reads it). Each key is taken once. It is
  armed at start, from the game's present `after` on, or with `sticks`
  once both sticks are pressed in on a controller. At most 32 surfaces and
  128 MiB per snapshot, 256 MiB for all in flight; the log lists what was
  taken and what was skipped.
- `debug_attachment = <fragment shader key> [count <draws>]` (diagnostic,
  off by default): add a colour 1 RGBA16F attachment matching colour 0's
  size for matching draws, or only the first specified number. Use with
  `target_snapshot` for the same key to capture it. If colour 1 is already
  bound, it is left unchanged.
- `texture_log = <id> ...` (diagnostic, off by default; decimal texture
  descriptor ids as in a texture handle's low 20 bits, up to 16 over all
  lines): log every registration of those ids with the texture it names
  (format, size, layers, levels, pool) and the descriptor written. Cube
  map textures, their registrations and their first writes are always
  logged, a bounded number of lines.
- `thread_slice = on | off` (off by default): give game threads sharing a
  core at the same priority opportunities to run when one holds the core
  without yielding, as a game made for more than three cores can.
- `cpu_boost = on | off` (off by default): pin the CPU at 1785 MHz in handheld
  mode with a clkrst session, over the apm performance configuration and a
  clock tool such as sys-clk. For games whose frame rate is bound by the CPU
  clock and whose boost the game turns off after loading. Handheld only;
  docked mode keeps the system's clocks.

The profiles in `games/` show them in use, each with a comment.

## Patches

A patch replaces one 32-bit word in the game's code or read-only data. The
old word is checked first; a mismatch stops the boot with the reason.

```
patch = <module>+0x<offset> 0x<old word> 0x<new word> [note]
```

`<module>` is `main`, `rtld`, `sdk`, `subsdk0` to `subsdk9`, or `nro<n>` for
a module the game loads later. Code that does not fit in place goes into the
code cave, module `cave`:

```
patch = main+0x<offset> 0x<old word> b:cave+0x<offset> [note]
patch = cave+0x<offset> 0x0 0x<new word> [note]
```

Longer cave code is written as `asm/<name>.s` and turned into
`patches/<name>.ini` with `scripts/o2n_cave.py`. `make check-cave` checks
that the two match.

```bash
python3 -I scripts/o2n_cave.py games/<folder>/asm/<name>.s
```

## Options

An option is a row in the settings app that turns patches on or off:

```
option = <name> <on|off> <Label>
patch = @<name> main+0x<offset> 0x<old word> 0x<new word> [note]
```

A name `<group>:<value>` makes the option one choice of a row, and a label
`<Row>: <Choice>` names both. At most one choice of a group is on:

```
option = shadow:full off Shadow map: 2048 (the game's)
option = shadow:half off Shadow map: 1024
option = shadow:off on Shadow map: Off
```

A choice can also turn on the runtime's FXAA. A game that anti-aliases
with DLSS gets none on the Switch 1, because the runtime's DLSS stand-in
reads no motion vectors. With this line the stand-in runs FXAA on the scene
before it upscales it, while that choice is on:

```
option = aa:fxaa on Anti-aliasing: Forced FXAA
option = aa:off off Anti-aliasing: Off
scene_fxaa = @aa:fxaa on
```

If the game also has an anti-aliasing pass of its own, patch it off in the
same choice, so the two don't both run.

## Several updates

A profile can cover more than one update of a game. Each update gets a
folder `versions/<version>/` with its own `version.ini` (its `module_id`
lines) and `patches/`; `profile.ini` then has no `version` and no
`module_id`. The update in use is the one of the chosen dump.

## What a profile may hold

Names, title IDs, offsets, patch words, shader keys, option labels and short
comments. Never the game's code or data, its icon or other art, or logs.
`make check-public` refuses images under `games/`, a committed `local.ini`
and local paths.
