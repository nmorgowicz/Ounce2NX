#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nvn_priv.h"

/* The draw dump (nvn_drawdump.c): every record replayed on any queue for N
   presents, with the memory its draws read, to logs/draw-dump.bin. Started by
   a request file in the game folder or the draw_dump_sticks setting; the
   file format and triggers are described in nvn_drawdump.c. Service thread
   only. */

/* At every game present n: arms, starts and ends the dump. */
void dd_present(uint64_t n);

/* A replayed record, while the dump runs or waits for a record trigger
   (RX_DD). */
void dd_record(const NvnQueueHost *q, uint32_t op, const void *pl, uint32_t size);

/* The vertex buffer bindings, kept while the dump is armed or runs
   (RX_DD_VB). */
void dd_vb(const NvnQueueHost *q, uint32_t op, const void *pl);

/* After the present gate's choice for a record of a frame not shown (RX_DD). */
void dd_gate(const NvnQueueHost *q, uint32_t op, bool dropped);

/* target_view: the game draws into texture slot after it finalized it. */
void dd_kept(uint32_t slot, const NvnTexHost *h);

/* 1 when both sticks are pressed in on a connected controller (players 1
   to 8 or handheld; Pro Controller, handheld or two Joy-Con), 0 when not,
   -1 when no state is readable: the game mapped no HID shared memory, or no
   lifo has a newest entry that stayed the same while it was read (its
   sampling number read before and after; libnx HidSharedMemory layout).
   The draw dump's trigger 4 and target_snapshot's sticks arming. */
int nvn_sticks_in(void);
