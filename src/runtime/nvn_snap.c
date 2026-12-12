#include <switch.h>

#include <deko3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/diagfile.h"
#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/nvn_fmt.h"
#include "o2n/util.h"
#include "nvn_drawdump.h"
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


enum { SNAP_OFF, SNAP_ARMED, SNAP_RECORDED, SNAP_SUBMITTED, SNAP_FINISHED, SNAP_WRITING };

static struct {
    O2nSsboSnapshot cfg;
    uint32_t state, words, nonzero, first, bits, max;
    DkMemBlock mem;
    DkFence fence;
    SnapHeader hdr;
    uint32_t dk_errors; /* g_dk_errors when the copy was recorded */
    uint32_t *copy;
    O2nDiagFile file;
    O2nDiagSeg seg[2];
} g_snap;
uint32_t nvn_snap_armed;

void o2n_nvn_set_ssbo_snapshot(const struct O2nSsboSnapshot *s)
{
    g_snap.cfg = *s;
    g_snap.state = s->bytes ? SNAP_ARMED : SNAP_OFF;
    if (g_snap.state == SNAP_ARMED) {
        __atomic_fetch_or(&nvn_snap_armed, NVN_SNAP_SSBO, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_and(&nvn_snap_armed, ~NVN_SNAP_SSBO, __ATOMIC_RELAXED);
    }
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
    __atomic_fetch_and(&nvn_snap_armed, ~NVN_SNAP_SSBO, __ATOMIC_RELAXED);
}

static void ssbo_record(NvnQueueHost *q)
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
    if (o2n_nvn_space_gone(addr, n)) {
        snap_give_up("the buffer's GPU source range was unmapped");
        return;
    }
    const uint8_t *cpu = o2n_nvn_gpu_to_cpu(addr, n);
    if (cpu && o2n_nvn_uncommitted((uint64_t)(uintptr_t)cpu, n)) {
        snap_give_up("the buffer's source memory was given back or not committed");
        return;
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
    __atomic_fetch_and(&nvn_snap_armed, ~NVN_SNAP_SSBO, __ATOMIC_RELAXED);
    O2N_INFO("NVN: ssbo_snapshot: copy of %u of %u requested bytes (buffer bound size %lu) from "
             "0x%lx recorded before the draw of shader %016lx on queue %u at present %lu, record "
             "%lu; waiting for the GPU",
             n, c->bytes, (unsigned long)bound, (unsigned long)addr, (unsigned long)c->key,
             g_snap.hdr.queue, (unsigned long)g_snap.hdr.present, (unsigned long)q->records);
}

static void ssbo_submitted(NvnQueueHost *q)
{
    if (g_snap.state == SNAP_RECORDED && g_snap.hdr.queue == (uint32_t)(q - g_nvn.queues) + 1) {
        g_snap.state = SNAP_SUBMITTED;
    }
}

static void ssbo_queue_reset(uint32_t qi)
{
    if ((g_snap.state == SNAP_RECORDED || g_snap.state == SNAP_SUBMITTED) &&
        g_snap.hdr.queue == qi + 1) {
        snap_give_up("the queue was closed before the GPU finished the copy");
    }
}

/* Any game queue in an error state, or a deko3d error since `since` (the
   count when the copies were recorded). The channel is shared, so a failure
   on another queue counts. */
static bool snap_error(uint32_t since)
{
    if (__atomic_load_n(&g_dk_errors, __ATOMIC_RELAXED) != since) {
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

static void ssbo_done(O2nDiagFile *d, bool ok)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s/ssbo-snapshot.bin", o2n_log_dir());
    if (ok) {
        ok = rename(d->path, path) == 0;
    }
    if (!ok) {
        remove(d->path);
        remove(path);
        O2N_ERR("NVN: ssbo_snapshot: the GPU finished the copy, but %s could not be written "
                "whole; no snapshot file is left",
                path);
    } else {
        O2N_INFO("NVN: ssbo_snapshot: the GPU finished the copy; %u bytes (%u words, %u nonzero, "
                 "first nonzero word %u, OR of all words 0x%08x, largest 0x%08x) written to %s",
                 g_snap.hdr.captured, g_snap.words, g_snap.nonzero, g_snap.first, g_snap.bits,
                 g_snap.max, path);
    }
}

static void ssbo_poll(void)
{
    if (g_snap.state == SNAP_WRITING) {
        if (!o2n_diagfile_busy(&g_snap.file)) {
            free(g_snap.copy);
            g_snap.copy = NULL;
            g_snap.state = SNAP_FINISHED;
        }
        return;
    }
    if (g_snap.state != SNAP_SUBMITTED) {
        return;
    }
    bool before = snap_error(g_snap.dk_errors);
    bool passed = !before && dkFenceWait(&g_snap.fence, 0) == DkResult_Success;
    SnapVerdict v = nvn_snap_verdict(before, passed, passed && snap_error(g_snap.dk_errors));
    if (v == SNAP_PENDING) {
        return;
    }
    if (v == SNAP_QUEUE_ERROR) {
        snap_give_up("a GPU queue is in an error state, so the copy's fence proves nothing");
        return;
    }
    const SnapHeader *h = &g_snap.hdr;
    /* The staging block is CPU uncached: the CPU reads memory, which the
       fence's flush brought up to date. */
    const volatile uint32_t *w = dkMemBlockGetCpuAddr(g_snap.mem);
    g_snap.words = h->captured / 4;
    g_snap.nonzero = g_snap.first = g_snap.bits = g_snap.max = 0;
    g_snap.copy = malloc(h->captured);
    if (!g_snap.copy) {
        O2N_ERR("NVN: ssbo_snapshot: the GPU finished the copy, but there is no memory to "
                "write it out; no snapshot is written");
        g_snap.state = SNAP_FINISHED;
        return;
    }
    for (uint32_t i = 0; i < g_snap.words; i++) {
        uint32_t x = w[i];
        g_snap.copy[i] = x;
        if (x) {
            g_snap.first = g_snap.nonzero ? g_snap.first : i;
            g_snap.nonzero++;
            g_snap.bits |= x;
            g_snap.max = x > g_snap.max ? x : g_snap.max;
        }
    }
    O2nDiagFile *d = &g_snap.file;
    snprintf(d->path, sizeof(d->path), "%s/ssbo-snapshot.tmp", o2n_log_dir());
    g_snap.seg[0] = (O2nDiagSeg){h, sizeof(*h)};
    g_snap.seg[1] = (O2nDiagSeg){g_snap.copy, h->captured};
    d->size = sizeof(*h) + h->captured;
    d->fill = NULL;
    d->segs = g_snap.seg;
    d->nsegs = 2;
    d->done = ssbo_done;
    d->ctx = NULL;
    if (!o2n_diagfile_post(d)) {
        free(g_snap.copy);
        g_snap.copy = NULL;
        O2N_ERR("NVN: ssbo_snapshot: the diagnostic file queue is full; no snapshot is written");
        g_snap.state = SNAP_FINISHED;
        return;
    }
    g_snap.state = SNAP_WRITING;
}

/* --- target snapshots ----------------------------------------------------
 *
 * game.ini target_snapshot, up to O2N_TARGET_SNAPSHOT_MAX shader keys, each
 * armed at start, from a present on, or once both sticks are pressed in.
 * While one is armed, every render target bound since the last present is
 * noted (texture slot, its view, which texture held the slot then). Just
 * before the next draw whose program has an armed key, the draw's queue
 * gets GPU copies of those targets and of the draw's bound uniform buffers;
 * just after that draw, copies of its colour targets. Each key is taken
 * once, into logs/target-snapshot-<key>.bin. The targets a fullscreen pass
 * samples through bindless handles were all drawn earlier in the frame, so
 * their handles need no resolving.
 *
 * Every surface copy is deko3d's dkCmdBufCopyImageToBuffer without flags,
 * which deko3d does with the copy engine (BlitCopyEngine): a byte copy that
 * reads the image through its own GPU mapping, and so its page kind,
 * converts the block-linear layout to packed linear rows, and does not
 * look at the format beyond its bytes per texel. That is valid for depth
 * and stencil formats as for colour: the pass readback copies depth
 * targets this way, and the self-test copies a DEPTH24_STENCIL8 texture to
 * a buffer at every start. The 2D engine (which would need the format, and
 * which a flip flag selects) is not used. The CPU never reads tiled depth.
 *
 * As with the storage buffer snapshot, the copies are ordered by full
 * barriers around them (the draw waits for them, once per run), a fence with
 * a flush follows the copies after the draw, and the file is written at a
 * present once a nonblocking poll of that fence has passed. */
#define TS_SEEN 64u               /* targets noted in a frame (the newest kept) */
#define TS_SURF_MAX 32u           /* surfaces one snapshot copies */
#define TS_BYTES_MAX (128u << 20) /* bytes one snapshot copies */
#define TS_BYTES_LIVE (256u << 20) /* staging bytes of all snapshots not yet written */
#define TS_UBO_MAX (64u << 10)    /* bytes of one uniform buffer */
#define TS_UBO_STAGES 5u          /* NVN's graphics stages */
#define TS_ENT_MAX (TS_SEEN + 9u + TS_UBO_STAGES * 16u)
#define TS_ALIGN 256u             /* each copy's offset in the staging block */
#define TS_CHUNK (1u << 20)       /* bytes read from the staging block at a time */

enum { TS_OFF, TS_WAIT, TS_ARMED, TS_PRE, TS_RECORDED, TS_SUBMITTED, TS_ABANDONED, TS_FINISHED,
       TS_WRITING };

typedef struct {
    uint64_t nan, inf, nan_texels, first_nan, last_nan;
} TsScan;

typedef struct {
    RecTarget t;
    uint32_t gen;  /* the slot's texture when it was bound (NvnTexHost gen) */
    uint32_t role; /* colour index or TS_ROLE_DEPTH */
    uint64_t seq;  /* when it was last bound */
} TsSeen;

typedef struct {
    TsEntry e;
    DkImageView v;
    uint64_t off; /* in the staging block */
    uint64_t source, source_size; /* GPU address range read by the copy */
} TsEnt;

typedef struct {
    O2nTargetSnapshot cfg;
    uint32_t state, queue, nent, dk_errors;
    uint64_t size, data_size; /* staging block, captured payload */
    DkMemBlock mem;
    DkFence fence;
    TsFileHeader hdr;
    TsEnt ent[TS_ENT_MAX];
    TsScan scan[TS_ENT_MAX];
    O2nDiagFile file;
    O2nDiagSeg seg[1 + 2 * TS_ENT_MAX];
} TsSnap;

static TsSnap g_ts[O2N_TARGET_SNAPSHOT_MAX];
static uint32_t g_ts_n;
static uint64_t g_ts_live; /* bytes in staging blocks not freed yet */
static uint8_t g_ts_pad_told;
/* The render targets bound since the last present. */
static struct {
    uint64_t seq;
    uint32_t n, dropped;
    TsSeen e[TS_SEEN];
} g_seen;

static struct {
    DkImageView view;
    uint32_t width, height;
} g_ts_debug[NVN_MAX_QUEUES];

void nvn_snap_debug_attachment(NvnQueueHost *q, const DkImageView *view, uint32_t width,
                               uint32_t height)
{
    size_t qi = (size_t)(q - g_nvn.queues);
    if (view) {
        g_ts_debug[qi].view = *view;
        g_ts_debug[qi].width = width;
        g_ts_debug[qi].height = height;
    } else {
        g_ts_debug[qi].width = 0;
    }
}

/* nvn_snap_armed's target bits from the snapshots' states. */
static void ts_bits(void)
{
    uint32_t set = 0;
    for (uint32_t i = 0; i < g_ts_n; i++) {
        set |= g_ts[i].state == TS_ARMED ? NVN_SNAP_TARGETS : 0;
        set |= g_ts[i].state == TS_PRE ? NVN_SNAP_AFTER : 0;
    }
    __atomic_fetch_or(&nvn_snap_armed, set, __ATOMIC_RELAXED);
    __atomic_fetch_and(&nvn_snap_armed, ~((NVN_SNAP_TARGETS | NVN_SNAP_AFTER) & ~set),
                       __ATOMIC_RELAXED);
}

static void ts_path(const TsSnap *s, char *out, size_t n, const char *ext)
{
    snprintf(out, n, "%s/target-snapshot-%016lx.%s", o2n_log_dir(), (unsigned long)s->cfg.key,
             ext);
}

void o2n_nvn_set_target_snapshot(const O2nTargetSnapshot *s, uint32_t n)
{
    g_ts_n = n < O2N_TARGET_SNAPSHOT_MAX ? n : O2N_TARGET_SNAPSHOT_MAX;
    for (uint32_t i = 0; i < g_ts_n; i++) {
        TsSnap *t = &g_ts[i];
        t->cfg = s[i];
        t->state = s[i].sticks || s[i].after ? TS_WAIT : TS_ARMED;
        char path[O2N_PATH_MAX];
        ts_path(t, path, sizeof(path), "bin");
        remove(path); /* a file from an earlier run must not pass for this run's */
    }
    g_seen.n = 0;
    ts_bits();
}

static void ts_release(TsSnap *s)
{
    if (s->mem) {
        dkMemBlockDestroy(s->mem);
        s->mem = NULL;
        g_ts_live -= s->size;
    }
    s->state = TS_FINISHED;
    ts_bits();
}

static void ts_give_up(TsSnap *s, const char *why)
{
    O2N_ERR("NVN: target_snapshot of shader %016lx: %s; no snapshot is written",
            (unsigned long)s->cfg.key, why);
    ts_release(s);
}

static void ts_abandon(TsSnap *s, const char *why)
{
    O2N_ERR("NVN: target_snapshot of shader %016lx: %s; staging memory held until queue teardown",
            (unsigned long)s->cfg.key, why);
    s->state = TS_ABANDONED;
    ts_bits();
}

static void ts_note(const RecTarget *t, uint32_t role)
{
    const NvnTexHost *h = nvn_tex_host(t->tex);
    uint32_t gen = h ? h->gen : 0;
    uint64_t seq = ++g_seen.seq;
    uint32_t oldest = 0;
    for (uint32_t i = 0; i < g_seen.n; i++) {
        TsSeen *s = &g_seen.e[i];
        if (s->t.tex == t->tex && s->gen == gen && !memcmp(&s->t.view, &t->view, sizeof(t->view))) {
            s->role = role;
            s->seq = seq;
            return;
        }
        if (s->seq < g_seen.e[oldest].seq) {
            oldest = i;
        }
    }
    TsSeen e = {*t, gen, role, seq};
    if (g_seen.n < TS_SEEN) {
        g_seen.e[g_seen.n++] = e;
    } else {
        g_seen.e[oldest] = e;
        g_seen.dropped++;
    }
}

void nvn_snap_track(const RecRenderTargets *r)
{
    uint32_t n = r->ncolor < 8 ? r->ncolor : 8;
    for (uint32_t i = 0; i <= n; i++) {
        const RecTarget *t = i < n ? &r->color[i] : &r->depth;
        if (t->tex) {
            ts_note(t, i < n ? i : TS_ROLE_DEPTH);
        }
    }
}

static uint64_t ts_align(uint64_t n)
{
    return (n + TS_ALIGN - 1) & ~(uint64_t)(TS_ALIGN - 1);
}

/* Plans the copy of one surface into x: its header, its view, its place in
   the staging block (*total, at most limit bytes), or why it is skipped. */
static void ts_surface(TsEnt *x, uint32_t kind, const RecTarget *t, uint32_t gen, uint32_t role,
                       uint32_t *surfaces, uint64_t *total, uint64_t limit)
{
    memset(x, 0, sizeof(*x));
    TsEntry *e = &x->e;
    e->kind = kind;
    e->tex = t->tex;
    e->role = role;
    e->layers = 1;
    const NvnTexHost *h = nvn_tex_host(t->tex);
    if (!h || !h->ok || h->gen != gen) {
        e->skipped = TS_SKIP_GONE;
        return;
    }
    e->nvn_format = (t->view.set & NVN_VIEW_FORMAT) ? t->view.format : h->format;
    x->source = tex_img_gpu(h);
    x->source_size = h->ibytes;
    if (o2n_nvn_space_gone(x->source, x->source_size) ||
        o2n_nvn_space_gone(h->gpu, h->bytes)) {
        e->skipped = TS_SKIP_UNMAPPED;
        return;
    }
    if (h->pool && h->pool <= NVN_MAX_POOLS && h->poff >= 0) {
        const NvnPoolHost *p = &g_nvn.pools[h->pool - 1];
        if (p->used && p->cpu &&
            o2n_nvn_uncommitted((uint64_t)(uintptr_t)p->cpu + (uint64_t)h->poff,
                                h->bytes)) {
            e->skipped = TS_SKIP_UNCOMMITTED;
            return;
        }
    }
    e->gpu = h->gpu;
    if (h->buffer) {
        e->skipped = TS_SKIP_BUFFER;
        return;
    }
    if (h->samples > 1) {
        e->skipped = TS_SKIP_MS;
        return;
    }
    if (h->target == NVN_TARGET_3D) {
        e->skipped = TS_SKIP_3D;
        return;
    }
    if (!target_view(t, &x->v)) {
        e->skipped = TS_SKIP_VIEW;
        return;
    }
    const O2nNvnFormat *f = o2n_nvn_format(h->format);
    uint32_t dk = x->v.format ? (uint32_t)x->v.format : (f ? f->image : 0);
    uint32_t bw = 0, bh = 0, bpp = dk ? o2n_dk_format_block(dk, &bw, &bh) : 0;
    if (!bpp || bw != 1 || bh != 1) {
        e->skipped = TS_SKIP_FORMAT;
        return;
    }
    uint32_t w = h->width >> x->v.mipLevelOffset, ht = h->height >> x->v.mipLevelOffset;
    e->dk_format = dk;
    e->width = w ? w : 1;
    e->height = ht ? ht : 1;
    e->level = x->v.mipLevelOffset;
    e->layer = x->v.layerOffset;
    e->bpp = bpp;
    e->row_bytes = e->width * bpp;
    uint64_t bytes = (uint64_t)e->row_bytes * e->height;
    if (*surfaces >= TS_SURF_MAX) {
        e->skipped = TS_SKIP_COUNT;
        return;
    }
    if (*total + bytes > limit) {
        e->skipped = TS_SKIP_BYTES;
        return;
    }
    x->off = *total;
    e->bytes = bytes;
    *total += ts_align(bytes);
    (*surfaces)++;
}

static const char *ts_kind_name(uint32_t kind)
{
    return kind == TS_BEFORE ? "before" : kind == TS_AFTER ? "after" : "uniform";
}

static const char *ts_skip_name(uint32_t why)
{
    static const char *const k[] = {"taken",
                                    "its slot holds another texture now",
                                    "no image view of the bound level and layer",
                                    "multisampled",
                                    "a 3D texture",
                                    "no per-texel format",
                                    "past the limit of 32 surfaces",
                                    "past the byte limit (128 MiB a snapshot, 256 MiB in flight)",
                                    "a texel buffer",
                                    "its GPU source range was unmapped",
                                    "its source memory was given back or not committed"};
    return why < sizeof(k) / sizeof(k[0]) ? k[why] : "?";
}

static void ts_role_name(const TsEntry *e, char *out, size_t n)
{
    if (e->kind == TS_AFTER && !e->tex && e->role == 1) {
        snprintf(out, n, "debug colour 1");
    } else if (e->role == TS_ROLE_DEPTH) {
        snprintf(out, n, "depth/stencil");
    } else {
        snprintf(out, n, "colour %u", e->role);
    }
}

static void ts_log_surface(uint64_t key, const TsEntry *e)
{
    char role[24];
    ts_role_name(e, role, sizeof(role));
    if (e->skipped) {
        O2N_INFO("NVN: target_snapshot %016lx: %s: texture %u (%s, NVN format 0x%x) skipped: %s",
                 (unsigned long)key, ts_kind_name(e->kind), e->tex, role, e->nvn_format,
                 ts_skip_name(e->skipped));
        return;
    }
    O2N_INFO("NVN: target_snapshot %016lx: %s: texture %u (%s) %ux%u level %u layer %u, NVN "
             "format 0x%x (deko3d format %u, %u bytes per texel), %lu KiB",
             (unsigned long)key, ts_kind_name(e->kind), e->tex, role, e->width, e->height,
             e->level, e->layer, e->nvn_format, e->dk_format, e->bpp,
             (unsigned long)(e->bytes >> 10));
}

static void ts_copy_surface(DkCmdBuf cb, const TsEnt *x, DkGpuAddr base)
{
    /* The view already starts at the bound level and layer. */
    const DkImageRect r = {0, 0, 0, x->e.width, x->e.height, 1};
    const DkCopyBuf d = {base + x->off, 0, 0}; /* packed rows */
    dkCmdBufCopyImageToBuffer(cb, &x->v, &r, &d, 0);
}

static void ts_record(TsSnap *s, NvnQueueHost *q)
{
    const NvnReplayState *rs = &q->rs;
    const uint64_t key = s->cfg.key;
    uint64_t room = g_ts_live < TS_BYTES_LIVE ? TS_BYTES_LIVE - g_ts_live : 0;
    uint64_t limit = room < TS_BYTES_MAX ? room : TS_BYTES_MAX;
    uint32_t surfaces = 0, nent = 0, after = 0, ubos = 0;
    uint64_t total = 0;
    /* The draw's own colour targets after it, planned first so the limits
       leave room for them. */
    if (rs->have_rt) {
        const RecRenderTargets *r = &rs->last_rt;
        for (uint32_t i = 0; i < r->ncolor && i < 8; i++) {
            const RecTarget *t = &r->color[i];
            const NvnTexHost *h = t->tex ? nvn_tex_host(t->tex) : NULL;
            if (h) {
                ts_surface(&s->ent[nent++], TS_AFTER, t, h->gen, i, &surfaces, &total, limit);
                after += !s->ent[nent - 1].e.skipped;
            }
        }
    }
    size_t qi = (size_t)(q - g_nvn.queues);
    if (g_ts_debug[qi].width) {
        TsEnt *x = &s->ent[nent++];
        memset(x, 0, sizeof(*x));
        x->v = g_ts_debug[qi].view;
        x->e = (TsEntry){.kind = TS_AFTER,
                         .role = 1,
                         .nvn_format = 0x29,
                         .dk_format = DkImageFormat_RGBA16_Float,
                         .width = g_ts_debug[qi].width,
                         .height = g_ts_debug[qi].height,
                         .layers = 1,
                         .bpp = 8,
                         .row_bytes = g_ts_debug[qi].width * 8};
        uint64_t bytes = (uint64_t)x->e.row_bytes * x->e.height;
        if (surfaces >= TS_SURF_MAX) {
            x->e.skipped = TS_SKIP_COUNT;
        } else if (total + bytes > limit) {
            x->e.skipped = TS_SKIP_BYTES;
        } else {
            x->off = total;
            x->e.bytes = bytes;
            total += ts_align(bytes);
            surfaces++;
            after++;
        }
    }
    /* The frame's targets before it, the ones bound last first. */
    uint8_t order[TS_SEEN];
    for (uint32_t i = 0; i < g_seen.n; i++) {
        uint32_t j = i;
        for (; j && g_seen.e[order[j - 1]].seq < g_seen.e[i].seq; j--) {
            order[j] = order[j - 1];
        }
        order[j] = (uint8_t)i;
    }
    for (uint32_t i = 0; i < g_seen.n; i++) {
        const TsSeen *e = &g_seen.e[order[i]];
        ts_surface(&s->ent[nent++], TS_BEFORE, &e->t, e->gen, e->role, &surfaces, &total, limit);
    }
    uint32_t before = surfaces - after;
    /* The draw's uniform buffers before it. */
    char ubo_text[512];
    size_t ul = 0;
    ubo_text[0] = 0;
    for (uint32_t st = 0; st < TS_UBO_STAGES; st++) {
        for (uint32_t sl = 0; sl < 16; sl++) {
            uint64_t addr = rs->ubo[st][sl][0];
            uint32_t n = nvn_snap_bytes(rs->ubo[st][sl][1], TS_UBO_MAX);
            if (!addr || !n) {
                continue;
            }
            TsEnt *x = &s->ent[nent++];
            memset(x, 0, sizeof(*x));
            x->e = (TsEntry){.kind = TS_UBO,
                             .role = st,
                             .slot = sl,
                             .width = n,
                             .height = 1,
                             .layers = 1,
                             .bpp = 1,
                             .row_bytes = n,
                             .gpu = addr};
            x->source = addr;
            x->source_size = n;
            if (o2n_nvn_space_gone(addr, n)) {
                x->e.skipped = TS_SKIP_UNMAPPED;
                continue;
            }
            const uint8_t *cpu = o2n_nvn_gpu_to_cpu(addr, n);
            if (cpu && o2n_nvn_uncommitted((uint64_t)(uintptr_t)cpu, n)) {
                x->e.skipped = TS_SKIP_UNCOMMITTED;
                continue;
            }
            if (total + n > limit) {
                x->e.skipped = TS_SKIP_BYTES;
                continue;
            }
            x->off = total;
            x->e.bytes = n;
            total += ts_align(n);
            ubos++;
            if (ul < sizeof(ubo_text)) {
                int k = snprintf(ubo_text + ul, sizeof(ubo_text) - ul,
                                 "%sstage %u slot %u (%u bytes)", ul ? ", " : "", st, sl, n);
                ul += k > 0 ? (size_t)k : 0;
            }
        }
    }
    s->nent = nent;
    DkMemBlockMaker mm;
    s->size = (total + DK_MEMBLOCK_ALIGNMENT - 1) & ~(uint64_t)(DK_MEMBLOCK_ALIGNMENT - 1);
    s->size = s->size ? s->size : DK_MEMBLOCK_ALIGNMENT;
    dkMemBlockMakerDefaults(&mm, g_nvn.dev, (uint32_t)s->size);
    mm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    s->mem = o2n_nvn_memblock(&mm);
    if (!s->mem) {
        O2N_ERR("NVN: target_snapshot %016lx: no staging memory block of %lu KiB",
                (unsigned long)key, (unsigned long)(s->size >> 10));
        ts_give_up(s, "no staging memory block");
        return;
    }
    g_ts_live += s->size;
    DkCmdBuf cb = q->cb;
    DkGpuAddr base = dkMemBlockGetGpuAddr(s->mem);
    /* The copies read what the work before them wrote; the draw must not
       write before they read. */
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    for (uint32_t i = 0; i < nent; i++) {
        const TsEnt *x = &s->ent[i];
        if (x->e.skipped || !x->e.bytes) {
            continue;
        }
        if (x->e.kind == TS_BEFORE) {
            ts_copy_surface(cb, x, base);
        } else if (x->e.kind == TS_UBO) {
            dkCmdBufCopyBuffer(cb, x->e.gpu, base + x->off, (uint32_t)x->e.bytes);
        }
    }
    dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    s->dk_errors = __atomic_load_n(&g_dk_errors, __ATOMIC_RELAXED);
    s->queue = (uint32_t)(q - g_nvn.queues) + 1;
    s->hdr = (TsFileHeader){.key = key,
                            .present = g_presents_seen,
                            .record = q->records,
                            .queue = s->queue,
                            .count = nent,
                            .entry_size = sizeof(TsEntry),
                            .seen = g_seen.n};
    memcpy(s->hdr.magic, "O2NTSNP1", 8);
    s->state = TS_PRE;
    O2N_INFO("NVN: target_snapshot %016lx: before the draw on queue %u at present %lu, record "
             "%lu: %u render targets bound earlier in the frame (%u older ones not kept); "
             "copies of %u surfaces and %u uniform buffers (%lu KiB in all) recorded, %u "
             "entries skipped; %u colour targets of the draw are copied after it",
             (unsigned long)key, s->queue, (unsigned long)s->hdr.present,
             (unsigned long)q->records, g_seen.n, g_seen.dropped, before, ubos,
             (unsigned long)(total >> 10), nent - surfaces - ubos, after);
    for (uint32_t i = 0; i < nent; i++) {
        const TsEntry *e = &s->ent[i].e;
        if (e->kind != TS_UBO) {
            ts_log_surface(key, e);
        } else if (e->skipped) {
            O2N_INFO("NVN: target_snapshot %016lx: uniform buffer at stage %u slot %u skipped: %s",
                     (unsigned long)key, e->role, e->slot, ts_skip_name(e->skipped));
        }
    }
    if (ubos) {
        O2N_INFO("NVN: target_snapshot %016lx: uniform buffers copied: %s%s", (unsigned long)key,
                 ubo_text, ul >= sizeof(ubo_text) ? " ..." : "");
    }
}

void nvn_snap_record(NvnQueueHost *q)
{
    uint32_t armed = __atomic_load_n(&nvn_snap_armed, __ATOMIC_RELAXED);
    if (armed & NVN_SNAP_SSBO) {
        ssbo_record(q);
    }
    if (armed & NVN_SNAP_TARGETS) {
        for (uint32_t i = 0; i < g_ts_n; i++) {
            if (g_ts[i].state == TS_ARMED && nvn_prog_has(&q->rs, g_ts[i].cfg.key)) {
                ts_record(&g_ts[i], q);
            }
        }
        ts_bits();
    }
}

void nvn_snap_after(NvnQueueHost *q)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues) + 1;
    for (uint32_t i = 0; i < g_ts_n; i++) {
        TsSnap *s = &g_ts[i];
        if (s->state != TS_PRE || s->queue != qi) {
            continue;
        }
        DkCmdBuf cb = q->cb;
        DkGpuAddr base = dkMemBlockGetGpuAddr(s->mem);
        uint32_t n = 0;
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
        for (uint32_t k = 0; k < s->nent; k++) {
            const TsEnt *x = &s->ent[k];
            if (x->e.kind == TS_AFTER && !x->e.skipped) {
                ts_copy_surface(cb, x, base);
                n++;
            }
        }
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufSignalFence(cb, &s->fence, true);
        s->state = TS_RECORDED;
        O2N_INFO("NVN: target_snapshot %016lx: %u colour targets copied after the draw; waiting "
                 "for the GPU",
                 (unsigned long)s->cfg.key, n);
    }
    ts_bits();
}

void nvn_snap_fault(DkQueue queue, uint64_t address)
{
    if ((g_snap.state == SNAP_RECORDED || g_snap.state == SNAP_SUBMITTED) &&
        g_snap.hdr.queue && g_nvn.queues[g_snap.hdr.queue - 1].q == queue) {
        const SnapHeader *h = &g_snap.hdr;
        O2N_ERR("NVN: ssbo_snapshot %016lx: queue %u record %lu source 0x%lx+0x%x%s",
                (unsigned long)h->key, h->queue, (unsigned long)h->record,
                (unsigned long)h->gpu_addr, h->captured,
                address >= h->gpu_addr && address - h->gpu_addr < h->captured
                    ? " contains fault" : "");
    }
    for (uint32_t i = 0; i < g_ts_n; i++) {
        const TsSnap *s = &g_ts[i];
        if ((s->state != TS_PRE && s->state != TS_RECORDED && s->state != TS_SUBMITTED) ||
            !s->queue || g_nvn.queues[s->queue - 1].q != queue) {
            continue;
        }
        O2N_ERR("NVN: target_snapshot %016lx: queue %u record %lu sources in flight:",
                (unsigned long)s->cfg.key, s->queue, (unsigned long)s->hdr.record);
        for (uint32_t j = 0; j < s->nent; j++) {
            const TsEnt *x = &s->ent[j];
            if (x->e.skipped || !x->e.bytes) {
                continue;
            }
            O2N_ERR("NVN:   %s texture %u stage %u slot %u source 0x%lx+0x%lx%s",
                    ts_kind_name(x->e.kind), x->e.tex, x->e.role, x->e.slot,
                    (unsigned long)x->source, (unsigned long)x->source_size,
                    address >= x->source && address - x->source < x->source_size
                        ? " contains fault" : "");
        }
    }
}

void nvn_snap_submitted(NvnQueueHost *q)
{
    ssbo_submitted(q);
    uint32_t qi = (uint32_t)(q - g_nvn.queues) + 1;
    for (uint32_t i = 0; i < g_ts_n; i++) {
        TsSnap *s = &g_ts[i];
        if (s->queue != qi) {
            continue;
        }
        if (s->state == TS_RECORDED) {
            s->state = TS_SUBMITTED;
        } else if (s->state == TS_PRE) {
            ts_abandon(s, "the draw's commands were submitted before the copies after it were "
                          "recorded");
        }
    }
}

void nvn_snap_queue_reset(uint32_t qi)
{
    ssbo_queue_reset(qi);
    for (uint32_t i = 0; i < g_ts_n; i++) {
        TsSnap *s = &g_ts[i];
        if ((s->state == TS_PRE || s->state == TS_RECORDED || s->state == TS_SUBMITTED ||
             s->state == TS_ABANDONED) &&
            s->queue == qi + 1) {
            ts_give_up(s, "the queue was destroyed before the GPU finished the copies");
        }
    }
}

/* Components a NaN or infinity check reads in a texel of format dk: their
   size in bytes (0: not a float format) and the step between them. */
static uint32_t ts_float(uint32_t dk, uint32_t *step)
{
    switch (dk) {
    case DkImageFormat_R16_Float:
    case DkImageFormat_RG16_Float:
    case DkImageFormat_RGBA16_Float:
        *step = 2;
        return 2;
    case DkImageFormat_R32_Float:
    case DkImageFormat_RG32_Float:
    case DkImageFormat_RGBA32_Float:
    case DkImageFormat_ZF32:
        *step = 4;
        return 4;
    case DkImageFormat_ZF32_X24S8:
        *step = 8; /* the depth float; the stencil word is not one */
        return 4;
    default:
        *step = 0;
        return 0;
    }
}

static void ts_scan(const TsEntry *e, const uint8_t *p, uint64_t at, uint32_t n, TsScan *s)
{
    uint32_t step, size = ts_float(e->dk_format, &step);
    if (!size || e->kind == TS_UBO) {
        return;
    }
    for (uint32_t o = 0; o + size <= n; o += step) {
        bool nan, inf;
        if (size == 2) {
            uint16_t v;
            memcpy(&v, p + o, 2);
            nan = (v & 0x7c00u) == 0x7c00u && (v & 0x3ffu);
            inf = (v & 0x7fffu) == 0x7c00u;
        } else {
            uint32_t v;
            memcpy(&v, p + o, 4);
            nan = (v & 0x7f800000u) == 0x7f800000u && (v & 0x7fffffu);
            inf = (v & 0x7fffffffu) == 0x7f800000u;
        }
        s->inf += inf;
        if (nan) {
            uint64_t texel = (at + o) / e->bpp;
            s->nan++;
            if (texel != s->last_nan) {
                s->nan_texels++;
                s->last_nan = texel;
            }
            if (s->first_nan == UINT64_MAX) {
                s->first_nan = texel;
            }
        }
    }
}

static void ts_log_scan(uint64_t key, const TsEntry *e, const TsScan *s)
{
    uint32_t step;
    if (e->kind == TS_UBO || !ts_float(e->dk_format, &step)) {
        return;
    }
    char role[24];
    ts_role_name(e, role, sizeof(role));
    if (!s->nan) {
        O2N_INFO("NVN: target_snapshot %016lx: %s: texture %u (%s): no NaN, %lu infinite "
                 "components",
                 (unsigned long)key, ts_kind_name(e->kind), e->tex, role, (unsigned long)s->inf);
        return;
    }
    O2N_INFO("NVN: target_snapshot %016lx: %s: texture %u (%s): %lu NaN components in %lu "
             "texels, %lu infinite components; first NaN texel at (%lu,%lu)",
             (unsigned long)key, ts_kind_name(e->kind), e->tex, role, (unsigned long)s->nan,
             (unsigned long)s->nan_texels, (unsigned long)s->inf,
             (unsigned long)(s->first_nan % e->width), (unsigned long)(s->first_nan / e->width));
}

static void ts_done(O2nDiagFile *d, bool ok)
{
    TsSnap *s = d->ctx;
    char path[O2N_PATH_MAX];
    ts_path(s, path, sizeof(path), "bin");
    if (ok) {
        ok = rename(d->path, path) == 0;
    }
    for (uint32_t i = 0; ok && i < s->nent; i++) {
        ts_log_scan(s->cfg.key, &s->ent[i].e, &s->scan[i]);
    }
    if (!ok) {
        remove(d->path);
        remove(path);
        O2N_ERR("NVN: target_snapshot %016lx: the snapshot file could not be written whole; no "
                "snapshot file is left",
                (unsigned long)s->cfg.key);
    } else {
        O2N_INFO("NVN: target_snapshot %016lx: %u entries (%lu KiB of data) written to %s",
                 (unsigned long)s->cfg.key, s->nent,
                 (unsigned long)(s->data_size >> 10), path);
    }
}

static void ts_poll(TsSnap *s)
{
    if (s->state == TS_FINISHED || s->state == TS_ABANDONED) {
        return;
    }
    if (s->state == TS_WRITING) {
        if (!o2n_diagfile_busy(&s->file)) {
            ts_release(s);
        }
        return;
    }
    if (s->state != TS_SUBMITTED) {
        return;
    }
    NvnQueueHost *q = &g_nvn.queues[s->queue - 1];
    bool queue_destroyed = !q->q;
    bool queue_failed = !queue_destroyed &&
                        (q->in_error || dkQueueIsInErrorState(q->q));
    SnapGpuLifetime life = nvn_snap_gpu_lifetime(queue_destroyed, queue_failed, false);
    if (life == SNAP_GPU_ABANDONED) {
        ts_abandon(s, "the GPU queue failed before the copies' fence passed");
        return;
    }
    if (life == SNAP_GPU_RETIRED) {
        ts_give_up(s, "the queue was destroyed before the GPU finished the copies");
        return;
    }
    bool before = snap_error(s->dk_errors);
    bool passed = dkFenceWait(&s->fence, 0) == DkResult_Success;
    queue_failed = q->in_error || dkQueueIsInErrorState(q->q);
    life = nvn_snap_gpu_lifetime(false, queue_failed, passed);
    if (life == SNAP_GPU_ABANDONED) {
        ts_abandon(s, "the GPU queue failed while polling the copies' fence");
        return;
    }
    if (life == SNAP_GPU_ACTIVE) {
        return;
    }
    if (before || snap_error(s->dk_errors)) {
        ts_give_up(s, "a graphics error occurred before the copies were confirmed complete");
        return;
    }
    /* Snapshot output can be large and SD writes can block in fsdev. Keep all
       file I/O on the launcher's diagnostic writer, never the graphics thread.
       Preserve the scan diagnostics while the captured memory is still owned. */
    uint64_t *buf = malloc(TS_CHUNK);
    if (!buf) {
        ts_give_up(s, "no memory to scan the completed snapshot");
        return;
    }
    s->data_size = 0;
    const uint8_t *cpu = dkMemBlockGetCpuAddr(s->mem);
    for (uint32_t i = 0; i < s->nent; i++) {
        const TsEntry *e = &s->ent[i].e;
        TsScan sc = {0, 0, 0, UINT64_MAX, UINT64_MAX};
        for (uint64_t at = 0; at < e->bytes; at += TS_CHUNK) {
            uint32_t n = e->bytes - at < TS_CHUNK ? (uint32_t)(e->bytes - at) : TS_CHUNK;
            const volatile uint64_t *w =
                (const volatile uint64_t *)(cpu + s->ent[i].off + at);
            for (uint32_t k = 0; k < (n + 7) / 8; k++) {
                buf[k] = w[k];
            }
            ts_scan(e, (const uint8_t *)buf, at, n, &sc);
        }
        s->scan[i] = sc;
    }
    free(buf);
    O2nDiagFile *d = &s->file;
    ts_path(s, d->path, sizeof(d->path), "tmp");
    d->size = sizeof(s->hdr);
    s->seg[0] = (O2nDiagSeg){&s->hdr, sizeof(s->hdr)};
    uint32_t nseg = 1;
    cpu = dkMemBlockGetCpuAddr(s->mem);
    for (uint32_t i = 0; i < s->nent; i++) {
        TsEntry *e = &s->ent[i].e;
        s->seg[nseg++] = (O2nDiagSeg){e, sizeof(*e)};
        d->size += sizeof(*e);
        if (e->bytes) {
            s->seg[nseg++] = (O2nDiagSeg){cpu + s->ent[i].off, e->bytes};
            d->size += e->bytes;
        }
    }
    d->fill = NULL;
    d->segs = s->seg;
    d->nsegs = nseg;
    d->done = ts_done;
    d->ctx = s;
    if (!o2n_diagfile_post(d)) {
        ts_give_up(s, "the diagnostic file queue is full");
        return;
    }
    s->state = TS_WRITING;

}

/* At a present: arms the snapshots waiting for their present or for the
   sticks. */
static void ts_arm(void)
{
    int in = 2; /* the sticks, read once when needed */
    for (uint32_t i = 0; i < g_ts_n; i++) {
        TsSnap *s = &g_ts[i];
        if (s->state != TS_WAIT) {
            continue;
        }
        if (s->cfg.sticks) {
            in = in == 2 ? nvn_sticks_in() : in;
            if (in < 0 && !g_ts_pad_told && g_presents_seen >= 600) {
                g_ts_pad_told = 1;
                O2N_ERR("NVN: target_snapshot: no controller state is readable in the game's HID "
                        "shared memory yet, so the sticks cannot arm a snapshot");
            }
            if (in <= 0) {
                continue;
            }
        } else if (g_presents_seen < s->cfg.after) {
            continue;
        }
        s->state = TS_ARMED;
        O2N_INFO("NVN: target_snapshot %016lx: armed at present %lu (%s); the next draw with the "
                 "shader is snapshotted",
                 (unsigned long)s->cfg.key, (unsigned long)g_presents_seen,
                 s->cfg.sticks ? "both sticks pressed in" : "its present was reached");
    }
    ts_bits();
}

void nvn_snap_poll(void)
{
    ssbo_poll();
    /* A new frame: its targets are noted from here. */
    g_seen.n = 0;
    g_seen.dropped = 0;
    for (uint32_t i = 0; i < g_ts_n; i++) {
        if (g_ts[i].state == TS_SUBMITTED || g_ts[i].state == TS_WRITING) {
            ts_poll(&g_ts[i]);
        }
    }
    ts_arm();
}

void nvn_snap_writer_poll(void)
{
    if (g_snap.state == SNAP_WRITING && !o2n_diagfile_busy(&g_snap.file)) {
        free(g_snap.copy);
        g_snap.copy = NULL;
        g_snap.state = SNAP_FINISHED;
    }
    for (uint32_t i = 0; i < g_ts_n; i++) {
        TsSnap *s = &g_ts[i];
        if (s->state == TS_WRITING && !o2n_diagfile_busy(&s->file)) {
            dkMemBlockDestroy(s->mem);
            s->mem = NULL;
            g_ts_live -= s->size;
            s->state = TS_FINISHED;
        }
    }
}
