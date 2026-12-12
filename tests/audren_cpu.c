/* Host check: cc -std=c11 -Iinclude -Isrc/runtime -I.tmp/dkstub tests/audren_cpu.c \
 *   src/runtime/audren_cpu.c src/common/util.c src/common/log.c
 *
 * The pure parts of the CPU + manual audio renderer (src/runtime/audren_cpu.c):
 * the work-buffer contract (o2n_audren_work_size, hk_open's backing), the
 * 6 -> 2 downmix (ar_downmix), the 32 -> 48 kHz resampler (ar_up_3_2), the DeviceSink
 * capture (ar_capture_sink) and the PCM audout is handed (ar_output_pcm), end
 * to end from known sine-wave mix buffers. They run without libnx or the
 * console: the renderer's state (AudRen) and the command-list header layout
 * are reached through the file's own statics (the libnx pieces come from the
 * host stub, .tmp/dkstub/switch.h). The render thread, audout, the hooks and
 * the SDK calls are not covered here; those need the console. */

#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "o2n/audren_cpu.h"

/* The log folder the audio dump would go to (o2n/boot.h, logfile.c); the
   tests never write it. */
const char *o2n_log_dir(void)
{
    return "logs";
}

/* The renderer's state and the command-list helpers are static to the file;
   the test reaches them through the same translation unit. */
#include "../src/runtime/audren_cpu.c"

static void test_work_size(void)
{
    /* A parameter whose revision is outside the service's gate keeps the
       SDK's own requirement (0). */
    uint8_t p[0x40];
    memset(p, 0, sizeof p);
    assert(o2n_audren_work_size(p, 0) == 0);
    assert(o2n_audren_work_size(p, 0x30564552) == 0); /* revision '0': below the gate */
    assert(o2n_audren_work_size(p, 0x40564552) == 0); /* revision 16 ('@'): above the gate, */
    assert(o2n_audren_work_size(p, 0x40764552) == 0); /* and a later one ('G'): the formula is */
    /* the audren:u service's through revision 15, and the CPU + manual       */
    /* renderer needs the SDK's own size, which hk_work_size returns instead.  */

    /* Revision 0x31 (r = 1): a small, all-zero parameter still produces a
       positive, page-aligned size. */
    size_t s1 = o2n_audren_work_size(p, 0x31564552);
    assert(s1 > 0 && (s1 & (WORK_PAGE - 1)) == 0);

    /* A negative or oversized field is rejected (0), not wrapped. */
    int32_t *w = (int32_t *)p;
    w[2] = -1;
    assert(o2n_audren_work_size(p, 0x31564552) == 0);
    w[2] = 0x200000;
    assert(o2n_audren_work_size(p, 0x31564552) == 0);
    w[2] = 0;

    /* The size grows with the voice count (a larger graph). */
    size_t small = o2n_audren_work_size(p, 0x3f564552);
    w[4] = 64;
    size_t big = o2n_audren_work_size(p, 0x3f564552);
    assert(big > small);
}

/* hk_work_size: the hook returns the larger of the SDK's requirement and the
   service's, so the game's own allocator serves both. A device-1 parameter
   (already CPU) keeps the SDK's size; a device-0 parameter gets the service's
   when it is larger. */
static size_t stub_work_size_big(const uint8_t *p) { return o2n_audren_work_size(p, 0x31564552); }
static void test_hk_work_size(void)
{
    O2nAudRenSdk sdk;
    memset(&sdk, 0, sizeof sdk);
    sdk.work_size = (uint64_t)(uintptr_t)stub_work_size_big;
    o2n_audren_set_sdk(&sdk);
    /* A device-0 parameter whose service requirement is larger than the SDK's:
       the hook returns the service's. */
    uint8_t p[0x40];
    memset(p, 0, sizeof p);
    *(uint32_t *)(p + 0x34) = 0x31564552;
    size_t sdk_need = o2n_audren_work_size(p, 0x31564552);
    size_t service = ar_service_work_size(p);
    assert(service > 0);
    size_t want = hk_work_size(p);
    assert(want == (service > sdk_need ? service : sdk_need));
    /* A device-1 parameter (already CPU): the hook returns the SDK's size. */
    *(int32_t *)(p + P_DEVICE) = 1;
    assert(hk_work_size(p) == sdk_need);
}

/* hk_open's work-buffer backing: a buffer too small for the service is
   backed by the host instead of failing the open (the crash this fixes),
   and the backed buffer is freed at close. The SDK's OpenAudioRenderer is
   stubbed to record the buffer and the parameter it receives, and to fill in
   the handle the way the SDK does. */
static void *g_open_work;
static size_t g_open_sz;
static uint8_t g_open_param[P_SIZE];
static int g_open_calls;
static void *g_last_handle;
static size_t stub_work_size(const uint8_t *p) { return o2n_audren_work_size(p, 0x31564552); }
static uint32_t stub_open(void **handle, const uint8_t *param, void *work, size_t sz)
{
    static uintptr_t id;
    g_open_calls++;
    memcpy(g_open_param, param, P_SIZE);
    g_open_work = work;
    g_open_sz = sz;
    g_last_handle = (void *)(uintptr_t)(0x10000 + 0x100 * ++id);
    handle[0] = g_last_handle;
    handle[1] = (void *)((uintptr_t)g_last_handle + 8);
    return 0;
}
static int g_slot = -1, g_close_ev_clear, g_close_sys_clear;
static void stub_close(void *obj, void *state)
{
    (void)obj;
    (void)state;
    /* The slot's fields at the moment the SDK's close runs: the hook must have
       cleared the renderer's system and the game's event before it. */
    g_close_ev_clear = g_slot >= 0 && g_ar[g_slot].ev == NULL;
    g_close_sys_clear = g_slot >= 0 && g_ar[g_slot].sys == NULL;
}
static void test_hk_open_backs(void)
{
    O2nAudRenSdk sdk;
    memset(&sdk, 0, sizeof sdk);
    sdk.open = (uint64_t)(uintptr_t)stub_open;
    sdk.work_size = (uint64_t)(uintptr_t)stub_work_size;
    sdk.close = (uint64_t)(uintptr_t)stub_close;
    o2n_audren_set_sdk(&sdk);
    /* A device-0 parameter whose service requirement (revision 0x31, all
       zero fields) is larger than the guest's buffer: the open must still
       succeed, with a host-backed buffer at least as large. */
    uint8_t p[0x40];
    memset(p, 0, sizeof p);
    *(uint32_t *)(p + 0x34) = 0x31564552;
    size_t guest_need = o2n_audren_work_size(p, 0x31564552);
    assert(guest_need > 0);
    void *raw = malloc(2 * WORK_PAGE);
    assert(raw);
    void *work = (void *)(((uintptr_t)raw + WORK_PAGE - 1) & ~(uintptr_t)(WORK_PAGE - 1));
    void *handle[2];
    uint32_t r = hk_open(handle, p, work, WORK_PAGE);
    assert(r == 0);
    assert(g_open_work && g_open_work != work && g_open_sz >= guest_need);
    assert(g_open_sz >= guest_need); /* the stub memalign ignores alignment */
    free(raw);
    /* Close releases the backed buffer (the stub's handle[0] is the slot's). */
    hk_close(handle[0], NULL);
    assert(!g_ar[0].owned && !g_ar[0].handle[0]);
    /* A buffer that already fits is passed through untouched. */
    size_t big = guest_need + WORK_PAGE;
    raw = malloc(2 * WORK_PAGE + guest_need);
    assert(raw);
    work = (void *)(((uintptr_t)raw + WORK_PAGE - 1) & ~(uintptr_t)(WORK_PAGE - 1));
    r = hk_open(handle, p, work, big);
    assert(r == 0 && g_open_work == work && g_open_sz == big);
    hk_close(handle[0], NULL);
    free(raw);
}

/* The event form (hk_open_ev) and the idempotent no-event hook under it. The
   SDK's with-event overload opens through the no-event one and then re-reads
   the parameter it was given, so the hook hands it a CPU + manual copy: the
   nested hook sees CPU + manual, records the slot once and leaves the work
   backing to the outer hook, which still has the game's device. The slot gets
   the game's event, signalled once per rendered frame and cleared by Update,
   and close clears it before the SDK destroys it. */
static int g_ev_calls, g_sig_calls, g_clear_calls;
static void *g_sig_ev, *g_clear_ev;
static uint32_t stub_open_ev(void **handle, void *ev, const uint8_t *param, void *work, size_t sz)
{
    (void)ev;
    g_ev_calls++;
    /* the SDK's with-event overload: the no-event open with the parameter it
       was given, then its branch on that parameter */
    return hk_open(handle, param, work, sz);
}
static uint32_t stub_update(uint8_t *sys, void *o, size_t on, void *p, size_t pn, const void *in,
                            size_t inn)
{
    (void)sys;
    (void)o;
    (void)on;
    (void)p;
    (void)pn;
    (void)in;
    (void)inn;
    return 0;
}
static void stub_clear(void *ev)
{
    g_clear_calls++;
    g_clear_ev = ev;
}
static void stub_signal(void *ev)
{
    g_sig_calls++;
    g_sig_ev = ev;
}

static int slot_of(const void *handle)
{
    for (int i = 0; i < AR_MAX; i++) {
        if (g_ar[i].handle[0] == handle) {
            return i;
        }
    }
    return -1;
}

static void test_hk_open_event(void)
{
    O2nAudRenSdk sdk;
    memset(&sdk, 0, sizeof sdk);
    sdk.open = (uint64_t)(uintptr_t)stub_open;
    sdk.open_ev = (uint64_t)(uintptr_t)stub_open_ev;
    sdk.work_size = (uint64_t)(uintptr_t)stub_work_size;
    sdk.close = (uint64_t)(uintptr_t)stub_close;
    sdk.update = (uint64_t)(uintptr_t)stub_update;
    sdk.clear_event = (uint64_t)(uintptr_t)stub_clear;
    sdk.signal_event = (uint64_t)(uintptr_t)stub_signal;
    o2n_audren_set_sdk(&sdk);

    /* A DSP parameter (device 0, mode 0) the game sized from the SDK's own
       answer, with a one-page buffer: the hook backs it. */
    uint8_t p[P_SIZE];
    memset(p, 0, sizeof p);
    *(uint32_t *)(p + 0x34) = 0x31564552;
    size_t need = o2n_audren_work_size(p, 0x31564552);
    assert(need > 0);
    void *raw = malloc((size_t)2 * WORK_PAGE + need);
    assert(raw);
    void *work = (void *)(((uintptr_t)raw + WORK_PAGE - 1) & ~(uintptr_t)(WORK_PAGE - 1));
    void *handle[2] = {NULL, NULL};
    uint8_t ev[0x80];
    memset(ev, 0, sizeof ev);
    for (int i = 0; i < AR_MAX; i++) {
        assert(!g_ar[i].handle[0]);
    }
    g_ev_calls = g_open_calls = 0;
    assert(hk_open_ev(handle, ev, p, work, WORK_PAGE) == 0);
    /* The game's parameter is untouched and the copy the SDK sees is CPU +
       manual, so the SDK takes its manual branch and creates the game's
       event. */
    assert(*(int32_t *)(p + P_DEVICE) == 0 && *(int32_t *)(p + P_MODE) == 0);
    assert(*(int32_t *)(g_open_param + P_DEVICE) == 1);
    assert(*(int32_t *)(g_open_param + P_MODE) == 1);
    /* The nested no-event open ran once and recorded one slot; the outer hook
       backed the buffer for it (the game's device was still 0). */
    assert(g_ev_calls == 1 && g_open_calls == 1);
    assert(handle[0] == g_last_handle);
    assert(g_open_work && g_open_work != work && g_open_sz >= need);
    g_slot = slot_of(handle[0]);
    assert(g_slot >= 0);
    int open_slots = 0;
    for (int i = 0; i < AR_MAX; i++) {
        open_slots += g_ar[i].handle[0] != NULL;
    }
    assert(open_slots == 1); /* the nested open recorded the renderer once */
    assert(g_ar[g_slot].manual == 0);          /* the runtime renders it */
    assert(g_ar[g_slot].ev == ev);             /* the game's event */
    assert(g_ar[g_slot].owned == g_open_work); /* freed at close */
    /* One rendered frame signals the event once. */
    g_sig_calls = 0;
    ar_signal(&g_ar[g_slot]);
    assert(g_sig_calls == 1 && g_sig_ev == ev);
    /* The first Update names the renderer's system and clears its event, so the
       game's next wait blocks until a frame rendered after it. */
    uint8_t sys[0x40];
    memset(sys, 0, sizeof sys);
    g_clear_calls = 0;
    assert(hk_update(sys, NULL, 0, NULL, 0, NULL, 0) == 0);
    assert(g_ar[g_slot].sys == sys);
    assert(g_clear_calls == 1 && g_clear_ev == ev);
    /* Close clears the event and the system before the SDK destroys them, and
       nothing signals afterwards. */
    g_close_ev_clear = g_close_sys_clear = 0;
    hk_close(handle[0], NULL);
    assert(g_close_ev_clear && g_close_sys_clear);
    assert(g_ar[g_slot].handle[0] == NULL && g_ar[g_slot].ev == NULL);
    g_sig_calls = 0;
    ar_signal(&g_ar[g_slot]);
    assert(g_sig_calls == 0);
    free(raw);

    /* A game that asks for CPU + manual itself keeps the SDK's contract: the
       nested hook patches nothing (the copy is idempotent), there is no work
       backing, the slot stays the game's, and no event is signalled for it. */
    uint8_t pm[P_SIZE];
    memset(pm, 0, sizeof pm);
    *(int32_t *)(pm + P_DEVICE) = 1;
    *(int32_t *)(pm + P_MODE) = 1;
    *(uint32_t *)(pm + 0x34) = 0x31564552;
    void *hm[2] = {NULL, NULL};
    uint8_t ev2[0x80];
    memset(ev2, 0, sizeof ev2);
    raw = malloc((size_t)2 * WORK_PAGE + need);
    assert(raw);
    work = (void *)(((uintptr_t)raw + WORK_PAGE - 1) & ~(uintptr_t)(WORK_PAGE - 1));
    g_ev_calls = g_open_calls = 0;
    assert(hk_open_ev(hm, ev2, pm, work, need + WORK_PAGE) == 0);
    assert(g_ev_calls == 1 && g_open_calls == 1);
    assert(memcmp(g_open_param, pm, P_SIZE) == 0); /* the parameter as the game built it */
    assert(g_open_work == work && g_open_sz == need + WORK_PAGE);
    int slot2 = slot_of(hm[0]);
    assert(slot2 >= 0 && g_ar[slot2].handle[0] == hm[0]);
    assert(g_ar[slot2].manual == 1 && g_ar[slot2].ev == NULL && !g_ar[slot2].owned);
    g_sig_calls = 0;
    ar_signal(&g_ar[slot2]);
    assert(g_sig_calls == 0);
    g_slot = slot2;
    g_close_ev_clear = g_close_sys_clear = 0;
    hk_close(hm[0], NULL);
    assert(g_close_ev_clear && g_close_sys_clear);
    free(raw);
}

/* hk_open must keep the audio dump the render thread already started: the
   render thread is up before the game opens its renderer, so its first frames
   are in audio.raw, and a memset over the slot once took the file, the
   seconds and the sample count with it. On the console that ended the dump
   at the game's first open (0.7 s of leading silence), and its per-second
   peak/rms lines never appeared. */
static void test_hk_open_keeps_dump(void)
{
    O2nAudRenSdk sdk;
    memset(&sdk, 0, sizeof sdk);
    sdk.open = (uint64_t)(uintptr_t)stub_open;
    sdk.work_size = (uint64_t)(uintptr_t)stub_work_size;
    sdk.close = (uint64_t)(uintptr_t)stub_close;
    o2n_audren_set_sdk(&sdk);
    assert(!g_ar[0].handle[0]); /* the earlier tests closed their slots */
    AudRen *a = &g_ar[0];
    FILE *sentinel = (FILE *)(uintptr_t)0x1234;
    a->dump = sentinel;
    a->dump_seconds = 30;
    a->dump_samples = 48000 * 3;
    uint8_t p[P_SIZE];
    memset(p, 0, sizeof p);
    *(uint32_t *)(p + 0x34) = 0x31564552;
    size_t need = o2n_audren_work_size(p, 0x31564552);
    assert(need > 0);
    void *raw = malloc((size_t)2 * WORK_PAGE + need);
    assert(raw);
    void *work = (void *)(((uintptr_t)raw + WORK_PAGE - 1) & ~(uintptr_t)(WORK_PAGE - 1));
    void *handle[2] = {NULL, NULL};
    assert(hk_open(handle, p, work, need + WORK_PAGE) == 0);
    assert(a->dump == sentinel);
    assert(a->dump_seconds == 30);
    assert(a->dump_samples == 48000 * 3);
    /* The renderer's own state is fresh, and close leaves the dump alone. */
    assert(a->handle[0] == handle[0] && !a->sys && !a->sink_logged);
    hk_close(handle[0], NULL);
    assert(a->dump == sentinel);
    a->dump = NULL;
    a->dump_seconds = 0;
    a->dump_samples = 0;
    free(raw);
}

/* The render loop must end a catch-up burst at the queue target: a hitch that
   hands back every block may only refill the 15 ms in front of the output,
   then the loop waits again. Without that bound the loop mixed released
   blocks back to back for as long as the output kept releasing, which on
   Fire Emblem held a core (and the audio thread at priority 0x14 never
   started, so the boot hung instead). */
static void test_render_budget(void)
{
    /* The target bounds the burst, not the free blocks. */
    assert(ar_render_budget(0, NBUF) == AUD_KEEP);
    assert(ar_render_budget(AUD_KEEP - 1, NBUF) == 1);
    assert(ar_render_budget(AUD_KEEP, NBUF) == 0);
    assert(ar_render_budget(AUD_KEEP + 3, NBUF) == 0);
    /* No free block: nothing may be mixed even with the queue empty. */
    assert(ar_render_budget(0, 0) == 0);
    assert(ar_render_budget(AUD_KEEP - 1, 0) == 0);

    /* A hitch released all four blocks at once. The loop mixes until the
       queue is back at its target, one block stays free, and the next
       iteration must wait (or it would mix without bound). */
    int queued = 0, mixed = 0;
    for (;;) {
        int budget = ar_render_budget(queued, NBUF - queued);
        if (budget <= 0) {
            break;
        }
        queued++;
        mixed++;
        assert(mixed <= NBUF);
    }
    assert(queued == AUD_KEEP);
    assert(mixed == AUD_KEEP);
    assert(NBUF - queued == 1);

    /* Steady state: one release, one frame, then wait again. */
    queued = AUD_KEEP - 1;
    assert(ar_render_budget(queued, NBUF - queued) == 1);
    assert(ar_render_budget(queued + 1, NBUF - queued - 1) == 0);
}

/* The released audout buffer is one of the runtime's blocks by the samples it
   carries, not by the struct the service answered with: the render thread
   looks it up to mark the block free again (a block left out of the queue is
   never played again). */
static void test_aud_block(void)
{
    void *saved[NBUF];
    for (int i = 0; i < NBUF; i++) {
        saved[i] = g_audbuf[i].buffer;
        g_audbuf[i].buffer = (void *)(uintptr_t)(0x1000 + 0x100 * (uintptr_t)i);
    }
    for (int i = 0; i < NBUF; i++) {
        assert(aud_block_of(g_audbuf[i].buffer) == i);
    }
    assert(aud_block_of((void *)(uintptr_t)0x9000) == -1);
    assert(aud_block_of(NULL) == -1);
    for (int i = 0; i < NBUF; i++) {
        g_audbuf[i].buffer = saved[i];
    }
}

static void test_downmix(void)
{
    /* Six channels: front-left, front-right, center, LFE, back-left,
       back-right. The stereo fold is the system default Q15 downmix. */
    enum { N = 4 };
    int32_t fl[N] = {1000, -2000, 3000, -4000};
    int32_t fr[N] = {500, 600, 700, 800};
    int32_t ce[N] = {10, 20, 30, 40};
    int32_t lf[N] = {1, 2, 3, 4};
    int32_t bl[N] = {-5, -6, -7, -8};
    int32_t br[N] = {9, 10, 11, 12};
    const int32_t *ch[6] = {fl, fr, ce, lf, bl, br};
    int32_t out[8 * N];
    ar_downmix(ch, 6, N, out);
    for (int s = 0; s < N; s++) {
        /* the six channels pass through unchanged */
        assert(out[8 * s + 0] == fl[s]);
        assert(out[8 * s + 1] == fr[s]);
        assert(out[8 * s + 2] == ce[s]);
        assert(out[8 * s + 3] == lf[s]);
        assert(out[8 * s + 4] == bl[s]);
        assert(out[8 * s + 5] == br[s]);
        int64_t cc = (int64_t)ce[s] * 23167 + (int64_t)lf[s] * 8224;
        int32_t want_l = (int32_t)(((int64_t)fl[s] * 32768 + cc + (int64_t)bl[s] * 23167) >> 15);
        int32_t want_r = (int32_t)(((int64_t)fr[s] * 32768 + cc + (int64_t)br[s] * 23167) >> 15);
        assert(out[8 * s + 6] == want_l);
        assert(out[8 * s + 7] == want_r);
    }

    /* Two channels: the back four are silent and the fold is the front pair. */
    const int32_t *ch2[6] = {fl, fr, ce, lf, bl, br};
    int32_t out2[8 * N];
    ar_downmix(ch2, 2, N, out2);
    for (int s = 0; s < N; s++) {
        assert(out2[8 * s + 0] == fl[s]);
        assert(out2[8 * s + 1] == fr[s]);
        for (int j = 2; j < 6; j++) {
            assert(out2[8 * s + j] == 0);
        }
        assert(out2[8 * s + 6] == fl[s]);
        assert(out2[8 * s + 7] == fr[s]);
    }

    /* One channel: both sides carry it. */
    const int32_t *ch1[6] = {fl, fr, ce, lf, bl, br};
    int32_t out1[8 * N];
    ar_downmix(ch1, 1, N, out1);
    for (int s = 0; s < N; s++) {
        assert(out1[8 * s + 6] == fl[s]);
        assert(out1[8 * s + 7] == fl[s]);
    }
}

static void test_up_3_2(void)
{
    /* A constant input resamples to the same constant once the 15-tap
       history is full: the taps sum to 1, so the output is the input. The
       first RS_T - 1 outputs read the zeroed history and are not checked. */
    enum { N = 30, NCH = 8 };
    int32_t in[N * NCH], out[3 * N * NCH + 16];
    int32_t buf[NCH * 15 + N * NCH];
    memset(buf, 0, sizeof buf);
    for (int i = 0; i < N * NCH; i++) {
        in[i] = 12345;
    }
    uint32_t m = ar_up_3_2(buf, 0, in, N, out, NCH);
    assert(m == (N * 3) / 2); /* 32 kHz -> 48 kHz: 1.5x */
    for (uint32_t i = 2 * (RS_T - 1) * NCH; i < m * NCH; i++) {
        int32_t d = out[i] - 12345;
        assert(d >= -1 && d <= 1); /* past the warm-up the taps sum to 1 */
    }

    /* The position carries across frames: a second call continues the phase,
       and the steady-state output stays at the input level. */
    uint32_t pos = 0;
    uint32_t total = 0;
    for (int f = 0; f < 3; f++) {
        uint32_t mm = ar_up_3_2(buf, pos, in, N, out, NCH);
        pos = pos + 2 * mm - 3 * N; /* the phase ar_capture_sink carries: 2 per output */
        total += mm;
        assert(mm > 0 && mm <= (N * 3) / 2); /* 1.5x, phase-dependent */
        for (uint32_t i = 2 * (RS_T - 1) * NCH; i < mm * NCH; i++) {
            int32_t d = out[i] - 12345;
            assert(d >= -1 && d <= 1);
        }
    }
    /* 32 kHz -> 48 kHz is exactly 3:2 here, so three frames of 30 samples
       produce 135 outputs and the phase comes back to the frame start. A
       position advanced by 3 outputs instead of 2 drops phases. */
    assert(total == 3 * ((N * 3) / 2));
    assert(pos == 0);

    /* The static taps equal the windowed-sinc the old sin/cos code built,
       to within 1e-6 (the filter is fixed: 0.9 cutoff, 16 taps, three
       phases of the 3:2 ratio). */
    for (int p = 0; p < 3; p++) {
        double sum = 0, w[RS_T];
        for (int k = 0; k < RS_T; k++) {
            double x = p / 3.0 + RS_T / 2 - 1 - k, fc = 0.9,
                   s = x == 0 ? fc : sin(M_PI * fc * x) / (M_PI * x);
            double t = (x + RS_T / 2) / RS_T,
                   win = 0.42 - 0.5 * cos(2 * M_PI * t) + 0.08 * cos(4 * M_PI * t);
            w[k] = s * win;
            sum += w[k];
        }
        for (int k = 0; k < RS_T; k++) {
            double ref = w[k] / sum;
            assert(k_h[p][k] == (float)ref || fabs((double)k_h[p][k] - ref) <= 1e-6);
        }
    }
}

static void test_capture(void)
{
    /* A DeviceSink command in the 16-byte header layout (g_hdr6 = 0,
       g_hdr21 = 0): the sink body starts at the command, inputs at +0x130,
       the channel indices at +0x134. */
    g_hdr6 = 0;
    g_hdr21 = 0;
    g_sink4 = 0;
    g_sink5 = 0;
    g_sink_id = 0x13;

    enum { N = 240, NCH = 6 };
    int32_t mix[NCH * N];
    for (int c = 0; c < NCH; c++) {
        for (int s = 0; s < N; s++) {
            mix[c * N + s] = 1000 * (c + 1) + s;
        }
    }
    /* The command: a 0x148-byte DeviceSink, on, six inputs 0..5, rate 48000,
       240 samples per frame. */
    uint8_t cmd[0x148];
    memset(cmd, 0, sizeof cmd);
    *(int16_t *)(cmd + 6) = 0x148;          /* size (16 layout: at +6) */
    *(int16_t *)(cmd + 0) = 0x13;           /* id (16 layout: byte 5 is the id) */
    cmd[5] = 0x13;                          /* id byte */
    cmd[4] = 1;                             /* on */
    *(uint32_t *)(cmd + 0x130) = NCH;       /* six inputs */
    for (int j = 0; j < 6; j++) {
        *(int16_t *)(cmd + 0x134 + 2 * j) = (int16_t)j; /* channel indices */
    }

    AudRen a;
    memset(&a, 0, sizeof a);
    int16_t dst[FRAME_MAX * 2];
    int n = ar_capture_sink(&a, cmd, 48000, N, mix, dst);
    assert(n == N); /* 48 kHz: no resample, one frame out */
    /* The stereo fold of the six channels at sample 0: the downmix of
       1000, 2000, 3000, 4000, 5000, 6000 with the Q15 coefficients. */
    assert(dst[0] == 7659 || dst[0] == 7658 || dst[0] == 7660);

    /* A zero input count yields nothing. */
    *(uint32_t *)(cmd + 0x130) = 0;
    AudRen b;
    memset(&b, 0, sizeof b);
    assert(ar_capture_sink(&b, cmd, 48000, N, mix, dst) == 0);

    /* An unsupported rate yields nothing. */
    *(uint32_t *)(cmd + 0x130) = NCH;
    AudRen c;
    memset(&c, 0, sizeof c);
    assert(ar_capture_sink(&c, cmd, 44100, N, mix, dst) == 0);
}

/* A DeviceSink command list in the SDK 16-byte header layout, as the game's
   renderer generates it: mix buffer base and rate in the list header, one
   command (ID 0x13, 0x148 bytes) naming the six inputs 0..5. */
static size_t sink_list(uint8_t *cl, size_t cap, const int32_t *mix, uint32_t samples,
                        uint32_t rate)
{
    assert(cap >= 0x20 + 0x148);
    memset(cl, 0, cap);
    *(uint32_t *)(cl + 4) = 1; /* one command */
    *(const int32_t **)(cl + 8) = mix;
    *(uint32_t *)(cl + 0x14) = samples;
    *(uint32_t *)(cl + 0x18) = rate;
    uint8_t *c = cl + 0x20;
    *(uint32_t *)c = 0xcafebabeu;
    c[4] = 1; /* enabled */
    c[5] = 0x13;
    *(int16_t *)(c + 6) = 0x148;
    *(uint32_t *)(c + 0x130) = 6;
    for (int j = 0; j < 6; j++) {
        *(int16_t *)(c + 0x134 + 2 * j) = (int16_t)j;
    }
    return 0x20 + 0x148;
}

/* A 1 kHz sine of amplitude 16000 on the front pair (the two channels the
   stereo fold passes at full level), zero on the other four, starting at
   sample `first` of the stream. */
static void sine_fill(int32_t *mix, uint32_t samples, uint32_t rate, uint64_t first)
{
    for (uint32_t s = 0; s < samples; s++) {
        int32_t v =
            (int32_t)lround(16000.0 * sin(2 * M_PI * 1000.0 * (double)(first + s) / rate));
        mix[s] = v;           /* channel 0: front left */
        mix[samples + s] = v; /* channel 1: front right */
        for (uint32_t c = 2; c < 6; c++) {
            mix[c * samples + s] = 0;
        }
    }
}

/* The amplitude of a tone in the left channel of interleaved stereo PCM16
   over n samples (a single-bin DFT). A 5 ms window of 48 kHz samples holds
   exactly 5 cycles of 1 kHz, so the bin is exact. */
static double tone_mag(const int16_t *pcm, uint32_t n, double freq, double rate)
{
    double re = 0, im = 0;
    for (uint32_t s = 0; s < n; s++) {
        double a = 2 * M_PI * freq * (double)s / rate;
        re += pcm[2 * s] * cos(a);
        im -= pcm[2 * s] * sin(a);
    }
    return sqrt(re * re + im * im) * 2 / n;
}

static void peak_rms(const int16_t *pcm, uint32_t n, int *peak, double *rms)
{
    int p = 0;
    double sq = 0;
    for (uint32_t s = 0; s < n * 2; s++) {
        int v = pcm[s];
        int m = v < 0 ? -v : v;
        if (m > p) {
            p = m;
        }
        sq += (double)v * v;
    }
    *peak = p;
    *rms = sqrt(sq / (2.0 * n));
}

/* The whole path the render thread takes: the game's six mix buffers -> the
   DeviceSink capture (6 -> 2 downmix, 3:2 resample) -> the block audout
   plays. A 1 kHz sine on the front pair has to come out as a 1 kHz sine of
   the same level: the output was once the raw 8-channel int32 mix buffer
   read as int16, which is static. */
static void test_sine_output(void)
{
    static uint8_t cl[0x20 + 0x148] __attribute__((aligned(16)));
    static int32_t mix[6 * FRAME_MAX]; /* six channels at either rate */
    static int16_t out[FRAME_MAX * 2];
    AudRen a;
    memset(&a, 0, sizeof a);

    /* 48 kHz in, 48 kHz out: 240 samples per frame. */
    sine_fill(mix, 240, 48000, 0);
    size_t len = sink_list(cl, sizeof cl, mix, 240, 48000);
    int n = capture(&a, cl, len, a.stereo);
    assert(n == 240);
    size_t bytes = ar_output_pcm(&a, n, out, sizeof out);
    assert(bytes == 240 * 2 * sizeof(int16_t));
    /* The block audout gets is the sink's stereo fold, sample for sample. */
    assert(memcmp(out, a.stereo, bytes) == 0);
    int peak48 = 0;
    double rms48 = 0;
    peak_rms(out, 240, &peak48, &rms48);
    assert(peak48 > 15000 && peak48 <= 16500); /* 16000, sampled every 20 degrees */
    assert(rms48 > 10500 && rms48 < 12000);    /* 16000 / sqrt(2) */
    /* The output is the 1 kHz tone at its input level: 5 cycles into the
       48 kHz window land on the 1 kHz bin, and a wrong sample rate (or a
       planar fold read as interleaved) moves the energy elsewhere. */
    double a1k = tone_mag(out, 240, 1000, 48000);
    assert(a1k > 15600 && a1k <= 16400); /* 16000, within a percent */
    assert(tone_mag(out, 240, 800, 48000) < 500);
    assert(tone_mag(out, 240, 1200, 48000) < 500);

    /* A frame with no sink output is 5 ms of silence, never stale samples. */
    memset(out, 0x7f, sizeof out);
    assert(ar_output_pcm(&a, 0, out, sizeof out) == 240 * 2 * sizeof(int16_t));
    for (int i = 0; i < 240 * 2; i++) {
        assert(out[i] == 0);
    }

    /* 32 kHz in: 160 samples per frame, resampled 3:2 to 240 at 48 kHz. The
       first frames fill the resampler's 15-sample history, so the last one is
       the steady state; the phase must carry over without dropping a frame. */
    AudRen b;
    memset(&b, 0, sizeof b);
    for (int f = 0; f < 6; f++) {
        sine_fill(mix, 160, 32000, (uint64_t)f * 160);
        len = sink_list(cl, sizeof cl, mix, 160, 32000);
        n = capture(&b, cl, len, b.stereo);
        assert(n == 240);
        bytes = ar_output_pcm(&b, n, out, sizeof out);
        assert(bytes == 240 * 2 * sizeof(int16_t));
    }
    int peak32 = 0;
    double rms32 = 0;
    peak_rms(out, 240, &peak32, &rms32);
    assert(peak32 > 14000 && peak32 <= 17000);
    assert(rms32 > 10000 && rms32 < 12500);
    /* Still 1 kHz after 3:2: a resampler that dropped or repeated a phase
       would chirp, putting its energy off the bin. */
    double b1k = tone_mag(out, 240, 1000, 48000);
    assert(b1k > 15200 && b1k <= 16600);
    assert(tone_mag(out, 240, 800, 48000) < 700);
    /* The same level as the 48 kHz path (the taps sum to 1): within 5%. */
    assert(b1k >= a1k * 95 / 100 && b1k <= a1k * 105 / 100);
}

#include "../src/runtime/hook.c"

/* The branch target of a b/bl at `from`: its sign-extended imm26, times 4. */
static int64_t b_target(uint64_t from, uint32_t insn)
{
    int64_t imm = (int64_t)(insn & 0x03FFFFFFu);
    if (imm & 0x02000000) {
        imm -= 0x04000000;
    }
    return (int64_t)from + imm * 4;
}

/* o2n_hook_install_tramp: the entry patch and its trampoline. The entry of a
   sample function (stp x29, x30, [sp, #-0x30]!) becomes a branch to a veneer
   that reaches the hook, and the trampoline holds the displaced instructions
   and a branch back to the instruction after them, so the hook can call it as
   its original without recursing into itself. */
static void test_hook_tramp(void)
{
    enum { ENTRY = 0x40, IMG_ADDR = 0x100000, HOOK = IMG_ADDR + 0x2000 };
    static uint8_t img[0x100];
    static uint32_t patch[16];
    O2nRewriteTarget t = {
        .patch = patch,
        .patch_cap = sizeof patch / sizeof patch[0],
        .patch_addr = IMG_ADDR + 0x1000,
    };
    char err[192] = "";
    uint64_t tramp = 0;

    /* One displaced instruction: the stp does not use the pc. */
    memset(img, 0, sizeof img);
    o2n_wr32(img + ENTRY, 0xA9BD7BFDu); /* stp x29, x30, [sp, #-0x30]! */
    assert(o2n_hook_install_tramp(img, sizeof img, IMG_ADDR, &t, "sample_fn", ENTRY, 7, HOOK, 1,
                                  &tramp, err, sizeof err));
    /* The veneer: movz w17, #7; ldr x16, .+12; br x16; udf; .quad hook. */
    assert(patch[0] == (0x52800011u | (7u << 5)));
    assert(patch[1] == 0x58000070u);
    assert(patch[2] == 0xD61F0200u);
    assert(patch[3] == 0u);
    assert(o2n_rd64(patch + 4) == HOOK);
    /* The entry branches to the veneer; the trampoline follows it: the
       displaced stp, then a branch to entry + 4. */
    assert(tramp == t.patch_addr + 6 * 4);
    assert(b_target(IMG_ADDR + ENTRY, o2n_rd32(img + ENTRY)) == (int64_t)t.patch_addr);
    assert(o2n_rd32(patch + 6) == 0xA9BD7BFDu);
    assert(b_target(tramp + 4, o2n_rd32(patch + 7)) == IMG_ADDR + ENTRY + 4);
    assert(t.patch_used == 8);

    /* Two displaced instructions: both move, and the branch lands after
       them. */
    memset(img, 0, sizeof img);
    o2n_wr32(img + ENTRY, 0xD503237Fu);     /* pacibsp */
    o2n_wr32(img + ENTRY + 4, 0xA9BD7BFDu); /* stp x29, x30, [sp, #-0x30]! */
    t.patch_used = 0;
    assert(o2n_hook_install_tramp(img, sizeof img, IMG_ADDR, &t, "sample_fn", ENTRY, 0, HOOK, 2,
                                  &tramp, err, sizeof err));
    assert(tramp == t.patch_addr + 6 * 4);
    assert(o2n_rd32(patch + 6) == 0xD503237Fu);
    assert(o2n_rd32(patch + 7) == 0xA9BD7BFDu);
    assert(b_target(tramp + 8, o2n_rd32(patch + 8)) == IMG_ADDR + ENTRY + 8);
    assert(o2n_rd32(patch + 9) == 0u);
    assert(b_target(IMG_ADDR + ENTRY, o2n_rd32(img + ENTRY)) == (int64_t)t.patch_addr);
    assert(t.patch_used == 10);

    /* An instruction that uses the pc cannot move: the install is refused
       with the symbol and the instruction, and the entry is left alone. */
    memset(img, 0, sizeof img);
    o2n_wr32(img + ENTRY, 0x90000000u); /* adrp x0, ... */
    t.patch_used = 0;
    err[0] = 0;
    assert(!o2n_hook_install_tramp(img, sizeof img, IMG_ADDR, &t, "sample_fn", ENTRY, 0, HOOK, 1,
                                   &tramp, err, sizeof err));
    assert(strstr(err, "sample_fn") != NULL);
    assert(strstr(err, "adrp") != NULL);
    assert(o2n_rd32(img + ENTRY) == 0x90000000u);
    assert(t.patch_used == 0);
}

static void test_resp_voices(void)
{
    /* A response whose header leads to a voices section of 64 entries, then a
       resources section of the same size. The voice section sits after the
       behaviour and pool sections only: reading it after the resources (as
       this did) landed in them, and the section's size in bytes was read as
       its entry count (0x400 "voices"). */
    enum { NV = 64 };
    uint8_t buf[RESP_HEADER + 0x20 + 8 + NV * RESP_VOICE + NV * RESP_VOICE];
    memset(buf, 0, sizeof buf);
    uint32_t behav = 0x20, pools = 8, vsz = NV * RESP_VOICE, res = NV * RESP_VOICE;
    memcpy(buf + RESP_BEHAVIOUR, &behav, 4);
    memcpy(buf + RESP_POOLS, &pools, 4);
    memcpy(buf + RESP_VOICES, &vsz, 4);
    memcpy(buf + RESP_RESOURCES, &res, 4);
    uint64_t voff = 0, n = 0;
    assert(resp_voices(buf, sizeof buf, &voff, &n) == 1);
    assert(voff == RESP_HEADER + behav + pools);
    assert(n == NV);

    /* The entry at that offset is the voice's. */
    uint64_t played = 240;
    uint32_t consumed = 1;
    memcpy(buf + voff + 5 * RESP_VOICE, &played, 8);
    memcpy(buf + voff + 5 * RESP_VOICE + 8, &consumed, 4);
    assert(*(uint64_t *)(void *)(buf + voff + 5 * RESP_VOICE) == 240);

    /* No voices, a section past the buffer, and a buffer too short for the
       header are all rejected rather than read. */
    uint32_t none = 0;
    memcpy(buf + RESP_VOICES, &none, 4);
    assert(!resp_voices(buf, sizeof buf, &voff, &n));
    memcpy(buf + RESP_VOICES, &vsz, 4);
    assert(!resp_voices(buf, RESP_HEADER + behav + pools, &voff, &n));
    assert(!resp_voices(buf, RESP_HEADER, &voff, &n));
    assert(!resp_voices(NULL, sizeof buf, &voff, &n));

    /* A buffer that ends inside the section yields the entries it holds. */
    assert(resp_voices(buf, RESP_HEADER + behav + pools + 3 * RESP_VOICE + 8, &voff, &n) == 1);
    assert(n == 3);
}

static void test_update_lock_read(void)
{
    /* AudioRenderSystem::UpdateImpl's own prologue (sdk 22.2, the game's sdk
       module at +0x237930): the lock is `this` plus 0x2d8, called at the
       first bl. A fixed +0x2d0 (SDK 19.3 to 21.4) is the member before it:
       locking there excludes nothing and writes a lock word into it. The read
       used to be handed a symbol name instead of code, so it never found any
       offset and always kept the guess. */
    static const uint32_t impl[] = {
        0xd503237f, /* pacibsp */
        0xd10483ff, /* sub sp, sp, #0x120 */
        0xa90c7bfd, /* stp x29, x30, [sp, #192] */
        0x910303fd, /* add x29, sp, #0xc0 */
        0xaa0003f3, /* mov x19, x0 */
        0x910b6000, /* add x0, x0, #0x2d8 */
        0x9418847c, /* bl 0x858b60 */
    };
    size_t off = 0;
    int os = 0;
    assert(lock_in(impl, 0, &off, &os) == 2); /* read, the GOT slot not checked */
    assert(off == 0x2d8);
    assert(!os);
    assert(lock_in(NULL, 0, &off, &os) == 0);
    /* An offset added from something other than `this` is not the lock. */
    static const uint32_t other[] = {
        0xaa0003f3, /* mov x19, x0 */
        0xaa0103e0, /* mov x0, x1 */
        0x9418847c, /* bl */
    };
    assert(lock_in(other, 0, &off, &os) == 0);
}

int main(void)
{
    test_work_size();
    test_hk_open_backs();
    test_hk_open_event();
    test_hk_open_keeps_dump();
    test_hk_work_size();
    test_render_budget();
    test_aud_block();
    test_downmix();
    test_up_3_2();
    test_capture();
    test_sine_output();
    test_hook_tramp();
    test_resp_voices();
    test_update_lock_read();
    return 0;
}
