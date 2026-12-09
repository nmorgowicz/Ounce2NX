#include <switch.h>

#include <deko3d.h>
#include <stdint.h>

#include "o2n/config.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "nvn_progress.h"

/* Restricted diagnostic draw markers. Slots are reclaimed only after a
   nonblocking fence poll confirms completion; pending command buffers never
   own a reusable fence. */
#define DRAW_MARKER_RING 1024u
typedef struct {
    DkFence fence;
    uint64_t record, key, seq;
    uint32_t queue;
    volatile uint32_t state; /* 0 free, 1 in current list, 2 submitted, 3 completed, 4 polling */
} DrawMarker;
static DrawMarker g_draw_marker_ring[DRAW_MARKER_RING];
static uint64_t g_draw_marker_last_record[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_last_key[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_last_seq[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_seq;
static uint32_t g_draw_marker_next, g_draw_marker_overflow;
static uint64_t g_draw_marker_keys[O2N_DRAW_MARKER_MAX];
uint32_t nvn_progress_marker_nkeys;
/* draw_marker_flush: the markers' fences flush (deko3d SignalFence flush):
   the fence's syncpoint increment waits for the work before it to finish and
   its caches to flush, so a passed fence means the draw's work is done, not
   only that the GPU's front end passed it. */
bool nvn_progress_marker_flush;

void o2n_nvn_set_draw_markers(const uint64_t *keys, uint32_t n)
{
    nvn_progress_marker_nkeys = n < O2N_DRAW_MARKER_MAX ? n : O2N_DRAW_MARKER_MAX;
    for (uint32_t i = 0; i < nvn_progress_marker_nkeys; i++) {
        g_draw_marker_keys[i] = keys[i];
    }
}

void o2n_nvn_set_draw_marker_flush(bool flush)
{
    nvn_progress_marker_flush = flush;
}

static void draw_marker_poll(uint32_t i)
{
    DrawMarker *m = &g_draw_marker_ring[i];
    uint32_t expected = 2;
    if (!__atomic_compare_exchange_n(&m->state, &expected, 4, false, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE)) {
        return;
    }
    if (dkFenceWait(&m->fence, 0) == DkResult_Success) {
        uint32_t qi = m->queue;
        if (qi < NVN_MAX_QUEUES &&
            m->seq > __atomic_load_n(&g_draw_marker_last_seq[qi], __ATOMIC_RELAXED)) {
            __atomic_store_n(&g_draw_marker_last_record[qi], m->record, __ATOMIC_RELAXED);
            __atomic_store_n(&g_draw_marker_last_key[qi], m->key, __ATOMIC_RELAXED);
            __atomic_store_n(&g_draw_marker_last_seq[qi], m->seq, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&m->state, 3, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&m->state, 2, __ATOMIC_RELEASE);
    }
}

/* Called only after a real draw or a dispatch that stays on its own queue.
   The fence is queued after it, without
   replacing the draw, submitting the list, or waiting for the GPU. */
static void draw_marker_after(NvnQueueHost *q, uint64_t key)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    for (uint32_t n = 0; n < DRAW_MARKER_RING; n++) {
        uint32_t i = (g_draw_marker_next + n) % DRAW_MARKER_RING;
        DrawMarker *m = &g_draw_marker_ring[i];
        uint32_t state = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
        if (state == 2) {
            draw_marker_poll(i);
            state = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
        }
        if (state != 0 && state != 3) {
            continue;
        }
        __atomic_store_n(&m->state, 0, __ATOMIC_RELEASE);
        m->record = q->records;
        m->key = key;
        m->queue = qi;
        m->seq = ++g_draw_marker_seq;
        dkCmdBufSignalFence(q->cb, &m->fence, nvn_progress_marker_flush);
        __atomic_store_n(&m->state, 1, __ATOMIC_RELEASE);
        g_draw_marker_next = (i + 1) % DRAW_MARKER_RING;
        return;
    }
    g_draw_marker_overflow++;
}

void nvn_progress_marker_bound(NvnQueueHost *q, const NvnReplayState *rs)
{
    for (uint32_t i = 0; i < nvn_progress_marker_nkeys; i++) {
        if (nvn_prog_has(rs, g_draw_marker_keys[i])) {
            draw_marker_after(q, g_draw_marker_keys[i]);
        }
    }
}

void nvn_progress_dispatch_bound(NvnQueueHost *q, uint64_t key)
{
    for (uint32_t i = 0; i < nvn_progress_marker_nkeys; i++) {
        if (g_draw_marker_keys[i] == key) {
            draw_marker_after(q, key);
            return;
        }
    }
}

void nvn_progress_marker_submitted(NvnQueueHost *q)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
        DrawMarker *m = &g_draw_marker_ring[i];
        if (m->queue == qi && __atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == 1) {
            __atomic_store_n(&m->state, 2, __ATOMIC_RELEASE);
        }
    }
}

/* The queue's markers: fences polled, and the newest record whose fence
   passed (fences signal where they were queued, so the GPU finished at
   least that record; the crop unit's end-of-list timestamp reports can lag
   that by dozens of lists when the pipeline is deep). */
bool nvn_progress_marker_bracket(uint32_t qi, uint64_t *done_rec)
{
    for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
        if (g_draw_marker_ring[i].queue == qi &&
            __atomic_load_n(&g_draw_marker_ring[i].state, __ATOMIC_ACQUIRE) == 2) {
            draw_marker_poll(i);
        }
    }
    uint64_t done_seq = __atomic_load_n(&g_draw_marker_last_seq[qi], __ATOMIC_ACQUIRE);
    if (!done_seq) {
        return false;
    }
    *done_rec = __atomic_load_n(&g_draw_marker_last_record[qi], __ATOMIC_RELAXED);
    return true;
}

void nvn_progress_marker_report(void)
{
    uint32_t pending = 0;
    for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
        if (__atomic_load_n(&g_draw_marker_ring[i].state, __ATOMIC_ACQUIRE) == 2) {
            draw_marker_poll(i);
        }
    }
    for (uint32_t qi = 0; qi < NVN_MAX_QUEUES; qi++) {
        uint64_t first = UINT64_MAX;
        const DrawMarker *unconfirmed = NULL;
        uint32_t unconfirmed_state = 0;
        for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
            DrawMarker *m = &g_draw_marker_ring[i];
            uint32_t state = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
            if (m->queue == qi && (state == 1 || state == 2 || state == 4)) {
                pending++;
                if (m->seq < first) {
                    first = m->seq;
                    unconfirmed = m;
                    unconfirmed_state = state;
                }
            }
        }
        uint64_t done_seq = __atomic_load_n(&g_draw_marker_last_seq[qi], __ATOMIC_ACQUIRE);
        if (done_seq || unconfirmed) {
            O2N_INFO("stall: NVN draw markers queue %u: last-completed %s%lu key %016lx; "
                     "first-unconfirmed %s",
                     qi + 1, done_seq ? "record " : "none ",
                     (unsigned long)(done_seq ? __atomic_load_n(&g_draw_marker_last_record[qi],
                                                                __ATOMIC_RELAXED)
                                              : 0),
                     (unsigned long)__atomic_load_n(&g_draw_marker_last_key[qi],
                                                    __ATOMIC_RELAXED),
                     unconfirmed ? "pending" : "none");
            if (unconfirmed) {
                O2N_INFO("stall: NVN draw markers queue %u: first-unconfirmed record %lu key "
                         "%016lx (%s)",
                         qi + 1, (unsigned long)unconfirmed->record,
                         (unsigned long)unconfirmed->key,
                         unconfirmed_state == 1 ? "not submitted" : "GPU fence not passed");
            }
        }
    }
    uint32_t overflow = __atomic_load_n(&g_draw_marker_overflow, __ATOMIC_RELAXED);
    O2N_INFO("stall: NVN draw markers: %u outstanding, %u ring-full marker(s) omitted",
             pending, overflow);
}
