#include <switch.h>

#include <deko3d.h>
#include <stdint.h>

#include <string.h>
#include "o2n/config.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "nvn_progress.h"
#include "nvn_progress_observation.h"
#include "nvn_stall.h"

/* Restricted diagnostic draw markers. Slots are reclaimed only after a
   nonblocking fence poll confirms completion; pending command buffers never
   own a reusable fence. */
#define DRAW_MARKER_RING 16384u
typedef struct {
    uint32_t has_draw, kind, prim, first, count, index_type;
    int32_t base_vertex;
    uint32_t instance_first, instance_count, indirect_n;
    uint64_t index_addr, index_bytes, indirect_addr;
    uint32_t indirect_words[5];
    uint32_t vp_bits[4], rt_w, rt_h;
    int32_t sc_x, sc_y;
    uint32_t sc_w, sc_h;
    uint64_t vbuf_size[16];
} DrawMarkerDetails;
typedef struct {
    DkFence fence;
    uint64_t record, key, seq;
    uint32_t queue, op, aux;
    DrawMarkerDetails draw;
    volatile uint32_t state; /* 0 free, 1 in current list, 2 submitted, 3 completed, 4 polling */
} DrawMarker;
static DrawMarker g_draw_marker_ring[DRAW_MARKER_RING];
static NvnMarkerObservation g_replay_observed[NVN_MAX_QUEUES];
static DrawMarkerDetails g_draw_marker_last_draw[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_last_record[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_last_key[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_last_ticks[NVN_MAX_QUEUES];
static uint32_t g_draw_marker_last_op[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_last_seq[NVN_MAX_QUEUES];
static uint64_t g_draw_marker_seq;
static uint32_t g_draw_marker_next, g_draw_marker_overflow;
static uint64_t g_draw_marker_keys[O2N_DRAW_MARKER_MAX];
uint32_t nvn_progress_marker_nkeys;
uint32_t nvn_progress_op_mask;
/* draw_marker_flush: the markers' fences flush (deko3d SignalFence flush):
   the fence's syncpoint increment waits for the work before it to finish and
   its caches to flush, so a passed fence means the draw's work is done, not
   only that the GPU's front end passed it. */
bool nvn_progress_marker_flush;

void nvn_progress_queue_reset(uint32_t qi)
{
    if (qi >= NVN_MAX_QUEUES) {
        return;
    }
    for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
        if (g_draw_marker_ring[i].queue == qi) {
            __atomic_store_n(&g_draw_marker_ring[i].state, 0, __ATOMIC_RELEASE);
        }
    }
    memset(&g_draw_marker_last_draw[qi], 0, sizeof(g_draw_marker_last_draw[qi]));
    nvn_marker_observation_reset(&g_replay_observed[qi]);
    g_draw_marker_last_record[qi] = 0;
    g_draw_marker_last_key[qi] = 0;
    g_draw_marker_last_ticks[qi] = 0;
    g_draw_marker_last_op[qi] = 0;
    g_draw_marker_last_seq[qi] = 0;
}

void o2n_nvn_set_draw_markers(const uint64_t *keys, uint32_t n)
{
    nvn_progress_marker_nkeys = n < O2N_DRAW_MARKER_MAX ? n : O2N_DRAW_MARKER_MAX;
    for (uint32_t i = 0; i < nvn_progress_marker_nkeys; i++) {
        g_draw_marker_keys[i] = keys[i];
    }
}

void o2n_nvn_set_op_markers(uint32_t mask)
{
    nvn_progress_op_mask = mask;
}

void o2n_nvn_set_draw_marker_flush(bool flush)
{
    nvn_progress_marker_flush = flush;
}

static void draw_marker_poll(uint32_t i, bool replay_poll)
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
            uint64_t ticks = armGetSystemTick();
            __atomic_store_n(&g_draw_marker_last_record[qi], m->record, __ATOMIC_RELAXED);
            __atomic_store_n(&g_draw_marker_last_key[qi], m->key, __ATOMIC_RELAXED);
            __atomic_store_n(&g_draw_marker_last_op[qi], m->op, __ATOMIC_RELAXED);
            __atomic_store_n(&g_draw_marker_last_ticks[qi], ticks, __ATOMIC_RELAXED);
            g_draw_marker_last_draw[qi] = m->draw;
            __atomic_store_n(&g_draw_marker_last_seq[qi], m->seq, __ATOMIC_RELEASE);
        }
        if (qi < NVN_MAX_QUEUES) {
            NvnMarkerObservation *o = &g_replay_observed[qi];
            bool newest = !o->valid || m->seq > o->seq;
            uint64_t ticks = replay_poll && newest ? armGetSystemTick() : 0;
            nvn_marker_observation_update(o, replay_poll, m->record, m->key, m->seq, m->op,
                                          m->aux, ticks);
        }
        __atomic_store_n(&m->state, 3, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&m->state, 2, __ATOMIC_RELEASE);
    }
}

/* Snapshot only after a marker key matches. */
static DrawMarkerDetails draw_details(const NvnReplayState *rs, const NvnDrawMarkerArgs *a)
{
    DrawMarkerDetails d = {0};
    d.has_draw = 1;
    d.kind = a->kind;
    d.prim = a->prim;
    d.first = a->first;
    d.count = a->count;
    d.index_type = a->index_type;
    d.base_vertex = a->base_vertex;
    d.instance_first = a->instance_first;
    d.instance_count = a->instance_count;
    d.index_addr = a->index_addr;
    d.indirect_addr = a->indirect_addr;
    memcpy(d.vp_bits, &rs->vp[0], sizeof(d.vp_bits));
    if (rs->have_sc0) {
        d.sc_x = rs->sc0.x;
        d.sc_y = rs->sc0.y;
        d.sc_w = rs->sc0.width;
        d.sc_h = rs->sc0.height;
    } else {
        d.sc_w = d.sc_h = 0xffff;
    }
    for (uint32_t i = 0; i < 16; i++) {
        d.vbuf_size[i] = rs->vbuf_size[i];
    }
    const RecTarget *target = rs->last_rt.ncolor ? &rs->last_rt.color[0] : &rs->last_rt.depth;
    const NvnTexHost *tex = rs->have_rt ? nvn_tex_host(target->tex) : NULL;
    uint32_t level = (target->view.set & NVN_VIEW_LEVELS) ? target->view.base_level : 0;
    if (tex && level < 16) {
        d.rt_w = tex->width >> level ? tex->width >> level : 1;
        d.rt_h = tex->height >> level ? tex->height >> level : 1;
    }
    if (a->kind == NVN_MARK_DRAW_INDEXED && a->index_type <= 2) {
        d.index_bytes = (uint64_t)a->count << a->index_type;
    }
    if (a->indirect_addr) {
        d.indirect_n = a->kind == NVN_MARK_DRAW_INDEXED_INDIRECT ? 5 : 4;
        const uint8_t *cpu = cap_cpu(a->indirect_addr, d.indirect_n * sizeof(uint32_t));
        if (cpu) {
            armDCacheFlush((void *)(uintptr_t)cpu, d.indirect_n * sizeof(uint32_t));
            memcpy(d.indirect_words, cpu, d.indirect_n * sizeof(uint32_t));
            if (a->kind == NVN_MARK_DRAW_INDEXED_INDIRECT && a->index_type <= 2) {
                d.index_bytes = ((uint64_t)d.indirect_words[0] + d.indirect_words[2])
                                << a->index_type;
            }
        } else {
            d.indirect_n = 0;
        }
    }
    return d;
}

/* Called only after a real draw or a dispatch that stays on its own queue.
   The fence is queued after it, without replacing the draw, submitting the
   list, or waiting for the GPU. */
static void draw_marker_after(NvnQueueHost *q, uint64_t key, uint32_t op, uint32_t aux,
                              const NvnDrawMarkerArgs *args)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    for (uint32_t n = 0; n < DRAW_MARKER_RING; n++) {
        uint32_t i = (g_draw_marker_next + n) % DRAW_MARKER_RING;
        DrawMarker *m = &g_draw_marker_ring[i];
        uint32_t state = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
        if (state == 2) {
            draw_marker_poll(i, true);
            state = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
        }
        if (state != 0 && state != 3) {
            continue;
        }
        __atomic_store_n(&m->state, 0, __ATOMIC_RELEASE);
        m->record = q->records;
        m->key = key;
        m->op = op;
        m->aux = aux;
        m->draw = args ? draw_details(&q->rs, args) : (DrawMarkerDetails){0};
        m->queue = qi;
        m->seq = ++g_draw_marker_seq;
        dkCmdBufSignalFence(q->cb, &m->fence, nvn_progress_marker_flush);
        __atomic_store_n(&m->state, 1, __ATOMIC_RELEASE);
        g_draw_marker_next = (i + 1) % DRAW_MARKER_RING;
        return;
    }
    __atomic_fetch_add(&g_draw_marker_overflow, 1, __ATOMIC_RELAXED);
}

void nvn_progress_marker_bound(NvnQueueHost *q, const NvnReplayState *rs,
                               const NvnDrawMarkerArgs *args)
{
    for (uint32_t i = 0; i < nvn_progress_marker_nkeys; i++) {
        if (nvn_prog_has(rs, g_draw_marker_keys[i])) {
            draw_marker_after(q, g_draw_marker_keys[i], 0, 0, args);
        }
    }
}

void nvn_progress_dispatch_bound(NvnQueueHost *q, uint64_t key)
{
    for (uint32_t i = 0; i < nvn_progress_marker_nkeys; i++) {
        if (g_draw_marker_keys[i] == key) {
            draw_marker_after(q, key, 0, 0, NULL);
            return;
        }
    }
}

void nvn_progress_op_after(NvnQueueHost *q, uint32_t op, uint64_t detail, uint32_t aux)
{
    draw_marker_after(q, detail, op, aux, NULL);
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
            draw_marker_poll(i, false);
        }
    }
    uint64_t done_seq = __atomic_load_n(&g_draw_marker_last_seq[qi], __ATOMIC_ACQUIRE);
    if (!done_seq) {
        return false;
    }
    *done_rec = __atomic_load_n(&g_draw_marker_last_record[qi], __ATOMIC_RELAXED);
    return true;
}

static const char *marker_name(uint32_t op)
{
    switch (op) {
    case O2N_OP_MARKER_BARRIER: return "barrier";
    case O2N_OP_MARKER_COUNTER: return "counter";
    case O2N_OP_MARKER_PROGRAM: return "program";
    default: return "draw/dispatch";
    }
}

static const char *draw_kind_name(uint32_t kind)
{
    switch (kind) {
    case NVN_MARK_DRAW_ARRAYS: return "arrays";
    case NVN_MARK_DRAW_INDEXED: return "indexed";
    case NVN_MARK_DRAW_INDIRECT: return "indirect";
    case NVN_MARK_DRAW_INDEXED_INDIRECT: return "indexed-indirect";
    default: return "unknown";
    }
}

static void draw_details_log(uint32_t qi, const char *which, const DrawMarkerDetails *d)
{
    if (!d->has_draw) {
        return;
    }
    char vb[256] = {0}, indirect[64] = {0};
    size_t len = 0;
    for (uint32_t i = 0; i < 16 && len + 24 < sizeof(vb); i++) {
        if (!d->vbuf_size[i]) {
            continue;
        }
        int n = snprintf(vb + len, sizeof(vb) - len, "%s%u:0x%lx", len ? "," : "",
                         i, (unsigned long)d->vbuf_size[i]);
        if (n > 0 && (size_t)n < sizeof(vb) - len) {
            len += (size_t)n;
        } else {
            break;
        }
    }
    if (!vb[0]) {
        snprintf(vb, sizeof(vb), "none");
    }
    len = 0;
    for (uint32_t i = 0; i < d->indirect_n; i++) {
        int n = snprintf(indirect + len, sizeof(indirect) - len, "%s0x%x",
                         i ? "," : "", d->indirect_words[i]);
        if (n <= 0 || (size_t)n >= sizeof(indirect) - len) {
            break;
        }
        len += (size_t)n;
    }
    const char *index_type = d->index_type == ~0u ? "none" : "set";
    O2N_INFO("stall: NVN markers queue %u: %s draw %s prim %u first %u count %u index-type %s/%u "
             "index-range 0x%lx/%luB base-vertex %d instance-first %u instances %u indirect "
             "0x%lx words [%s]; viewport-bits %08x,%08x,%08x,%08x scissor %d,%d %ux%u target "
             "%ux%u vertex-buffer-sizes [%s]",
             qi + 1, which, draw_kind_name(d->kind), d->prim, d->first, d->count, index_type,
             d->index_type == ~0u ? 0 : d->index_type, (unsigned long)d->index_addr,
             (unsigned long)d->index_bytes, d->base_vertex, d->instance_first, d->instance_count,
             (unsigned long)d->indirect_addr, indirect[0] ? indirect : "unavailable",
             d->vp_bits[0], d->vp_bits[1], d->vp_bits[2], d->vp_bits[3], d->sc_x, d->sc_y,
             d->sc_w, d->sc_h, d->rt_w, d->rt_h, vb);
}

static void replay_observation_log(uint32_t qi)
{
    const NvnMarkerObservation *o = &g_replay_observed[qi];
    if (!o->valid) {
        O2N_INFO("stall: NVN markers queue %u: observation during replay before failure "
                 "notification unavailable (no successful replay-time fence poll)",
                 qi + 1);
        return;
    }
    O2N_INFO("stall: NVN markers queue %u: observed during replay before failure notification: "
             "record %lu %s key %016lx aux 0x%lx at %lu ns (not proof the channel was healthy)",
             qi + 1, (unsigned long)o->record, marker_name(o->op), (unsigned long)o->key,
             (unsigned long)o->aux, (unsigned long)armTicksToNs(o->ticks));
}

static const char *counter_pool_cache(uint64_t addr)
{
    for (uint32_t s = 0, n = nvn_pools_top(); s < n; s++) {
        const NvnPoolHost *h = &g_nvn.pools[s];
        if (!h->used) {
            continue;
        }
        bool found = h->state == 1 && h->gpu && addr >= h->gpu && addr - h->gpu < h->size;
        for (const NvnRange *e = h->ranges; !found && e; e = e->next) {
            found = addr >= e->gpu && addr - e->gpu < e->hi - e->lo;
        }
        if (found) {
            return (h->flags & NVN_POOL_CPU_NO_ACCESS) ? "CPU-no-access"
                   : o2n_nvn_pool_cpu_cached(h->flags) ? "CPU-cached" : "CPU-uncached";
        }
    }
    return "CPU cache mode unknown";
}

void nvn_progress_marker_report(void)
{
    uint32_t pending = 0;
    for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
        if (__atomic_load_n(&g_draw_marker_ring[i].state, __ATOMIC_ACQUIRE) == 2) {
            draw_marker_poll(i, false);
        }
    }
    for (uint32_t qi = 0; qi < NVN_MAX_QUEUES; qi++) {
        replay_observation_log(qi);
        uint64_t first = UINT64_MAX;
        const DrawMarker *unconfirmed = NULL;
        uint32_t unconfirmed_state = 0;
        for (uint32_t i = 0; i < DRAW_MARKER_RING; i++) {
            DrawMarker *m = &g_draw_marker_ring[i];
            uint32_t state = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
            if (m->queue == qi && (state == 1 || state == 2 || state == 4)) {
                pending++;
                if (m->op == O2N_OP_MARKER_BARRIER) {
                    O2N_INFO("stall: NVN queue %u outstanding barrier record %lu flags 0x%lx",
                             qi + 1, (unsigned long)m->record, (unsigned long)m->key);
                } else if (m->op == O2N_OP_MARKER_COUNTER && m->aux != 1) {
                    char what[1024];
                    gpu_addr_describe(m->key, what, sizeof(what));
                    O2N_INFO_LONG("stall: NVN queue %u outstanding counter record %lu destination "
                                  "0x%lx (%s): %s",
                                  qi + 1, (unsigned long)m->record, (unsigned long)m->key,
                                  counter_pool_cache(m->key), what);
                } else if (m->op == O2N_OP_MARKER_COUNTER) {
                    O2N_INFO("stall: NVN queue %u outstanding counter reset record %lu",
                             qi + 1, (unsigned long)m->record);
                }
                if (m->seq < first) {
                    first = m->seq;
                    unconfirmed = m;
                    unconfirmed_state = state;
                }
            }
        }
        uint64_t done_seq = __atomic_load_n(&g_draw_marker_last_seq[qi], __ATOMIC_ACQUIRE);
        if (done_seq || unconfirmed) {
            if (done_seq) {
                uint32_t op = __atomic_load_n(&g_draw_marker_last_op[qi], __ATOMIC_RELAXED);
                uint64_t record = __atomic_load_n(&g_draw_marker_last_record[qi], __ATOMIC_RELAXED);
                uint64_t key = __atomic_load_n(&g_draw_marker_last_key[qi], __ATOMIC_RELAXED);
                uint64_t ticks = __atomic_load_n(&g_draw_marker_last_ticks[qi], __ATOMIC_RELAXED);
                char timestamp[32];
                if (ticks) {
                    snprintf(timestamp, sizeof(timestamp), "%lu ns",
                             (unsigned long)armTicksToNs(ticks));
                } else {
                    snprintf(timestamp, sizeof(timestamp), "unavailable");
                }
                O2N_INFO("stall: NVN markers queue %u: last-passed after report-time polls "
                         "record %lu %s key %016lx; fence-poll timestamp %s",
                         qi + 1, (unsigned long)record, marker_name(op), (unsigned long)key,
                         timestamp);
                draw_details_log(qi, "last-passed", &g_draw_marker_last_draw[qi]);
            } else {
                O2N_INFO("stall: NVN markers queue %u: last-passed none", qi + 1);
            }
            if (unconfirmed && unconfirmed->op) {
                O2N_INFO("stall: NVN markers queue %u: first-unconfirmed record %lu %s (%s)",
                         qi + 1, (unsigned long)unconfirmed->record, marker_name(unconfirmed->op),
                         unconfirmed_state == 1 ? "not submitted" : "GPU fence not passed");
            } else if (unconfirmed) {
                O2N_INFO("stall: NVN markers queue %u: first-unconfirmed record %lu %s key "
                         "%016lx (%s)", qi + 1, (unsigned long)unconfirmed->record,
                         marker_name(0), (unsigned long)unconfirmed->key,
                         unconfirmed_state == 1 ? "not submitted" : "GPU fence not passed");
            } else {
                O2N_INFO("stall: NVN markers queue %u: first-unconfirmed none", qi + 1);
            }
            if (unconfirmed) {
                draw_details_log(qi, "first-unconfirmed", &unconfirmed->draw);
            }
        }
    }
    uint32_t overflow = __atomic_load_n(&g_draw_marker_overflow, __ATOMIC_RELAXED);
    O2N_INFO("stall: NVN draw markers: %u outstanding, %u ring-full marker(s) omitted",
             pending, overflow);
}
