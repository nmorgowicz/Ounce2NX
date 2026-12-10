#include <switch.h>

#include <deko3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/util.h"
#include "nvn_progress.h"
#include "nvn_shader_load.h"
#include "nvn_snap.h"
#include "nvn_snap_state.h"

/* One diagnostic copy of a bound storage buffer (game.ini ssbo_snapshot). The
   buffer is often written by the GPU (a compute pass the game ordered before
   its draw), so the CPU's view of it at record time is not what the draw
   reads. The copy is a command in the draw's own queue, after everything the
   game queued before the draw (its barriers and its waits on other queues'
   fences have already been recorded ahead of it), into a private block. A fence
   with a flush follows it; the bytes are read and the file written only once a
   nonblocking poll of that fence has passed. Nothing waits for the GPU.
   The two full barriers around the copy make this draw wait for the copy
   (once per run), which orders it more strictly than the game did. */


enum { SNAP_OFF, SNAP_ARMED, SNAP_RECORDED, SNAP_SUBMITTED, SNAP_FINISHED };

static struct {
    O2nSsboSnapshot cfg;
    uint32_t state;
    DkMemBlock mem;
    DkFence fence;
    SnapHeader hdr;
    uint32_t dk_errors; /* g_dk_errors when the copy was recorded */
} g_snap;
uint32_t nvn_snap_armed;

void o2n_nvn_set_ssbo_snapshot(const struct O2nSsboSnapshot *s)
{
    g_snap.cfg = *s;
    g_snap.state = s->bytes ? SNAP_ARMED : SNAP_OFF;
    __atomic_store_n(&nvn_snap_armed, g_snap.state == SNAP_ARMED, __ATOMIC_RELAXED);
    if (s->bytes) {
        /* A file from an earlier run must not pass for this run's. */
        char path[O2N_PATH_MAX];
        snprintf(path, sizeof(path), "%s/ssbo-snapshot.bin", o2n_log_dir());
        remove(path);
    }
}

static void snap_give_up(const char *why)
{
    O2N_ERR("NVN: ssbo_snapshot of shader %016lx: %s; no snapshot is written",
            (unsigned long)g_snap.cfg.key, why);
    g_snap.state = SNAP_FINISHED;
    __atomic_store_n(&nvn_snap_armed, 0, __ATOMIC_RELAXED);
}

void nvn_snap_record(NvnQueueHost *q)
{
    const O2nSsboSnapshot *c = &g_snap.cfg;
    if (g_snap.state != SNAP_ARMED || g_presents_seen < c->after ||
        !nvn_prog_has(&q->rs, c->key)) {
        return;
    }
    uint64_t addr = q->rs.ssbo[c->stage][c->slot][0], bound = q->rs.ssbo[c->stage][c->slot][1];
    uint32_t n = nvn_snap_bytes(bound, c->bytes);
    if (!addr || !n) {
        return; /* this draw has no such buffer bound: wait for the next one */
    }
    if (!g_snap.mem) {
        DkMemBlockMaker mm;
        dkMemBlockMakerDefaults(&mm, g_nvn.dev, (c->bytes + DK_MEMBLOCK_ALIGNMENT - 1) &
                                                    ~(DK_MEMBLOCK_ALIGNMENT - 1u));
        mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        g_snap.mem = o2n_nvn_memblock(&mm);
        if (!g_snap.mem) {
            snap_give_up("no staging memory block");
            return;
        }
    }
    DkCmdBuf cb = q->cb;
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    dkCmdBufCopyBuffer(cb, addr, dkMemBlockGetGpuAddr(g_snap.mem), n);
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    dkCmdBufSignalFence(cb, &g_snap.fence, true);
    g_snap.dk_errors = __atomic_load_n(&g_dk_errors, __ATOMIC_RELAXED);
    g_snap.hdr = (SnapHeader){.key = c->key,
                              .gpu_addr = addr,
                              .bound_size = bound,
                              .present = g_presents_seen,
                              .record = q->records,
                              .stage = c->stage,
                              .slot = c->slot,
                              .captured = n,
                              .requested = c->bytes,
                              .queue = (uint32_t)(q - g_nvn.queues) + 1};
    memcpy(g_snap.hdr.magic, "O2NSNAP1", 8);
    g_snap.state = SNAP_RECORDED;
    __atomic_store_n(&nvn_snap_armed, 0, __ATOMIC_RELAXED);
    O2N_INFO("NVN: ssbo_snapshot: copy of %u of %u requested bytes (buffer bound size %lu) from "
             "0x%lx recorded before the draw of shader %016lx on queue %u at present %lu, record "
             "%lu; waiting for the GPU",
             n, c->bytes, (unsigned long)bound, (unsigned long)addr, (unsigned long)c->key,
             g_snap.hdr.queue, (unsigned long)g_snap.hdr.present, (unsigned long)q->records);
}

void nvn_snap_submitted(NvnQueueHost *q)
{
    if (g_snap.state == SNAP_RECORDED && g_snap.hdr.queue == (uint32_t)(q - g_nvn.queues) + 1) {
        g_snap.state = SNAP_SUBMITTED;
    }
}

void nvn_snap_queue_reset(uint32_t qi)
{
    if ((g_snap.state == SNAP_RECORDED || g_snap.state == SNAP_SUBMITTED) &&
        g_snap.hdr.queue == qi + 1) {
        snap_give_up("the queue was closed before the GPU finished the copy");
    }
}

/* Any game queue in an error state, or a deko3d error since the copy was
   recorded. The channel is shared, so a failure on another queue counts. */
static bool snap_error(void)
{
    if (__atomic_load_n(&g_dk_errors, __ATOMIC_RELAXED) != g_snap.dk_errors) {
        return true;
    }
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        NvnQueueHost *q = &g_nvn.queues[i];
        if (__atomic_load_n(&q->used, __ATOMIC_ACQUIRE) &&
            (__atomic_load_n(&q->in_error, __ATOMIC_ACQUIRE) || dkQueueIsInErrorState(q->q))) {
            return true;
        }
    }
    return false;
}

void nvn_snap_poll(void)
{
    if (g_snap.state != SNAP_SUBMITTED) {
        return;
    }
    bool before = snap_error();
    bool passed = !before && dkFenceWait(&g_snap.fence, 0) == DkResult_Success;
    SnapVerdict v = nvn_snap_verdict(before, passed, passed && snap_error());
    if (v == SNAP_PENDING) {
        return;
    }
    if (v == SNAP_QUEUE_ERROR) {
        snap_give_up("a GPU queue is in an error state, so the copy's fence proves nothing");
        return;
    }
    g_snap.state = SNAP_FINISHED;
    const SnapHeader *h = &g_snap.hdr;
    /* The staging block is CPU uncached: the CPU reads memory, which the
       fence's flush brought up to date. */
    const volatile uint32_t *w = dkMemBlockGetCpuAddr(g_snap.mem);
    uint32_t words = h->captured / 4, nonzero = 0, first = 0, bits = 0, max = 0;
    uint32_t *copy = malloc(h->captured);
    if (!copy) {
        O2N_ERR("NVN: ssbo_snapshot: the GPU finished the copy, but there is no memory to "
                "write it out; no snapshot is written");
        return;
    }
    for (uint32_t i = 0; i < words; i++) {
        uint32_t x = w[i];
        copy[i] = x;
        if (x) {
            first = nonzero ? first : i;
            nonzero++;
            bits |= x;
            max = x > max ? x : max;
        }
    }
    char path[O2N_PATH_MAX], tmp[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/ssbo-snapshot.bin", o2n_log_dir());
    snprintf(tmp, sizeof(tmp), "%s/ssbo-snapshot.tmp", o2n_log_dir());
    bool ok = nvn_snap_write(tmp, path, h, copy);
    free(copy);
    if (!ok) {
        O2N_ERR("NVN: ssbo_snapshot: the GPU finished the copy, but %s could not be written "
                "whole; no snapshot file is left",
                path);
        return;
    }
    O2N_INFO("NVN: ssbo_snapshot: the GPU finished the copy; %u bytes (%u words, %u nonzero, "
             "first nonzero word %u, OR of all words 0x%08x, largest 0x%08x) written to %s",
             h->captured, words, nonzero, first, bits, max, path);
}
