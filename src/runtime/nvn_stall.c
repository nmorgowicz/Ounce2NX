/* GPU stalls and failed channels (nvn_stall.h): the channel's error
   details, what a faulting GPU address belonged to, the stall and fault
   reports with their record brackets, and the machine state at a stall.
   Service thread only. */
#include "nvn_stall.h"
#include "nvn_flight.h"
#include "nvn_progress.h"
#include "nvn_ring.h"
#include "nvn_work.h"
#include "nvn_snap.h"

#include <switch.h>
#include <stdio.h>
#include <string.h>

#include "o2n/giveback.h"
#include "o2n/log.h"
#include "o2n/mapstat.h"
#include "o2n/nvn_fmt.h"
#include "o2n/nvn_vmap.h"
#include "o2n/reclaim.h"

static uint64_t g_fault_addr; /* the last GPU page fault's address (gpu_channel_log) */
/* The NvGpuChannel inside deko3d's Queue object (see gpu_channel_log). */
#define DK_QUEUE_CHANNEL_OFFSET 0x18

/* Whether dq's GPU channel has signalled its error event, without clearing
   it (deko3d reads it only when a kickoff fails). */
bool gpu_channel_signalled(DkQueue dq)
{
    NvGpuChannel *ch = (NvGpuChannel *)((uint8_t *)dq + DK_QUEUE_CHANNEL_OFFSET);
    return ch->base.has_init && ch->error_event.revent &&
           svcWaitSynchronizationSingle(ch->error_event.revent, 0) == 0;
}

/* The channel watchdog timeout to request instead of the driver's default
   (milliseconds). The driver's own default is not documented; each run's
   channel has died with error type 4 (its timeout) while fully sent lists
   sat unpassed, so the runtime asks for a much longer one. If a wedge still
   ends in a type 4 within this window, the timeout value is not what ends
   the run. */
#define O2N_CHANNEL_TIMEOUT_MS 10000u

/* Asks the channel's watchdog for a longer timeout than the driver's
   default. deko3d and libnx never set one, so every channel so far ran on
   whatever nvdrv picks by default. */
void channel_watchdog_set(DkQueue dq, uint32_t slot)
{
    NvGpuChannel *ch = (NvGpuChannel *)((uint8_t *)dq + DK_QUEUE_CHANNEL_OFFSET);
    if (!ch->base.has_init) {
        return;
    }
    Result rc = nvChannelSetTimeout(&ch->base, O2N_CHANNEL_TIMEOUT_MS);
    O2N_INFO("NVN: queue %u: channel watchdog set to %u ms: 0x%x", slot,
             O2N_CHANNEL_TIMEOUT_MS, rc);
}

/* What the machine looked like when a GPU stall was written: free process
   memory, what the runtime had given back, and the SoC temperature. The
   runs stall in a heavy scene at a memory low, and thermal or memory
   pressure has not been ruled out from the logs alone. */
/* What the runtime did to the GPU's address space and the CPU cache since
   the last stall report: map and unmap runs, deko3d blocks, cache flushes.
   A GPU-wide pause with no fault could come from address space work (SMMU
   map and TLB invalidation) or large CPU cache maintenance over GPU-mapped
   memory; these counters say which of it happened near a stall. */
static void mapstat_report(void)
{
    static O2nMapStat prev;
    static uint64_t prev_ns;
#define MS(field) __atomic_load_n(&g_o2n_mapstat.field, __ATOMIC_RELAXED)
    uint64_t ns = armTicksToNs(armGetSystemTick());
    uint64_t dt = ns - prev_ns;
    prev_ns = ns;
    O2nMapStat snap = prev;
    snap.mb_made = MS(mb_made);
    snap.mb_made_bytes = MS(mb_made_bytes);
    snap.mb_gone = MS(mb_gone);
    snap.mb_gone_bytes = MS(mb_gone_bytes);
    snap.gb_mapped_runs = MS(gb_mapped_runs);
    snap.gb_mapped_bytes = MS(gb_mapped_bytes);
    snap.gb_dropped_runs = MS(gb_dropped_runs);
    snap.gb_dropped_bytes = MS(gb_dropped_bytes);
    snap.lazy_mapped_runs = MS(lazy_mapped_runs);
    snap.lazy_mapped_bytes = MS(lazy_mapped_bytes);
    snap.flush_calls = MS(flush_calls);
    snap.flush_bytes = MS(flush_bytes);
    snap.svc_flush_calls = MS(svc_flush_calls);
    snap.svc_flush_bytes = MS(svc_flush_bytes);
    prev = snap;
#undef MS
    /* o2n_log_long: the counters go past O2N_LOG_LINE_MAX and their tail
       (the cache flush counts) must not be cut off. */
    O2N_ERR_LONG("stall: GPU map and cache work in the last %lu.%03lu s: %lu deko3d blocks made "
            "(%lu MiB) and %lu destroyed (%lu MiB); given-back memory remapped %lu runs "
            "(%lu MiB) and unmapped %lu runs (%lu MiB); lazy memory mapped %lu runs (%lu MiB); "
            "the runtime's cache flushes %lu calls (%lu MiB); the game's cache flush SVCs "
            "%lu calls (%lu MiB)",
            (unsigned long)(dt / 1000000000ull), (unsigned long)((dt / 1000000ull) % 1000ull),
            (unsigned long)snap.mb_made, (unsigned long)(snap.mb_made_bytes >> 20),
            (unsigned long)snap.mb_gone, (unsigned long)(snap.mb_gone_bytes >> 20),
            (unsigned long)snap.gb_mapped_runs, (unsigned long)(snap.gb_mapped_bytes >> 20),
            (unsigned long)snap.gb_dropped_runs, (unsigned long)(snap.gb_dropped_bytes >> 20),
            (unsigned long)snap.lazy_mapped_runs, (unsigned long)(snap.lazy_mapped_bytes >> 20),
            (unsigned long)snap.flush_calls, (unsigned long)(snap.flush_bytes >> 20),
            (unsigned long)snap.svc_flush_calls, (unsigned long)(snap.svc_flush_bytes >> 20));
}

static void stall_env_log(void)
{
    uint64_t total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, INVALID_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, INVALID_HANDLE, 0);
    /* o2n_vsnprintf has no FP conversions, so the sensor's float is turned
       into whole degrees and tenths here. */
    float soc_c = -1000.0f;
    static bool ts_up;
    static TsSession ts_session;
    static Result ts_rc = 0xffffffff;
    if (!ts_up) {
        ts_rc = tsInitialize();
        if (R_SUCCEEDED(ts_rc)) {
            ts_rc = tsOpenSession(&ts_session, TsDeviceCode_LocationExternal);
        }
        ts_up = R_SUCCEEDED(ts_rc);
        if (!ts_up) {
            O2N_ERR("stall: the temperature sensor is unavailable (0x%x)", ts_rc);
        }
    }
    if (ts_up && R_FAILED(tsSessionGetTemperature(&ts_session, &soc_c))) {
        soc_c = -1000.0f;
    }
    int32_t soc_tenths =
        (int32_t)(soc_c * 10.0f + (soc_c < 0.0f ? -0.5f : 0.5f));
    bool soc_ok = soc_tenths > -9990;
    uint64_t upt_ns = armTicksToNs(armGetSystemTick());
    mapstat_report();
    O2N_ERR("stall at uptime %lu s: free %lu MiB in the process, %lu MiB given back by the "
            "runtime, %lu MiB of the game's own memory given back, SoC temperature %d.%d C",
            (unsigned long)(upt_ns / 1000000000ull),
            (unsigned long)(total > used ? (total - used) >> 20 : 0),
            (unsigned long)(__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED) >> 20),
            (unsigned long)(o2n_reclaim_own_bytes() >> 20),
            soc_ok ? soc_tenths / 10 : -100, soc_ok ? soc_tenths % 10 : 0);
}

/* A queue's stall is reported once per GPU progress point: the newest list
   the GPU had passed when it was written. Returning to the wait, or the
   ring reusing slices the GPU passed long ago, does not repeat the dump
   while that progress is the same. */
bool g_gpu_stuck_reported[NVN_MAX_QUEUES];
/* Written once per channel failure: a dead channel passes nothing new, and
   the reports its ring waits kept writing again only grew the log. Reset
   when the queue's slot is re-inited. */
bool g_chan_fail_reported[NVN_MAX_QUEUES];
int64_t g_gpu_stuck_prog[NVN_MAX_QUEUES];
/* The newest list the GPU had passed at the last check, and when it last
   changed (gpu_progress_check). */
uint64_t g_gpu_move_tick[NVN_MAX_QUEUES];
int64_t g_gpu_move_seq[NVN_MAX_QUEUES];

/* --- a GPU channel that failed ---------------------------------------------------- */

/* deko3d's release build reports a failed GPU channel (page fault, bad
   method, timeout) only as a later "out of memory" or "fail" result, and
   its own report is compiled out. The channel is the NvGpuChannel at
   DK_QUEUE_CHANNEL_OFFSET in deko3d's Queue object (deko3d 0.5.0:
   Queue::checkError passes this + 0x18 to nvGpuChannelGetErrorNotification);
   it is used only after its NvChannel looks initialized. */
static bool g_gpu_err_logged[NVN_MAX_QUEUES];
static uint64_t g_gpu_err_submit[NVN_MAX_QUEUES];
static uint64_t g_gpu_err_recs[NVN_MAX_QUEUES][2], g_gpu_last_recs[NVN_MAX_QUEUES][2];

/* What a GPU address belongs to: a texture or a pool's GPU block. */
/* Appends to out the textures (live, finalized and kept, or freed with
   their slot not taken again) whose storage overlaps [lo, hi) of pool
   `pool`, six at most: depth formats first, then the nearest to pool
   offset `at`. What a block or image mapping held. */
static void block_texlist(char *out, size_t outsz, uint32_t pool, uint64_t lo, uint64_t hi,
                          uint64_t at)
{
    enum { CAND = 64 };
    uint32_t cand[CAND];
    uint64_t key[CAND];
    uint32_t n = 0, all = 0;
    for (uint32_t b = 0; b < NVN_TEX_BLOCKS; b++) {
        NvnTexHost *blk = __atomic_load_n(&g_nvn.tex[b], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; blk && i < NVN_TEX_BLOCK; i++) {
            const NvnTexHost *t = &blk[i];
            if (t->pool != pool || !t->bytes || t->poff < 0 || (uint64_t)t->poff >= hi ||
                (uint64_t)t->poff + t->bytes <= lo) {
                continue;
            }
            all++;
            uint64_t p0 = (uint64_t)t->poff, p1 = p0 + t->bytes;
            uint64_t d = at < p0 ? p0 - at : at >= p1 ? at - p1 + 1 : 0;
            const O2nNvnFormat *f = o2n_nvn_format(t->format);
            uint64_t k = (f && (f->flags & O2N_FMT_DEPTH) ? 0 : 1ull << 62) |
                         (d & ((1ull << 62) - 1));
            uint32_t j = n;
            if (n < CAND) {
                n++;
            } else {
                /* Full: take the place of the worst if this one is better. */
                j = 0;
                for (uint32_t m = 1; m < CAND; m++) {
                    j = key[m] > key[j] ? m : j;
                }
                if (k >= key[j]) {
                    continue;
                }
            }
            cand[j] = b * NVN_TEX_BLOCK + i + 1;
            key[j] = k;
        }
    }
    size_t len = strlen(out);
    for (uint32_t shown = 0; shown < 6 && shown < n; shown++) {
        uint32_t best = shown;
        for (uint32_t m = shown + 1; m < n; m++) {
            best = key[m] < key[best] ? m : best;
        }
        uint32_t ts = cand[best];
        uint64_t tk = key[best];
        cand[best] = cand[shown];
        key[best] = key[shown];
        cand[shown] = ts;
        key[shown] = tk;
        const NvnTexHost *t = nvn_tex_host(ts);
        if (!t || len + 150 >= outsz) {
            break;
        }
        int k = snprintf(out + len, outsz - len,
                         "; there: texture %u (%ux%u format 0x%x, +0x%lx, 0x%lx bytes, image "
                         "0x%lx+0x%lx, %s)",
                         ts, t->width, t->height, t->format, (unsigned long)t->poff,
                         (unsigned long)t->bytes, (unsigned long)tex_img_gpu(t),
                         (unsigned long)t->ibytes,
                         !t->used ? "freed" : !t->ok ? "no image"
                         : t->fini ? "finalized, kept" : "live");
        len = k > 0 && (size_t)k < outsz - len ? len + (size_t)k : outsz - 1;
    }
    if (!all) {
        snprintf(out + len, outsz - len, "; no texture's storage there");
    } else if (all > 6) {
        snprintf(out + len, outsz - len, "; %u textures there in all", all);
    }
}

void gpu_addr_describe(uint64_t addr, char *out, size_t outsz)
{
    for (uint32_t b = 0; b < NVN_TEX_BLOCKS; b++) {
        NvnTexHost *blk = __atomic_load_n(&g_nvn.tex[b], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; blk && i < NVN_TEX_BLOCK; i++) {
            const NvnTexHost *t = &blk[i];
            if (t->used && t->bytes && addr >= t->gpu && addr - t->gpu < t->bytes) {
                snprintf(out, outsz, "texture %u (%ux%u format 0x%x, pool %u, +0x%lx of 0x%lx)",
                         b * NVN_TEX_BLOCK + i + 1, t->width, t->height, t->format, t->pool,
                         (unsigned long)(addr - t->gpu), (unsigned long)t->bytes);
                return;
            }
        }
    }
    /* A texture's image: live, finalized and kept, or freed (its slot not
       taken again yet). */
    for (uint32_t b = 0; b < NVN_TEX_BLOCKS; b++) {
        NvnTexHost *blk = __atomic_load_n(&g_nvn.tex[b], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; blk && i < NVN_TEX_BLOCK; i++) {
            const NvnTexHost *t = &blk[i];
            uint64_t ig = tex_img_gpu(t);
            if (ig && t->ibytes && addr >= ig && addr - ig < t->ibytes) {
                snprintf(out, outsz,
                         "the image of texture %u (%ux%u format 0x%x, pool %u, levels from %u, "
                         "%s) + 0x%lx of 0x%lx",
                         b * NVN_TEX_BLOCK + i + 1, t->width, t->height, t->format, t->pool,
                         t->cut, !t->used ? "freed" : t->fini ? "finalized, kept" : "live",
                         (unsigned long)(addr - ig), (unsigned long)t->ibytes);
                return;
            }
        }
    }
    /* Image mappings of the runtime's own over a pool's blocks. */
    for (uint32_t s = 1, ptop = nvn_pools_top(); s <= ptop; s++) {
        const NvnPoolHost *h = &g_nvn.pools[s - 1];
        uint64_t off = 0;
        const char *xn;
        if (!h->used) {
            continue;
        }
        if ((xn = o2n_nvn_ximg_find(h->ximg, addr, &off, false)) != NULL) {
            snprintf(out, outsz,
                     "pool %u offset 0x%lx in its %s image mapping at 0x%lx (no image there)", s,
                     (unsigned long)off, xn, (unsigned long)(addr - off));
            block_texlist(out, outsz, s, off > 0x200000 ? off - 0x200000 : 0, off + 0x200000,
                          off);
            return;
        }
        for (const NvnRange *e = h->ranges; e; e = e->next) {
            if ((xn = o2n_nvn_ximg_find(e->ximg, addr, &off, false)) != NULL) {
                snprintf(out, outsz,
                         "pool %u offset 0x%lx in the %s image mapping at 0x%lx of its block "
                         "over 0x%lx..0x%lx (pitch at 0x%lx, no image there)",
                         s, (unsigned long)(e->lo + off), xn, (unsigned long)(addr - off),
                         (unsigned long)e->lo, (unsigned long)e->hi, (unsigned long)e->gpu);
                block_texlist(out, outsz, s, e->lo, e->hi, e->lo + off);
                return;
            }
        }
    }
    for (uint32_t s = 1, ptop = nvn_pools_top(); s <= ptop; s++) {
        const NvnPoolHost *h = &g_nvn.pools[s - 1];
        if (!h->used) {
            continue;
        }
        if (h->state == 1 && h->gpu && addr >= h->gpu && addr - h->gpu < h->size) {
            snprintf(out, outsz, "pool %u offset 0x%lx (whole-pool block)", s,
                     (unsigned long)(addr - h->gpu));
            return;
        }
        for (const NvnRange *e = h->ranges; e; e = e->next) {
            if (addr >= e->gpu && addr - e->gpu < e->hi - e->lo) {
                snprintf(out, outsz,
                         "pool %u offset 0x%lx (a GPU block over 0x%lx..0x%lx at 0x%lx, no "
                         "texture there)",
                         s, (unsigned long)(e->lo + (addr - e->gpu)), (unsigned long)e->lo,
                         (unsigned long)e->hi, (unsigned long)e->gpu);
                block_texlist(out, outsz, s, e->lo, e->hi, e->lo + (addr - e->gpu));
                return;
            }
        }
    }
    /* A Switch 2 maps a pool at its memory's own address on the GPU too
       (o2n/nvn_vmap.h): the game may have given a pointer as a GPU address
       where the runtime does not move it (nvn.c lists the commands that do). */
    for (uint32_t s = 1, ptop = nvn_pools_top(); s <= ptop; s++) {
        const NvnPoolHost *h = &g_nvn.pools[s - 1];
        uint64_t off;
        if (h->used && !(h->flags & NVN_POOL_VIRTUAL) &&
            o2n_cpuaddr_in_pool(addr, 1, (uint64_t)(uintptr_t)h->cpu, h->size, &off) ==
                O2N_CPUADDR_IN) {
            snprintf(out, outsz, "pool %u's memory + 0x%lx (a CPU pointer as a GPU address)", s,
                     (unsigned long)off);
            return;
        }
    }
    /* Gone already: a finalized texture (its slot not taken again yet), or
       a block that went with its pool. */
    for (uint32_t b = 0; b < NVN_TEX_BLOCKS; b++) {
        NvnTexHost *blk = __atomic_load_n(&g_nvn.tex[b], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; blk && i < NVN_TEX_BLOCK; i++) {
            const NvnTexHost *t = &blk[i];
            if (!t->used && t->bytes && t->gpu && addr >= t->gpu && addr - t->gpu < t->bytes) {
                snprintf(out, outsz,
                         "no texture or pool block now; texture %u was there (%ux%u format 0x%x, "
                         "pool %u, +0x%lx of 0x%lx), finalized",
                         b * NVN_TEX_BLOCK + i + 1, t->width, t->height, t->format, t->pool,
                         (unsigned long)(addr - t->gpu), (unsigned long)t->bytes);
                return;
            }
        }
    }
    uint32_t top = g_gone_n < GONE_N ? g_gone_n : GONE_N;
    for (uint32_t j = 0; j < top; j++) {
        uint32_t k = (g_gone_n - 1 - j) % GONE_N;
        if (g_gone[k].size && addr >= g_gone[k].gpu && addr - g_gone[k].gpu < g_gone[k].size) {
            if (g_gone[k].slot == GONE_ANY) {
                snprintf(out, outsz,
                         "no texture or pool block now; a deko3d memory block was there (+0x%lx "
                         "of 0x%lx; the runtime's own), destroyed %lu submits before",
                         (unsigned long)(addr - g_gone[k].gpu), (unsigned long)g_gone[k].size,
                         (unsigned long)(submits_all() - g_gone[k].submits));
            } else if (g_gone[k].slot) {
                snprintf(out, outsz,
                         "no texture or pool block now; a GPU block of pool %u was there (+0x%lx "
                         "of 0x%lx), gone with the pool %lu submits before",
                         g_gone[k].slot, (unsigned long)(addr - g_gone[k].gpu),
                         (unsigned long)g_gone[k].size,
                         (unsigned long)(submits_all() - g_gone[k].submits));
            } else {
                snprintf(out, outsz,
                         "no texture or pool block now; an image mapping of the runtime's was "
                         "there (+0x%lx of 0x%lx), gone %lu submits before",
                         (unsigned long)(addr - g_gone[k].gpu), (unsigned long)g_gone[k].size,
                         (unsigned long)(submits_all() - g_gone[k].submits));
            }
            return;
        }
    }
    /* Never mapped: the nearest live texture image (a level texture_size
       left out lies just below it), pool block and image mapping of the
       runtime's own. */
    uint64_t td = UINT64_MAX, bd = UINT64_MAX, xd = UINT64_MAX;
    uint32_t tn = 0, bs = 0, xs = 0;
    uint64_t tig = 0, xlo = 0, xhi = 0;
    const char *xname = NULL;
    const NvnTexHost *tt = NULL;
    for (uint32_t b = 0; b < NVN_TEX_BLOCKS; b++) {
        NvnTexHost *blk = __atomic_load_n(&g_nvn.tex[b], __ATOMIC_ACQUIRE);
        for (uint32_t i = 0; blk && i < NVN_TEX_BLOCK; i++) {
            const NvnTexHost *t = &blk[i];
            uint64_t ig = tex_img_gpu(t);
            if (!t->used || !t->ibytes || !ig) {
                continue;
            }
            uint64_t d = addr < ig ? ig - addr : addr - (ig + t->ibytes) + 1;
            if (d < td) {
                td = d;
                tn = b * NVN_TEX_BLOCK + i + 1;
                tt = t;
                tig = ig;
            }
        }
    }
    for (uint32_t s = 1, ptop = nvn_pools_top(); s <= ptop; s++) {
        const NvnPoolHost *h = &g_nvn.pools[s - 1];
        uint64_t d = 0;
        const char *xn;
        if (h->used && (xn = o2n_nvn_ximg_find(h->ximg, addr, &d, true)) != NULL && d < xd) {
            xd = d;
            xs = s;
            xname = xn;
            xlo = 0;
            xhi = h->size;
        }
        for (const NvnRange *e = h->used ? h->ranges : NULL; e; e = e->next) {
            d = addr < e->gpu ? e->gpu - addr : addr - (e->gpu + (e->hi - e->lo)) + 1;
            if (d < bd) {
                bd = d;
                bs = s;
            }
            if ((xn = o2n_nvn_ximg_find(e->ximg, addr, &d, true)) != NULL && d < xd) {
                xd = d;
                xs = s;
                xname = xn;
                xlo = e->lo;
                xhi = e->hi;
            }
        }
    }
    if (tt) {
        int n = snprintf(out, outsz,
                         "no texture, image or pool block (the runtime's own memory, or "
                         "unmapped); nearest texture image: texture %u (%ux%u format 0x%x, pool "
                         "%u, levels from %u, image at 0x%lx) 0x%lx %s; nearest block (pool %u) "
                         "0x%lx away",
                         tn, tt->width, tt->height, tt->format, tt->pool, tt->cut,
                         (unsigned long)tig, (unsigned long)td,
                         addr < tig ? "below it" : "past its end", bs, (unsigned long)bd);
        if (xname && n > 0 && (size_t)n < outsz) {
            snprintf(out + n, outsz - (size_t)n,
                     "; nearest image mapping: pool %u's %s one over 0x%lx..0x%lx, 0x%lx away",
                     xs, xname, (unsigned long)xlo, (unsigned long)xhi, (unsigned long)xd);
        }
        return;
    }
    snprintf(out, outsz,
             "no texture, image or pool block (the runtime's own memory, or unmapped)");
}

/* Reads and decodes why the GPU channel of deko3d queue dq failed; who
   names the queue in the log. */
void gpu_channel_log(const char *who, DkQueue dq)
{
    NvGpuChannel *ch = (NvGpuChannel *)((uint8_t *)dq + DK_QUEUE_CHANNEL_OFFSET);
    if (!ch->base.has_init || !ch->base.fd) {
        O2N_ERR("NVN: %s: the GPU channel failed (deko3d error state); its details are not "
                "readable",
                who);
        return;
    }
    /* The ioctls themselves, which can be read again: libnx's
       nvGpuChannelGetErrorNotification first waits on the auto-clearing
       error event, which deko3d's own check has already consumed. */
    NvNotification n = {0};
    NvError e = {0};
    Result rn = nvioctlChannel_GetErrorNotification(ch->base.fd, &n);
    Result re = nvioctlChannel_GetErrorInfo(ch->base.fd, &e);
    O2N_ERR("NVN: %s: the GPU channel failed: notification 0x%x (status 0x%x, info32 %u, info16 "
            "%u), error 0x%x type %u info %08x %08x %08x %08x %08x %08x %08x %08x",
            who, rn, n.status, n.info32, n.info16, re, e.type, e.info[0], e.info[1], e.info[2],
            e.info[3], e.info[4], e.info[5], e.info[6], e.info[7]);
    if (R_SUCCEEDED(re) && e.type == 1) {
        uint64_t addr = (uint64_t)(e.info[1] & 0xff) << 32 | e.info[2];
        g_fault_addr = addr;
        char what[1024];
        gpu_addr_describe(addr, what, sizeof(what));
        /* A log line holds O2N_LOG_LINE_MAX bytes: the description goes on
           lines of its own, split after a "; ". */
        O2N_ERR("NVN: %s: GPU page fault (info 0x%08x), %s at 0x%lx:", who, e.info[0],
                e.info[3] == 2 ? "write" : "read", (unsigned long)addr);
        for (char *p = what; *p;) {
            char *semi = strstr(p, "; ");
            if (semi) {
                *semi = 0;
            }
            O2N_ERR("NVN:   %s", p);
            p = semi ? semi + 2 : p + strlen(p);
        }
        /* Page kind changes over the faulting page, and the depth targets
           bound lately (the recorder's window may start after them). */
        o2n_nvn_kind_log(addr);
        space_log(addr);
        img_near_log(addr);
        color_seen_log(addr);
        depth_seen_log();
        nvn_snap_fault(dq, addr);
    } else if (R_SUCCEEDED(re) && e.type == 2) {
        O2N_ERR("NVN: %s: GPU method error (irq 0x%08x): [%04x:%03x] = 0x%08x", who, e.info[0],
                e.info[4], (e.info[1] & 0xffff) / 4, e.info[3]);
    } else if (R_SUCCEEDED(re) && e.type == 4) {
        O2N_ERR("NVN: %s: GPU timeout (a command or shader ran too long)", who);
    }
}

void gpu_error_report(void)
{
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        NvnQueueHost *q = &g_nvn.queues[i];
        if (!q->q || g_gpu_err_logged[i] || !dkQueueIsInErrorState(q->q)) {
            continue;
        }
        nvn_sync_trace_failure_report();
        g_gpu_err_logged[i] = true;
        char who[16];
        snprintf(who, sizeof(who), "queue %u", i + 1);
        gpu_channel_log(who, q->q);
        if (g_gpu_err_submit[i]) {
            O2N_ERR("NVN: queue %u: last record replayed: %lu (op %u); the channel was first "
                    "seen failed before submit %lu (records %lu-%lu of the one before)",
                    i + 1, (unsigned long)g_rec_index, g_rec_op,
                    (unsigned long)g_gpu_err_submit[i], (unsigned long)g_gpu_err_recs[i][0],
                    (unsigned long)g_gpu_err_recs[i][1]);
        } else {
            /* Found at a submit, not by the poll before one: the fault is
               in what was sent, and the progress reports bracket it. */
            O2N_ERR("NVN: queue %u: last record replayed: %lu (op %u); the channel failed "
                    "while a submit was sent, after the poll before it had found nothing; the "
                    "last list sent ended at record %lu",
                    i + 1, (unsigned long)g_rec_index, g_rec_op,
                    (unsigned long)g_rings[i].sent_rec);
        }
        if (g_cap_on) {
            cap_stop("the GPU channel failed");
        }
        if (!g_chan_fail_reported[i]) {
            g_chan_fail_reported[i] = true;
            gpu_stuck_report_all("a GPU channel failed");
        }
    }
}

/* The most lists a queue had sent that the GPU had not passed yet, seen at
   a submit before any fault, and the submit it was seen at: a fault report
   compares its own count with it. */
static uint32_t g_lag_max[NVN_MAX_QUEUES];
static uint64_t g_lag_max_at[NVN_MAX_QUEUES];

/* The lists sent before the newest one that the GPU has not passed (a list
   with no report counts as not passed), at most cap. */
static uint32_t lists_behind(const QueueRing *r, uint32_t cap)
{
    uint32_t behind = 0;
    for (uint32_t back = 2; back <= cap + 1 && back <= r->seq; back++) {
        if (list_passed(r, r->seq - back) == 1) {
            break;
        }
        behind++;
    }
    return behind;
}

/* Where a record stands on its queue, for the sync report below. */
static const char *sync_rec_pos(uint32_t qi, uint64_t rec)
{
    if (!qi || qi > NVN_MAX_QUEUES) {
        return "";
    }
    const QueueRing *r = &g_rings[qi - 1];
    if (!r->sent_valid || rec > r->sent_rec) {
        return ", not sent yet";
    }
    int64_t s = list_of_rec(r, rec);
    if (s < 0) {
        return ", sent";
    }
    int p = list_passed(r, (uint32_t)s);
    return p == 1 ? ", the GPU passed its list" : p == 0 ? ", not passed" : ", sent";
}

/* A stall report's cross-queue picture: one line per sync whose last fence
   or last wait has not fully passed, naming the fence each stuck wait is
   on, the queue it was fenced on, and whether that fence's list went out.
   A GPU-side wait on a fence the GPU has not been sent holds its channel
   until the fence's queue flushes, so an unsent fence behind a stuck wait
   is the cross-queue signature to look for. */
static void sync_stall_report(void)
{
    uint32_t lines = 0, more = 0;
    for (uint32_t s = 0; s < NVN_MAX_SYNCS; s++) {
        const NvnSyncHost *sy = &g_nvn.syncs[s];
        if (!__atomic_load_n(&sy->used, __ATOMIC_ACQUIRE) || !sy->state) {
            continue;
        }
        const char *sp = sync_rec_pos(sy->sig_queue, sy->sig_rec);
        const char *wp = sync_rec_pos(sy->wait_queue, sy->wait_rec);
        bool sig_pending = strstr(sp, "not sent") || strstr(sp, "not passed");
        bool wait_pending = strstr(wp, "not sent") || strstr(wp, "not passed");
        if (!sig_pending && !wait_pending) {
            continue;
        }
        if (lines < 40) {
            if (sy->sig_queue) {
                O2N_ERR("NVN: sync %u: last fence on queue %u (%s) at record %lu%s; last wait "
                        "on queue %u at record %lu%s",
                        s + 1, sy->sig_queue,
                        sy->sig_kind == 2 ? "a queue fence, flushed at once"
                                          : "a command buffer's fence, sent with its submit",
                        (unsigned long)sy->sig_rec, sp,
                        sy->wait_queue, (unsigned long)sy->wait_rec, wp);
            } else {
                O2N_ERR("NVN: sync %u: no fence seen, last wait on queue %u at record %lu%s",
                        s + 1, sy->wait_queue, (unsigned long)sy->wait_rec, wp);
            }
            lines++;
        } else {
            more++;
        }
    }
    if (more) {
        O2N_ERR("NVN: sync report: %u more syncs with pending fences or waits are left out",
                more);
    }
}

/* A fence belongs to the list that wrote it only while its slice still has
   that exact owner. The current command buffer may have newer, unsent work
   in slices whose previous fences have already passed; those are not polled
   as evidence for the last sent list. */
static bool list_has_active_slice(const QueueRing *r, uint32_t slice)
{
    for (uint32_t i = 0; i < r->ntouched; i++) {
        if (r->touched[i] == slice) {
            return true;
        }
    }
    return false;
}

static const char *fence_poll_name(DkResult result)
{
    switch (result) {
    case DkResult_Success: return "signaled";
    case DkResult_Timeout: return "not-signaled-at-poll";
    case DkResult_Fail: return "poll-error";
    default: return "unknown-result";
    }
}

static void list_fence_snapshot_log(uint32_t qi, const QueueRing *r)
{
    if (!r->sent_rec) {
        return;
    }
    const NvnQueueHost *q = &g_nvn.queues[qi];
    uint32_t seq = r->sent_seq;
    bool report = r->prog_cpu && r->prog_ok[seq % PROG_N];
    uint64_t ts = report ? r->prog_cpu[seq % PROG_N].ts : 0;
    char timestamp[32];
    if (report) {
        snprintf(timestamp, sizeof(timestamp), "0x%lx", (unsigned long)ts);
    } else {
        snprintf(timestamp, sizeof(timestamp), "unavailable");
    }
    bool failed = q->in_error || (q->q && dkQueueIsInErrorState(q->q));
    O2N_ERR("NVN: queue %u: last sent list %u ending at record %lu: existing slice-fence "
            "snapshot; timestamp %s; channel %s; poll DkFenceWait(fence, 0): success means "
            "signaled, timeout means not signaled at poll, fail means poll error",
            qi + 1, seq, (unsigned long)r->sent_rec, timestamp,
            failed ? "failed" : "not-failed");
    if (seq >= r->seq || r->list_rec[seq % PROG_N] != r->sent_rec) {
        O2N_ERR("NVN: queue %u: list %u slice-fence snapshot unavailable: sent-list ownership "
                "metadata does not match its record end",
                qi + 1, seq);
        return;
    }

    uint32_t owners = 0, active = 0;
    for (uint32_t s = 0; s < r->nslices; s++) {
        bool unsent = list_has_active_slice(r, s);
        if (unsent) {
            active++;
            O2N_ERR("NVN: queue %u: slice %u is owned by newer active unsent work; no fence "
                    "poll attributed to list %u",
                    qi + 1, s, seq);
        }
        if (r->slice_seq[s] != seq) {
            continue;
        }
        owners++;
        if (unsent || !r->armed[s]) {
            O2N_ERR("NVN: queue %u: list %u slice %u fence unavailable: slice has been reused "
                    "or belongs to newer unsent work",
                    qi + 1, seq, s);
        } else if (!r->slice_fenced[s]) {
            O2N_ERR("NVN: queue %u: list %u slice %u fence unavailable: no per-slice fence "
                    "followed this list's commands",
                    qi + 1, seq, s);
        } else {
            DkResult result = dkFenceWait((DkFence *)&r->fence[s], 0);
            O2N_ERR("NVN: queue %u: list %u slice %u fence poll: %s (DkResult %d)%s",
                    qi + 1, seq, s, fence_poll_name(result), (int)result,
                    failed
                        ? " (failed channel: this is only the poll result, not an execution-point diagnosis)"
                        : "");
        }
    }
    if (!owners) {
        O2N_ERR("NVN: queue %u: list %u slice-fence snapshot unavailable: no slice still has "
                "exact ownership of this sent list%s",
                qi + 1, seq, active ? "; newer active unsent slices were listed above" : "");
    }
}

/* A fault report's last 16 lists, the newest first, with their records,
   whether the GPU passed each (its report), and the report's raw GPU timestamp. */
static void list_table_log(uint32_t qi, const QueueRing *r)
{
    for (uint32_t back = 1; back <= 16 && back <= r->seq; back++) {
        uint32_t s = r->seq - back;
        uint64_t hi = r->list_rec[s % PROG_N];
        uint64_t lo = s && back < PROG_N ? r->list_rec[(s - 1) % PROG_N] + 1 : 1;
        int p = list_passed(r, s);
        uint64_t ts = r->prog_cpu ? r->prog_cpu[s % PROG_N].ts : 0;
        bool sent = list_was_sent(r, s);
        O2N_ERR("NVN: queue %u: list %u, records %lu-%lu: %s (report slot %s, timestamp "
                "0x%lx)%s",
                qi + 1, s, (unsigned long)lo, (unsigned long)hi,
                p == 1 ? "the GPU passed it" : p == 0 ? "not passed" : "not known",
                r->prog_ok[s % PROG_N] ? "armed" : "not armed", (unsigned long)ts,
                sent ? "" : " (not sent yet)");
    }
    list_fence_snapshot_log(qi, r);
}

/* The faults the submit poll does not see: a ring wait that does not end
   (the GPU is stuck) or a failed submit (the channel went down while the
   replay waited for it). A queue's lists run in order, so the work the GPU
   is stuck in follows the newest list whose end the GPU has passed — by
   stream-ordered draw-marker fences when they are set, otherwise the crop
   unit's progress reports; its records are dumped. The report is written
   once per GPU progress point: while the newest list the GPU passed is the
   same, returning to the wait (or the ring reusing slices it passed long
   ago) does not repeat it. True when it wrote the report. */
bool gpu_stuck_report(uint32_t qi, const char *why)
{
    const QueueRing *r = &g_rings[qi];
    const NvnQueueHost *q = &g_nvn.queues[qi];
    int64_t prog = r->prog_cpu ? newest_passed_any(qi, r) : -2;
    if (g_gpu_stuck_reported[qi] && g_gpu_stuck_prog[qi] == prog) {
        return false;
    }
    g_gpu_stuck_reported[qi] = true;
    g_gpu_stuck_prog[qi] = prog;
    if (nvn_progress_marker_nkeys || nvn_progress_op_mask) {
        nvn_progress_marker_report();
    }
    stall_env_log();
    if (!r->sent_rec) {
        O2N_ERR("NVN: queue %u: %s: no list was sent before the fault", qi + 1, why);
        list_table_log(qi, r);
        sync_stall_report();
        fr_dump(qi, q->records > 400 ? q->records - 400 : 1, q->records,
                "the last records before the fault (none was sent)");
        return true;
    }
    uint64_t hi = r->sent_rec, done = 0;
    uint32_t dseq = 0, ahead = 0;
    bool known = false, by_markers = false;
    if (nvn_progress_marker_nkeys || nvn_progress_op_mask) {
        uint64_t mrec;
        if (nvn_progress_marker_bracket(qi, &mrec)) {
            known = by_markers = true;
            done = mrec;
            int64_t s = list_of_rec(r, mrec);
            dseq = s >= 0 ? (uint32_t)s : r->sent_seq;
        }
    }
    if (!known) {
        for (uint32_t back = 1; back <= PROG_N && back <= r->sent_seq + 1; back++) {
            uint32_t s = r->sent_seq + 1 - back;
            if (list_passed(r, s) == 1) {
                done = r->list_rec[s % PROG_N];
                dseq = s;
                known = true;
                break;
            }
            ahead++;
        }
    }
    if (known && done < hi) {
        /* Everything from the last finished record to the newest one sent is
           outstanding: the whole window gets dumped, its program binds,
           draws and dispatches with their shader keys included — with
           markers the GPU may have died anywhere in it, and the fence bracket
           names only where it had got to. */
        uint64_t lo = done + 1;
        if (by_markers) {
            /* o2n_log_long: the line names the outstanding window and goes
               past O2N_LOG_LINE_MAX; its tail must not be cut off. */
            O2N_ERR_LONG("NVN: queue %u: %s: the GPU's last passed marker fence is at record "
                    "%lu (in list %u): the GPU's front end got past there, records %lu-%lu are "
                    "outstanding (without draw_marker_flush the fence does not wait for the "
                    "work, so the hang may be at or before the marked record; the timestamp "
                    "reports lag behind the fences; their oldest unpassed list is below)",
                    qi + 1, why, (unsigned long)done, dseq, (unsigned long)lo,
                    (unsigned long)hi);
        } else {
            O2N_ERR_LONG("NVN: queue %u: %s: the GPU had finished list %u (records up to %lu) by its "
                    "last progress report, with %u newer list(s) still outstanding; records "
                    "%lu-%lu are outstanding",
                    qi + 1, why, dseq, (unsigned long)done, ahead, (unsigned long)lo,
                    (unsigned long)hi);
        }
        list_table_log(qi, r);
        /* The newest FR_FAULT_MAX records of the outstanding window
           (fr_dump_range keeps the tail when there are more): the state the
           GPU was left in. */
        fr_dump_range(qi, lo, hi, "the records of the work the GPU has not passed",
                      FR_FAULT_MAX, false);
        nvn_work_dump(qi, lo, hi);
    } else if (known) {
        O2N_ERR("NVN: queue %u: %s: the GPU had finished every list sent (the last, list %u, "
                "ends at record %lu) by its %s: the fault came after them",
                qi + 1, why, dseq, (unsigned long)done,
                by_markers ? "draw-marker fences" : "progress reports");
        list_table_log(qi, r);
        fr_dump(qi, hi > 400 ? hi - 400 : 1, hi,
                "the last records sent; the GPU had passed every list's end");
    } else {
        O2N_ERR("NVN: queue %u: %s: no list progress report brackets the fault (the GPU may be "
                "behind the oldest list whose report is still to come)",
                qi + 1, why);
        list_table_log(qi, r);
        fr_dump(qi, hi > 400 ? hi - 400 : 1, hi,
                "the last records sent before the fault; no report brackets them");
        nvn_work_dump(qi, 0, hi);
    }
    sync_stall_report();
    return true;
}

/* A GPU-wide fault brackets every queue that may hold work the GPU is not
   finishing: the queue whose submit failed is one, and a compute queue
   whose shader is why it stopped is another. Queues whose sent lists the
   GPU had all passed are left out (their table would say so anyway, and
   they cannot be what stopped it). */
void gpu_stuck_report_all(const char *why)
{
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        NvnQueueHost *q = &g_nvn.queues[i];
        const QueueRing *r = &g_rings[i];
        if (!q->q || !r->sent_rec) {
            continue;
        }
        if (!q->in_error && !dkQueueIsInErrorState(q->q) &&
            newest_passed_any(i, r) >= (int64_t)r->sent_seq) {
            continue; /* everything sent was passed */
        }
        gpu_stuck_report(i, why);
    }
}

/* One line per other queue with sent work the GPU has not passed: a queue
   waiting behind a stuck compute shader names that queue's record range
   this way, without dumping its records too. */
void gpu_peer_summary(uint32_t skip_qi, const char *why)
{
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        if (i == skip_qi) {
            continue;
        }
        NvnQueueHost *q = &g_nvn.queues[i];
        const QueueRing *r = &g_rings[i];
        if (!q->q || !r->sent_rec || !r->prog_cpu) {
            continue;
        }
        int64_t p = newest_passed_any(i, r);
        bool dead = q->in_error || dkQueueIsInErrorState(q->q);
        if (!dead && p >= (int64_t)r->sent_seq) {
            continue; /* nothing sent is outstanding */
        }
        if (p >= (int64_t)r->sent_seq) {
            O2N_ERR("NVN: queue %u: %s: the GPU passed every list sent (up to record %lu); the "
                    "fault came after them",
                    i + 1, why, (unsigned long)r->sent_rec);
        } else if (p >= 0) {
            O2N_ERR("NVN: queue %u: %s: records %lu-%lu were sent and the GPU has not passed "
                    "them (it reached list %u)",
                    i + 1, why, (unsigned long)r->list_rec[(uint32_t)p % PROG_N] + 1,
                    (unsigned long)r->sent_rec, (unsigned)p);
        } else {
            O2N_ERR("NVN: queue %u: %s: records up to %lu were sent and no progress report is "
                    "in",
                    i + 1, why, (unsigned long)r->sent_rec);
        }
    }
}

/* The game waits for a sync (NC_SYNC_POLL): a GPU that has not finished a
   list for a second is not working on it, and the list it is in is
   reported even when no submit comes after the fault. Four times a second
   at most, and only for queues with a sent list still outstanding. */
void gpu_progress_check(void)
{
    static uint64_t last;
    uint64_t now = armGetSystemTick();
    if (last && armTicksToNs(now - last) < 250000000ull) {
        return;
    }
    last = now;
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        NvnQueueHost *q = &g_nvn.queues[i];
        QueueRing *r = &g_rings[i];
        if (!q->q || !r->sent_rec) {
            continue;
        }
        if (q->in_error || dkQueueIsInErrorState(q->q) || !r->prog_cpu) {
            continue; /* reported once, or no progress reports to read */
        }
        int64_t p = newest_passed_any(i, r);
        if (p != g_gpu_move_seq[i] || !g_gpu_move_tick[i]) {
            g_gpu_move_seq[i] = p;
            g_gpu_move_tick[i] = now;
        }
        if (p < (int64_t)r->sent_seq &&
            armTicksToNs(now - g_gpu_move_tick[i]) >= RING_STALL_NS &&
            gpu_stuck_report(i, "the game waits for a sync and no list has moved for a "
                                "second")) {
            gpu_peer_summary(i, "another queue's work has not moved for a second");
        }
    }
}

/* Before each submit: whether the queue's channel has signalled its error
   event, without clearing it (deko3d reads it only when a kickoff fails).
   The first submit that finds it set brackets the work that failed. */
void gpu_error_poll(NvnQueueHost *q, uint64_t rec_lo)
{
    uint32_t i = (uint32_t)(q - g_nvn.queues);
    if (g_gpu_err_submit[i]) {
        g_gpu_last_recs[i][0] = rec_lo;
        g_gpu_last_recs[i][1] = q->records;
        return;
    }
    if (gpu_channel_signalled(q->q)) {
        nvn_sync_trace_failure_report();
        g_gpu_err_submit[i] = q->submits + 1;
        g_gpu_err_recs[i][0] = g_gpu_last_recs[i][0];
        g_gpu_err_recs[i][1] = g_gpu_last_recs[i][1];
        /* The bracket below is this queue's report at this progress: the
           all-queue report after it must not repeat it. */
        g_gpu_stuck_reported[i] = true;
        g_gpu_stuck_prog[i] =
            g_rings[i].prog_cpu ? newest_passed(&g_rings[i]) : -2;
        O2N_ERR("NVN: queue %u: its GPU channel has signalled an error, seen before submit %lu "
                "(the one before held records %lu-%lu)",
                i + 1, (unsigned long)(q->submits + 1), (unsigned long)g_gpu_err_recs[i][0],
                (unsigned long)g_gpu_err_recs[i][1]);
        if (g_cap_on) {
            cap_stop("the GPU channel signalled an error");
        }
        char who[16];
        snprintf(who, sizeof(who), "queue %u", i + 1);
        gpu_channel_log(who, q->q);
        /* Only what was submitted can have failed: the records of the
           submits before this one, not the ones this submit would send.
           The newest list whose progress report is in brackets it from
           below: the failed work comes after that list's last record. */
        const QueueRing *r = &g_rings[i];
        uint64_t hi = g_gpu_last_recs[i][1], done = 0;
        uint32_t dseq = 0, ahead = 0;
        bool known = false, all = false;
        for (uint32_t back = 2; back <= PROG_N && back <= r->seq; back++) {
            uint32_t s = r->seq - back; /* r->seq - 1: this list, not sent */
            if (list_passed(r, s) == 1) {
                done = r->list_rec[s % PROG_N];
                dseq = s;
                known = done < hi;
                all = !known;
                break;
            }
            ahead++;
        }
        if (all) {
            O2N_ERR("NVN: queue %u: the GPU had finished every list sent (the last, list %u, "
                    "ends at record %lu) by its progress reports: the fault came after its last "
                    "report",
                    i + 1, dseq, (unsigned long)done);
            fr_dump_writes(i, hi, "the last records submitted before the GPU channel signalled "
                           "its error");
        } else if (known) {
            uint64_t end = hi - done > FR_FAULT_MAX ? done + FR_FAULT_MAX : hi;
            O2N_ERR("NVN: queue %u: the GPU had finished list %u (records up to %lu) by its last "
                    "progress report, %u lists before this one; the failed work is in records "
                    "%lu-%lu%s",
                    i + 1, dseq, (unsigned long)done, ahead + 1, (unsigned long)(done + 1),
                    (unsigned long)hi, end < hi ? " (the first part dumped)" : "");
            O2N_ERR("NVN: queue %u: before the fault the GPU was at most %u lists behind at a "
                    "submit (submit %lu)",
                    i + 1, g_lag_max[i], (unsigned long)g_lag_max_at[i]);
            list_table_log(i, r);
            wlog_dump(i, done + 1, g_fault_addr);
            fr_dump_range(i, done + 1, end, "the records submitted after the last list the GPU "
                          "finished; the failed one is among them", FR_FAULT_MAX, true);
        } else {
            fr_dump_writes(i, hi,
                           "the last records submitted before the GPU channel signalled its "
                           "error (no progress report brackets it); the GPU runs behind, so the "
                           "failed one is among them");
        }
        if (!known) {
            list_table_log(i, r);
            wlog_dump(i, hi > 4000 ? hi - 4000 : 1, g_fault_addr);
        }
    } else {
        uint32_t behind = lists_behind(&g_rings[i], 32);
        if (behind > g_lag_max[i]) {
            g_lag_max[i] = behind;
            g_lag_max_at[i] = q->submits;
        }
    }
    g_gpu_last_recs[i][0] = rec_lo;
    g_gpu_last_recs[i][1] = q->records;
}
