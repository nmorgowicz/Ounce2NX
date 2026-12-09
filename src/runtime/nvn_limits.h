#pragma once

#include <deko3d.h>
#include <stdint.h>

#include "o2n/config.h"

/* The service thread's GPU memory sizes and limits: shader code blocks,
   queue scratch and command memory (nvn_dk.c, nvn_shader_load.c). */
#define SC_WIDTH O2N_OUTPUT_WIDTH
#define SC_HEIGHT O2N_OUTPUT_HEIGHT
/* Shader code goes into blocks of CODE_BLOCK made as shaders load, and a
   shader larger than that into a block of its own. One hardware run loaded
   238 modules, 1.8 MiB of code; a first block of 32 MiB left 30 MiB of it
   unused, memory the game's pools could have had. */
#define CODE_BLOCK (4u << 20)
#define CODE_ARENAS 64
#define CODE_SHADER_MAX (64u << 20)
#define SUPPORT_SIZE 0x1000u
/* The largest uniform buffer the hardware takes (deko3d's
   DK_UNIFORM_BUF_MAX_SIZE): a whole zero page this size stands in for a
   uniform bank a shader reads but the game has not bound. */
#define UBO_ZERO_SIZE 0x10000u
#define GPU_ARENA_STEP (8ull << 20)
/* Queue scratch comes from here: the game queues (the first sized from the
   shader pack, 26 MiB for packs that do not say), and
   8 or 128 MiB for each big-scratch queue once a compute shader runs that
   needs one, besides command and code memory. It grows only as deko3d asks, in GPU_ARENA_STEP steps (heap
   memory is committed: a large step is memory the game cannot have). */
#define GPU_ARENA_MAX (512ull << 20)
#define BIG_ALLOC (256u << 10)
/* GPU local memory ("scratch") per warp that each queue reserves. A shader's
   module states what it needs (per_warp_scratch_sz: local memory per thread
   x 32, plus 0x800 call/return stack for compute); one that needs more than
   the queue has would overrun into other warps' scratch, so load_shader
   refuses it. deko3d reserves this x warps per SM x SMs for every queue
   (queue_workbuf.cpp; libnx documents 128 x 2 for the Switch's GM20B and
   make_device logs the values). The first queue gets what the pack's
   largest graphics module needs (its parts' headers say, nvn_pack.h
   O2N_PACK_SCRATCH_SET), so every graphics module loads, up to
   QUEUE_SCRATCH_CEIL; packs written before the headers said get
   QUEUE_SCRATCH_DEFAULT, 0x1a000 x 256 = 26 MiB, the largest need in the
   first test title's pack (two pixel shaders that keep 700+ values live).
   tools/host/o2n_shpack.py mirrors these and names any module the runtime
   would refuse.
   A compute shader that needs more than its queue has, up to BIG_SCRATCH_MAX,
   runs on an extra queue made on first use (big_dispatch): only the largest
   compute shaders spill that much, and their memory is then taken once
   instead of for every queue. */
#define QUEUE_SCRATCH_DEFAULT (0x1a000u)
/* 32 MiB on the Switch 1's 2 x 128 warps: a graphics module that needs more
   is refused at load. */
#define QUEUE_SCRATCH_CEIL (0x20000u)
/* Only the first live queue gets that much: games draw on one queue and use
   the others for copies and fences (one game: 3365 draws on queue 1, none on
   the others), and each queue's scratch is memory the Switch 1 does not
   have to spare. The other queues get SMALL_SCRATCH_PER_WARP (2 MiB a
   queue); a draw there that needs more is skipped and logged, and a
   dispatch goes to the big-scratch queue. */
#define SMALL_SCRATCH_PER_WARP (0x2000u)
/* Each deko3d queue's own command memory, where it writes compute jobs (about
   1 KiB a dispatch), fences and waits while it processes a submit. With
   deko3d's default (64 KiB, flushing past 8 KiB in flight) running out
   mid-submit makes Queue::onCmdBufAddMem (deko3d 0.5.0) flush instead of
   adding memory, and requestCmdMem fails with "out of memory" if that flush
   added none: when nothing was pending (not shown to happen) or when the
   kickoff failed on a GPU channel that had already failed (gpu_error_report
   tells). Flushing only once the whole ring is in flight keeps it to adding
   memory: the first queue gets room for some 2000 dispatches in flight, the
   others for 250. */
#define QUEUE_CMDMEM (2u << 20)
#define SMALL_QUEUE_CMDMEM (256u << 10)
_Static_assert(QUEUE_CMDMEM % DK_MEMBLOCK_ALIGNMENT == 0, "cmdmem align");
_Static_assert(SMALL_QUEUE_CMDMEM % DK_MEMBLOCK_ALIGNMENT == 0, "cmdmem align");
#define BIG_SCRATCH_MAX (0x100000u)
/* The smaller big-scratch queue's limit: 3094 of the pack's 3154 compute
   modules need at most this (the rest up to 0xf0a00). */
#define BIG_SCRATCH_MID (0x10000u)
_Static_assert(QUEUE_SCRATCH_DEFAULT % DK_PER_WARP_SCRATCH_MEM_ALIGNMENT == 0, "scratch align");
_Static_assert(QUEUE_SCRATCH_CEIL % DK_PER_WARP_SCRATCH_MEM_ALIGNMENT == 0, "scratch align");
/* The first queue's scratch per warp: set by pack_open, before any queue
   is made (make_device opens the pack), and fixed from then on. */
extern uint32_t g_queue_scratch;
/* The largest graphics need the opened parts state (0: none opened). */
_Static_assert(BIG_SCRATCH_MAX % DK_PER_WARP_SCRATCH_MEM_ALIGNMENT == 0, "scratch align");
_Static_assert(BIG_SCRATCH_MID % DK_PER_WARP_SCRATCH_MEM_ALIGNMENT == 0, "scratch align");
_Static_assert(SMALL_SCRATCH_PER_WARP % DK_PER_WARP_SCRATCH_MEM_ALIGNMENT == 0, "scratch align");
