# Adding a game

What a Switch 2 game needs before it can run on the Switch 1, and the order
to check it in. The details live in the files linked from each step; this
page only collects them.

A new profile has no patches. Whether the game boots at all is up to the
runtime, and whether it stays up is mostly up to memory.

## 1. Can its shaders be found?

Run the extractor on the dump and read `summary.txt` in its output:

```bash
python3 tools/shaders/o2n_shextract.py <dump>/exefs <dump>/romfs <out dir>
```

Run it with `-j 2` when the PC is busy: it scans the whole RomFS (Fire
Emblem: Fortune's Weave, 27 GiB: about 13 minutes on two cores).

Games built with SDK 22 compress their code with ZBIC (NSO flag `0x80`).
The extractor and `sdftp.py` read it (`scripts/o2n_zbic.py`); the code goes
to the console uncompressed, since its loader only knows LZ4.

The extractor reads only the containers listed in its docstring
([`o2n_shextract.py`](../tools/shaders/o2n_shextract.py)):

- GLSLC outputs and BNSH files, in ExeFS `main`, in RomFS files (also inside
  zstd and SARC), and in modules loaded with `nn::ro`;
- Koei Tecmo RDB/`.fdata` (PDRK, IDRK, G2S), their chunked zlib, LINKDATA;
- Shin'en `SHN!` files (Fast Fusion);
- Camelot CRA/NARC archives (Mario Tennis). Their file table is in the
  game's NRO: pull the modules from the console first
  (`scripts/sdftp.py pull-modules`).

Few shaders found, or many files skipped, means the game packs its shaders
in a container of its own. It needs a new reader in the extractor before
anything else.

Only NVN2 shaders (version `0xC9`) of the vertex, hull, domain, geometry,
pixel and compute stages are taken. Task, mesh and ray tracing shaders are
dropped: the Switch 1 GPU has nothing to run them on. A game that draws with
them cannot be supported this way.

## 2. What else stops a game

- **Graphics API.** The runtime takes over NVN (`src/runtime/nvn.c`,
  `nvn_dk.c`) and draws with deko3d. A game on another API is not covered.
- **Switch 2-only services.** `src/runtime/s2only.c` answers GameShare
  guests and the Joy-Con 2 mouse sensor. A game that asks `sm` for another
  service the Switch 1 does not have waits forever with no error: it needs a
  stub there first. SDK calls that open a session end at the missing-function
  stop, which names the function.
- **CPU and system calls.** Newer instructions are rewritten
  (`src/runtime/rewrite.c`), system calls go through the gate (`gate.c`).
  Unimplemented operations log once and return an error; the log names them.
- **DLSS.** The runtime's stand-in reads no motion vectors. Give the
  profile an FXAA or upscaling choice (`docs/profile.md`, "Options").
- **Movies.** Larger than 1280x720 needs a movie pack (`docs/usage.md`,
  "Movies"). Only VP8 and VP9 are decoded. A game whose movies are another
  codec, such as AV1, needs the pack every time: set
  `movie_pack_required = yes` in its `profile.ini` (`docs/profile.md`,
  "Movie packs"). The app then re-encodes the movies when it builds the
  title, and will not build or copy the game without the pack.

## 3. First boot

1. Make a profile with **New game…** in the desktop app, or
   `scripts/pack-game.py new` (`docs/profile.md`, "A new profile"). It is
   tied to one update by `module_id`.
2. Build the title and the shader pack, copy both.
3. Turn on **Log detail** (the game's **Troubleshooting** settings), play,
   then read the logs for missing-function stops, services it waited on and
   out-of-memory errors.

## 4. Memory first

Every game so far ran out of memory before anything else. Start from what
the existing profiles use (each line has a comment in `games/*/profile.ini`):

```
memory = lazy
render = 960x540
dynamic_floor = 704x396
texture_size = 512
```

`memory = lazy` maps the heap only where it is touched (Pokopia asks for
9.5 GiB with `lazy_heap_mib = 9728`). The texture cap is what kept Fast
Fusion and Mario Tennis from running out mid-game.

## 5. The shader loop

The translator guesses what the shader code does not record: image formats
and texture types. So:

1. Build the pack and play.
2. Pull `logs/shaders-missing.txt` and `logs/shader-images.txt`.
3. Build a fix pack with `--keys` and `--images` (`docs/usage.md`,
   "Shader pack").

A shader that still draws wrong can be replaced by hand: a `shader_swap`
line and a GLSL file in `custom_shaders/` with the same bindings (Pokopia
has nine).

Build cost grows with the shader count: Pokopia has 131,435 shaders, and one
large shader can take more than 1 GB to compile (`o2n_shbuild.py`, `--mem-gib`).

## 6. Patches

Frame rate and memory come from patches to the game's code: one 32-bit
word each, checked against the old word (`docs/profile.md`, "Patches").
Longer code goes into the code cave as `asm/*.s`. The three games needed
8 to 15 patch files each, in about the same areas:

- render size and dynamic resolution;
- shadow map size and distance;
- effects, LOD, fog, light probes;
- anti-aliasing and upscaling choices;
- a present gate (frame pacing);
- diagnostics.

These are found by reverse engineering the game's code for one update, so
this is the slow part of every new game.
