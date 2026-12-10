#pragma once

/*
 * The storage buffer snapshot (game.ini ssbo_snapshot, nvn_snap.c): one
 * GPU-side copy of a bound storage buffer, recorded in the draw's own queue
 * just before the first draw of a chosen shader, so it holds what that draw
 * reads. Private to the NVN runtime; the draw path reads nvn_snap_armed
 * through nvn_snap_before_draw: one load and a branch while nothing is armed.
 */

#include <stdint.h>

#include "nvn_priv.h"

/* 1 while a snapshot waits for its draw. */
extern uint32_t nvn_snap_armed;

/* Out of line, while armed: records the copy if the draw about to be recorded
   on q uses the shader and its storage buffer is bound. */
void nvn_snap_record(NvnQueueHost *q);

static inline __attribute__((always_inline)) void nvn_snap_before_draw(NvnQueueHost *q)
{
    if (__builtin_expect(nvn_snap_armed, 0)) {
        nvn_snap_record(q);
    }
}

/* After q's list was submitted: a copy recorded in it is now on its way. */
void nvn_snap_submitted(NvnQueueHost *q);

/* At each present: if the GPU's fence after the copy has passed, writes
   logs/ssbo-snapshot.bin. Nonblocking. */
void nvn_snap_poll(void);

/* The queue's slot is closed or reopened: a copy still in flight on it is
   given up (nothing is written for it). */
void nvn_snap_queue_reset(uint32_t qi);
