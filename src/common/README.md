# Common

Portable code shared by the game title, the settings app, and the runtime.
Everything here builds on the PC too.

| File | Responsibility |
|---|---|
| `config.c` | INI load/save of `settings.ini` and `game.ini` (`include/o2n/config.h`) |
| `patch.c` | Profile word patches: parse, check against the code, apply |
| `peek.c` | `stall_dump` and probe expressions: parse and evaluate |
| `dump.c` | Find the ExeFS/RomFS of a dump under `sdmc:/switch/ounce2nx/games` |
| `remove.c` | What Remove deletes of a game on the SD card, the guard, the delete walk (settings app) |
| `nso.c` | NSO0 header validation, segment decompression and hash checks |
| `npdm.c` | META/ACI0/ACID parsing: thread info, permitted SVCs, Switch 1/2 layout |
| `codec.c` | LZ4 block decoder; SHA-256 (hardware on the console) |
| `romfs.c` | RomFS image metadata over the dump's `romfs` folder |
| `commit.c` | Lazy memory bookkeeping: mapped chunks, holes, zero scans |
| `slab.c` | Small allocator over one fixed arena (deko3d's allocations) |
| `nvn_cmd.c` | NVN command buffer records: write on game threads, walk at submit |
| `nvn_fmt.c` | NVN formats as deko3d image and vertex formats |
| `nvn_vmap.c` | NVN virtual pool rules: request checks, mapped runs, storage classes |
| `fpsblock.c` | The NX-FPS block for frame rate overlays: find it, update it per present |
| `textdraw.c` | Text on a pixel buffer, for the status strip |
| `log.c` | Lock-free log ring: any thread writes, one thread drains |
| `util.c` | Freestanding string/format helpers and the spinlock yield |
| `movie_core.c` | The movie decoder's queues, slots and deferred events (no locks, no clock) |
| `yuv.c` | VP8 / VP9 key frame size, I420 to NV12, NV12 to RGBA (NEON on the console) |
| `native_image.c` | Native image handles and pitch-linear descriptors shared by the decoder and NVN (`include/o2n/native_image.h`) |

`log.c`, `util.c`, `romfs.c`, `commit.c` and `nvn_cmd.c` also run on game
threads. They must stay free of newlib calls and floating point (see
`GAME_THREAD_OBJS` in `app/Makefile`).
