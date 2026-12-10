# Changes

What each release fixes, adds, improves or removes. The release workflow puts
a version's list into its release notes (`scripts/release-notes.sh`).

## Unreleased

### New

- When memory runs short, the runtime can compress cold non-zero chunks of
  the memory a game maps itself and give them back, after the all-zero
  chunks (the compressed give-back). What the game touches again, an SVC
  argument names, or a pool is made over is restored first, with the
  game's other threads paused. A game profile turns it on with
  `memory_compress = on` (off by default, with `memory = lazy` only). The
  reclaim log lines report the chunks and the ratio, the restores and the
  store's size.
- `thread_slice = on` in a game profile lets game threads of one priority
  that share a core take turns when one holds the core without yielding,
  as a game made for more than three cores can (off by default).
- The desktop app runs natively on Windows: a portable folder with no
  WSL, plus `.cmd` scripts to build it from source.
- While translating and compiling shaders, the progress says about how
  long the rest takes, after the first half minute. While compiling it
  goes by shader size, since the largest shaders go first.
- Games built with SDK 22, whose code is compressed with ZBIC (such as
  Fire Emblem: Fortune's Weave), can be copied to the console and their
  shaders found. Their code goes to the SD card uncompressed.
- A game profile can require a movie pack (`movie_pack_required`). The
  desktop app then re-encodes the movies during a title build and refuses
  to build or copy the game without the pack. Fire Emblem: Fortune's
  Weave needs one because its movies are AV1, which the runtime cannot
  decode.

### Improved

- Building a shader pack from scratch is faster: the translation takes
  about half as long, and the compiler about 8% less time on large
  shaders, with the same shaders as output.
- Fewer translator processes run at once on a PC with little free memory.

## 0.1.3

Build your titles again for this version.

### New

- FXAA for games that use DLSS. The Switch 1 can't run DLSS, so the
  runtime replaces it with a plain upscale, and these games had no
  anti-aliasing. A game's profile can now turn on the runtime's FXAA
  there, as an Anti-aliasing setting.
- Fast Fusion: new setting **Anti-aliasing**, with Forced FXAA (the
  default) or Off.
- New render resolutions 704x396, 576x324 and 448x252, also for Lowest
  resolution.
- Settings app: **Reset to defaults** on each game's page.
- Remove a game's files from the SD card, or uninstall it, from the
  settings app or the desktop app.
- Each game keeps its own logs.

### Fixed

- Mario Tennis: **Forced FXAA** now stays on when the resolution drops.
  **Off** turns FXAA off everywhere.
- Continuing a stopped shader build no longer translates every shader
  again.

### Changed

- New defaults: Lowest resolution 704x396 in all three games, and
  Upscaling Bilinear + sharpening in Mario Tennis and Pokopia. They apply
  to a new install or after **Reset to defaults**.
- The desktop app asks you to build a title again only when the
  runtime's code changed, not after every update.
- The desktop app says when a shader pack you picked yourself needs
  building again.

## 0.1.2

### Fixed

- Some shaders drew wrong in every game. In Fast Fusion the desert track
  covered the race track.

### New

- Building a shader pack again after an update builds only the shaders
  that changed.
- New setting **Rebuilds**: write the whole pack again, or only a small fix
  pack.

### Removed

- Fast Fusion: the Parallax depth setting.

## 0.1.1

### Fixed

- Fast Fusion: a crash after a race.

## 0.1.0

- First release.
