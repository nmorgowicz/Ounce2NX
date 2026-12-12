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
- Shader extraction batches small files and splits large IDRK archives
  between workers. Compiled shaders can be reused across builds through a
  content cache.
- Physical texture pools can give back untouched, all-zero memory before
  their first virtual mapping, keeping it available until it is needed.
- Slow scenes report frame pacing sooner. Final memory reports show how
  much mapped texture-pool memory lies outside live textures.
- The per-command-buffer state dedup and the shader bind cache skip more of
  the work a frame repeats: identical state records go out once per command
  buffer, and a bind cache keeps repeated binds off the wire.
- `cpu_boost = on` in a game profile pins the CPU at 1785 MHz in handheld
  mode, over the runtime's handheld clock request and a clock tool (off by
  default; Fire Emblem: Fortune's Weave turns it on). The frame pacing
  summary re-issues the pin whenever the CPU reads below it, so an apm
  configuration change no longer drops it for the rest of the run.
- Replay flattening: the service thread's NVN replay walks each command
  list into a flat array before replaying its records, instead of chasing
  the list's link chain record by record (on by default;
  `replay_flatten = off` turns it off).
- The game's own SDK audio renderer can run in CPU + manual mode, with its
  output played through audout (`audio_renderer = cpu` in a game profile,
  opt-in; Fire Emblem: Fortune's Weave turns it on). Without it the Switch 2
  audren:u updates pass through to the Switch 1 renderer as before.
- The CPU audio renderer sizes its work buffer from the game's own
  `GetAudioRendererWorkBufferSize` (the SDK's requirement or the service's,
  whichever is larger), so a game that asks for a bigger buffer gets one
  instead of falling back to the arena.
- The graphics bind cache skips a stage's whole emit when the draw's
  bindings are all unchanged since the last emit (the want cache), and the
  3 -> 2 kHz resampler's taps are a static table instead of sin/cos calls,
  so the audio renderer's game-thread path touches no errno.

### Fixed

- The CPU audio renderer plays its own samples: the DeviceSink's stereo
  fold is interleaved into PCM16 (left and right of each sample, not the
  left channel's next 240 samples), and the render thread queues that PCM
  instead of the raw eight-channel int32 mix buffer it is folded from,
  which played as static that rose and fell with the game's audio. A
  32 kHz renderer's 3:2 resampler carries its phase correctly between
  frames. `audio_dump = <seconds>` in a game profile (0 to 3600, off by
  default) writes the first N seconds of the final 48 kHz stereo output to
  the game's `logs/audio.raw` and logs its peak and RMS every second,
  before and after the int16 conversion, for listening offline.

- `audio_dump` no longer stops at the game's first renderer: opening the
  renderer cleared the whole slot, the dump's file, seconds and sample count
  with it, which ended `audio.raw` after 0.7 s of the run's leading silence
  and silenced the per-second peak/RMS lines. The dump is staged in RAM and
  written to the card in 32 KiB chunks instead of one write per 5 ms block,
  so a slow card write cannot hold the render thread for a frame, and it
  reports the samples the int16 conversion had to clamp.

- The CPU audio renderer's output queue stays full: it re-queues every block
  audout releases (when several were released at once, the ones after the
  first were dropped for good and the output ran dry), keeps 15 ms of audio
  queued, and catches up after a hitch by refilling that queue and no more.
  Its render thread blocks on audout's release event whenever the queue is
  full, so it never polls, and it runs in the runtime's service band
  (priority 26, like the graphics service, instead of the game's 0x2c): a
  5 ms frame cannot be met at the game's priority once a heavy scene has
  every core busy, and a runtime thread below 24 cannot be created at all.
  Once a minute it logs the frames it produced against real time, the silent
  and dropped frames with the reason, the render time against the 5 ms a
  frame is worth, and the peak and RMS of each of the sink's six channels;
  the first full command list is logged with its command IDs and sizes, and
  hwopus a running decode count. A voice or sound effect that is missing
  because the game never sent it, because the mix dropped it, or because the
  output ran dry is told apart by those lines.

- Boot no longer hangs with the CPU audio renderer on: its thread was created
  at priority 0x14, below what a runtime thread may have, so the kernel
  refused it (result 0xe001) and the game waited forever for the renderer
  event (Fire Emblem: Fortune's Weave stayed black, one frame presented).

- The CPU audio renderer takes the renderer's own update lock. The read-off
  of its offset was handed the function's symbol name instead of its code, so
  it read a string as instructions, never found an offset, and kept a fixed
  +0x2d0: the game's request then ran while the next frame's commands were
  generated, and a lock word was written into the member before the mutex.
  It reads the SDK's `AudioRenderSystem::UpdateImpl` (where SDK 19 and later
  take it), and that code adds +0x2d8 on this SDK (the fixed value was right
  only for 19.3 to 21.4, as nxnative's notes record). The call's target is
  checked against the two lock functions through its GOT slot, and an
  unbound slot is reported as an unverified read rather than hidden.

- The CPU renderer's audio diagnostics read the update response correctly:
  the voice section follows the behaviour and pool sections only (it was
  looked for after the resources as well), and the header's +0x0c word is
  that section's size in bytes, not a voice count (1024 was 64 voices of
  16 bytes). The per-voice played-sample and consumed-wave-buffer lines and
  the report of voices that never finish were reading resource entries, so
  they said nothing about the voices. The command histogram names the SDK's
  own IDs (0xb is a mix and 0x8 a voice, not the other way round) and divides
  by the frames since its last line rather than the whole run's, and the
  pacing line prints microseconds as microseconds.

- The CPU audio renderer's durations are right: they used a 24 MHz tick
  factor for the console's 19.2 MHz counter, so every minute of output read
  as 52 s (115% of real time) and the render time was inflated against the
  5 ms a frame is worth. Its minute lines now also divide the render time by
  the frames it covers, and report the frames produced against the game's
  renderer updates and the loop's own frame time.

- A frame the game renders itself through `ExecuteAudioRendererRendering` is
  played instead of thrown away (the renderer rendered into a local buffer
  and advanced the voices for nothing), and a renderer the game opened as
  CPU + manual runs the SDK's own render again rather than the runtime's,
  which advanced its voices a second time.

- The CPU audio renderer's minute lines name what the game's command lists
  carried by command ID, with how many of each were off, the game's renderer
  update count, and each of the sink's six inputs; from the update response
  they report the voices with played samples and the wave buffers they
  consumed (the first few with progress, then a summary), so a sound effect
  the game never started, one the mix drops and one whose completion the
  game is never told apart. A failed renderer update is logged with its
  result and buffer sizes instead of being passed back silently.

- A Switch 2 game that opens the CPU + manual audio renderer through the
  form of `OpenAudioRenderer` that takes a renderer event no longer stops
  with a break (result 0x40299) before its first frame: that form is taken
  over too, so the SDK creates the event the game waits on instead of asking
  a CPU renderer for a DSP one, and the render thread signals it once per
  rendered frame (Fire Emblem: Fortune's Weave). Closing the renderer drops
  the event before the SDK destroys it.

- The CPU audio renderer's hooks no longer recurse. Each SDK function's entry
  is patched to branch to its hook, and each hook calls its original through a
  trampoline that holds the instruction the branch displaced before carrying
  on into the function. The hooks read the trampoline's address as their
  original, not the patched entry, so the first call (the game's work-size
  query) no longer runs the hook into itself until the stack overflows.

- The audio output device notification: the event a Switch 2 game gets from
  AcquireAudioOutputDeviceNotification is now signalled once, as nxnative
  leaves it, instead of never. A game whose audio thread waited on the
  unsignalled event before it started voices now starts them.

- The audio diagnostic reads the voice section at the right offset now: the
  voice channel resources section comes before the voices, so the in-use
  voice fields and the response's played counts are no longer read from the
  wrong bytes. The response's B buffer is wired, so the response voice lines
  fire.

- Shader loads and prefetches use the growable arena instead of relying on
  space in the fixed runtime heap. A full runtime heap could leave shaders
  unloaded and parts of a scene missing even with process memory available.
  Shader buffers go back to the heap: buffers in the arena coincided with a
  silent process kill at the cutscene start in two console runs, and the
  cause is not yet known.

- A view of one face of a cube map (or of faces from a later one) read and
  wrote face 0 when a shader sampled it or used it as an image. A game that
  fills its reflection cube maps face by face with compute shaders left
  five faces unwritten, which can show as black or tinted patches where
  those reflections light the scene.

- Fire Emblem: Fortune's Weave's cutscene video stayed fed when the game
  held its decoder buffers: the decoder now keeps up to 12 decoded pictures
  waiting and pauses the decoder when they fill, and writes each into its
  buffer's pool image at the fill, before the sync event fires, so a game
  that never releases still sees pictures on screen.

- A shader buffer could crash when the arena could not serve a pack entry
  and the block fell back to the heap: a block that survived an arena trim
  kept its ownership, so its free went to the slab instead of free and the
  process died on an arena pointer. The slab trim now keeps the pages of
  live blocks mapped, so a trimmed block stays owned by the slab.

- Debug logging no longer floods the log: the video decoder's device-info
  answers and the decoder's protocol statistics are logged once per item or
  once per decoder, not on every call.
- A `cpu_boost` pin clkrst refuses (the apm configuration or a clock tool
  owns the CPU clock) is logged with its result code, at boot and on every
  re-pin the frame pacing summary re-issues, instead of the pin being
  dropped in silence.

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
