#pragma once

/*
 * The draw snapshots (nvn_snap.c), private to the NVN runtime:
 * - game.ini ssbo_snapshot: one GPU-side copy of a bound storage buffer,
 *   recorded in the draw's own queue just before the first draw of a chosen
 *   shader, so it holds what that draw reads;
 * - game.ini target_snapshot: GPU-side copies of every render target bound
 *   earlier in the frame and of the draw's uniform buffers just before the
 *   next draw of a chosen shader once armed, and of the draw's colour
 *   targets just after it.
 * The draw path reads nvn_snap_armed through the inline hooks below: one
 * load and a branch while nothing is armed.
 */

#include <stdint.h>

#include "nvn_priv.h"

/* NVN_SNAP_* bits: what waits for a draw. */
extern uint32_t nvn_snap_armed;
#define NVN_SNAP_SSBO 1u    /* the storage buffer snapshot waits for its draw */
#define NVN_SNAP_TARGETS 2u /* the target snapshot notes targets and waits for its draw */
#define NVN_SNAP_AFTER 4u   /* the target snapshot's draw was recorded: copies follow it */

/* Out of line, while armed: records the copies due before the draw about to
   be recorded on q, if it uses an armed snapshot's shader. */
void nvn_snap_record(NvnQueueHost *q);

/* Out of line: records the target snapshot's copies after its draw. */
void nvn_snap_after(NvnQueueHost *q);

/* A temporary RGBA16F diagnostic attachment, set before the draw snapshot
   and cleared after its copies have been recorded. */
void nvn_snap_debug_attachment(NvnQueueHost *q, const DkImageView *view, uint32_t width,
                               uint32_t height);

/* Out of line: notes the render targets just bound (the frame's targets). */
void nvn_snap_track(const RecRenderTargets *r);

static inline __attribute__((always_inline)) void nvn_snap_before_draw(NvnQueueHost *q)
{
    if (__builtin_expect(nvn_snap_armed & (NVN_SNAP_SSBO | NVN_SNAP_TARGETS), 0)) {
        nvn_snap_record(q);
    }
}

static inline __attribute__((always_inline)) void nvn_snap_after_draw(NvnQueueHost *q)
{
    if (__builtin_expect(nvn_snap_armed & NVN_SNAP_AFTER, 0)) {
        nvn_snap_after(q);
    }
}

static inline __attribute__((always_inline)) void nvn_snap_targets_bound(
    const RecRenderTargets *r)
{
    if (__builtin_expect(nvn_snap_armed & NVN_SNAP_TARGETS, 0)) {
        nvn_snap_track(r);
    }
}

/* After q's list was submitted: copies recorded in it are now on their way. */
void nvn_snap_submitted(NvnQueueHost *q);

/* At each present: polls the GPU fences, queues completed files for the
   diagnostic writer and arms target snapshots for their next frame. */
void nvn_snap_poll(void);

/* On the graphics service thread: release snapshot storage after the
   diagnostic writer finishes. */
void nvn_snap_writer_poll(void);

/* After the queue is destroyed: abandon copies it could still have used. */
void nvn_snap_queue_reset(uint32_t qi);

/* Sources of snapshots still in flight on a failed queue. */
void nvn_snap_fault(DkQueue queue, uint64_t address);
