#pragma once

/*
 * Restricted diagnostic draw markers (game.ini draw_marker) and their report
 * when a graphics stall is reported, private to the NVN runtime
 * (nvn_progress.c). The draw path reads nvn_progress_marker_nkeys through
 * nvn_progress_draw_bound: one load and a branch while no key is set.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/config.h"
#include "nvn_priv.h"

/* The keys set at boot (0: markers off). Read on every draw, so a plain load. */
extern uint32_t nvn_progress_marker_nkeys;
extern uint32_t nvn_progress_op_mask;

void nvn_progress_op_after(NvnQueueHost *q, uint32_t op, uint64_t detail, uint32_t aux);

static inline __attribute__((always_inline)) void nvn_progress_op_mark(
    NvnQueueHost *q, uint32_t op, uint64_t detail, uint32_t aux)
{
    if (nvn_progress_op_mask & op) {
        nvn_progress_op_after(q, op, detail, aux);
    }
}

/* A marker after a GPU wait on sync (key: the sync number, aux: its
   generation when sync_trace has one). record is the replayed record the wait
   belongs to; queue_level: the wait went on the queue itself (a runtime-
   inserted or deferred one), not into the list being recorded. */
void nvn_progress_wait_after(NvnQueueHost *q, uint32_t sync, uint32_t generation,
                             uint64_t record, bool queue_level);

static inline __attribute__((always_inline)) void nvn_progress_wait_mark(
    NvnQueueHost *q, uint32_t sync, uint32_t generation, uint64_t record, bool queue_level)
{
    if (nvn_progress_op_mask & O2N_OP_MARKER_WAIT) {
        nvn_progress_wait_after(q, sync, generation, record, queue_level);
    }
}

/* Whether the bound vertex or fragment program has shader key k. */
static inline bool nvn_prog_has(const NvnReplayState *rs, uint64_t k)
{
    const uint32_t st[2] = {DkStage_Vertex, DkStage_Fragment};
    for (uint32_t j = 0; j < 2; j++) {
        const NvnProgHost *p = nvn_prog_host(rs->gprog[st[j]]);
        for (uint32_t i = 0; p && p->state == 1 && i < p->n; i++) {
            if (p->sh[i] && p->sh[i]->key == k) {
                return true;
            }
        }
    }
    return false;
}

/* Draw command values are supplied only from real replayed draws. The marker
   takes its bounded state snapshot only after a shader key matches. */
enum {
    NVN_MARK_DRAW_ARRAYS = 1,
    NVN_MARK_DRAW_INDEXED,
    NVN_MARK_DRAW_INDIRECT,
    NVN_MARK_DRAW_INDEXED_INDIRECT
};
typedef struct {
    uint32_t kind, prim, first, count, index_type;
    int32_t base_vertex;
    uint32_t instance_first, instance_count;
    uint64_t index_addr, indirect_addr;
} NvnDrawMarkerArgs;

/* Out of line, with markers set: a fence after the draw for each key the
   draw's program has. */
void nvn_progress_marker_bound(NvnQueueHost *q, const NvnReplayState *rs,
                               const NvnDrawMarkerArgs *args);

/* At each submit (nvn_dk.c ring_submit), after the list is flushed and before
   the list's sequence is published: the list's fences move to submitted. With
   markers set. */
void nvn_progress_marker_submitted(NvnQueueHost *q);

/* Start or end of a queue-slot lifetime: discard its marker state. */
void nvn_progress_queue_reset(uint32_t qi);

/* The marker lines of a graphics stall report (nvn_dk.c gpu_stuck_report).
   With markers set. */
void nvn_progress_marker_report(void);

/* The newest record of queue qi whose marker fence the GPU passed: fences are
   stream-ordered, so the GPU's front end got past that record (with
   draw_marker_flush, also that the work before it is done). False when no
   marker fence of the queue has passed yet.
   Polls the queue's pending markers first. With markers set. */
bool nvn_progress_marker_bracket(uint32_t qi, uint64_t *done_rec);

/* After each real draw. */
static inline __attribute__((always_inline)) void nvn_progress_draw_bound(
    NvnQueueHost *q, uint32_t kind, uint32_t prim, uint32_t first, uint32_t count,
    uint32_t index_type, int32_t base_vertex, uint32_t instance_first,
    uint32_t instance_count, uint64_t index_addr, uint64_t indirect_addr)
{
    if (!nvn_progress_marker_nkeys) {
        return;
    }
    const NvnDrawMarkerArgs args = {kind, prim, first, count, index_type, base_vertex,
                                    instance_first, instance_count, index_addr, indirect_addr};
    nvn_progress_marker_bound(q, &q->rs, &args);
}

/* Out of line, with markers set: a fence after a compute dispatch whose
   shader key is in the diagnostic key set (game.ini draw_marker keys match
   compute shaders too, so the same keys give dispatch markers). */
void nvn_progress_dispatch_bound(NvnQueueHost *q, uint64_t key);

/* After each real compute dispatch that stays on its own queue. */
static inline __attribute__((always_inline)) void nvn_progress_dispatch_mark(
    NvnQueueHost *q, uint64_t key)
{
    if (!nvn_progress_marker_nkeys || !key) {
        return;
    }
    nvn_progress_dispatch_bound(q, key);
}
