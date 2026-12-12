/*
 * The game's own SDK audio renderer, run in CPU + manual mode, with its
 * DeviceSink output played through libnx's audout (o2n/audren_cpu.h).
 *
 * Ported from nxnative's dm/host/hle_audren.c (MIT; Copyright (c) 2026
 * seedds): its CPU + manual forcing (cpu_manual), the work-buffer contract
 * (dm_audren_work_size / ar_service_work_size), the render thread's pacing
 * (render_main, with AUD_KEEP blocks of output queued), the update lock read
 * off the SDK's code (lock_in / update_lock), the AudioRenderSystem offset read
 * off ExecuteAudioRendererRendering (impl_sys_off) and the DeviceSink capture
 * (capture, with its header-layout detection and 6 -> 2 downmix). The host
 * output (dm_pcmout) is replaced by audout; the render thread is a libnx
 * thread, not a guest thread.
 *
 * The hooks run on game threads (GAME_THREAD_OBJS): no libnx state and no
 * newlib other than memcpy / memset; the render thread is a runtime thread
 * and may use libnx.
 */
#ifndef _GNU_SOURCE /* the toolchain may define it already (glibc's math.h
                    * hides M_PI without it) */
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "o2n/audren_cpu.h"
#include "o2n/boot.h"
#include "o2n/log.h"
#include "o2n/spin.h"
#include "o2n/arena.h"
#include "o2n/util.h"

/* AudioRendererParameter: the two fields the CPU + manual mode sets. SDK 16's
   struct is 0x38 bytes; SDK 8's has one more word (its revision at +0x38),
   so the copy is 0x40 bytes and the SDK reads only its own size of it. */
enum {
    P_DEVICE = 0x2c, /* renderingDevice: 1 CPU */
    P_MODE = 0x30,   /* executionMode: 1 manual */
    P_SIZE = 0x40,
    WORK_PAGE = 0x1000,
    FRAME_MAX = 1024, /* samples per frame at 48 kHz (5 ms) */
    NBUF = 4,         /* audout buffers in flight */
    OUT_FRAME = 240,  /* 5 ms of 48 kHz stereo in an audout block */
    AR_MAX = 4,
};

/* The renderer state (nxnative's ar_t, minus its guest-thread fields). */
typedef struct {
    void *handle[2];   /* AudioRendererHandle; handle[0] NULL: a free slot */
    uint8_t *sys;      /* its AudioRenderSystem, from its first render or update */
    _Atomic(void *) ev; /* the game's renderer event (the event form of the open):
                         * the render thread signals it once per rendered frame */
    _Atomic int open;
    int manual;        /* opened explicitly as CPU + manual: the game drives it */
    void *owned;       /* the work buffer hk_open or hk_open_ev backed, freed at close */
    int32_t frame[FRAME_MAX * 8]; /* six channels plus their stereo fold */
    int16_t stereo[FRAME_MAX * 2]; /* the stereo fold for audout */
    _Atomic uint64_t frames, nonsilent, updates, renders;
    uint64_t last_r;
    int updated;
    /* The samples the last frame produced, when a game thread rendered it
       through ExecuteAudioRendererRendering: the render loop plays that block
       instead of mixing one, so the frame is not thrown away and the voices
       are not advanced twice. A separate buffer because that call can nest
       inside Update (which holds mu): taking mu here would deadlock. */
    _Atomic int sink_n;
    int16_t game_pcm[FRAME_MAX * 2];
    /* The update's response voice section, read on the game thread after the
       SDK's Update ran: whether a voice the game started is told how much of
       its wave buffer played, which is what tells the game a one-shot voice
       is done (and lets it start the next sound effect). */
    struct {
        uint64_t at;     /* the update count the last response summary was for */
        uint32_t logs;   /* response summaries logged so far */
        uint32_t bad;    /* updates whose response did not fit its buffer */
        uint32_t res;    /* the SDK update's first nonzero result, logged once */
        uint32_t hdr;    /* the response header has been logged */
    } resp;
    O2nSpin mu; /* serializes a render and its event signal against Update's clear,
                 * and Close's clearing of sys and ev against the render thread */
    int sink_logged;
    int32_t up_buf[8 * (15 + FRAME_MAX)]; /* up_3_2's last samples and position */
    uint32_t up_pos;
    /* audio_dump (game.ini): the first N seconds of the final PCM go to the
       log folder's audio.raw, and once a second the peak and RMS of the
       stereo fold before the int16 conversion and of the output after it go
       to the log (0: off). The render thread writes the file: a runtime
       thread, so the SD card may be written there. */
    uint32_t dump_seconds;
    uint64_t dump_samples; /* the stereo samples written */
    FILE *dump;            /* audio.raw while it is being written */
    struct {
        uint32_t n;       /* samples of this second */
        int32_t peak32;   /* the stereo fold, before the int16 conversion */
        int32_t peak16;   /* the output, after it */
        uint32_t clipped; /* samples the int16 conversion had to clamp */
        double sq32, sq16;
    } stat;
    /* Whole-run audio stats, logged every minute on the render thread: what
       the output played, what the game's command lists carried, and whether
       the render kept up with the 5 ms a frame is worth. Integer only, since
       a game thread's explicit CPU + manual render reaches ar_capture_sink
       too. Resets at each log. */
    struct {
        uint64_t silent;    /* frames with no sink output (5 ms of silence) */
        uint64_t nosink;    /* command lists with no enabled DeviceSink */
        uint64_t malformed; /* command lists that do not walk */
        uint64_t prefirst;  /* command lists generated before the first update */
        uint64_t unusable;  /* sinks with no inputs, a bad rate or a size */
        uint64_t cmds, on, cmds_max; /* commands per frame, enabled, the most */
        uint64_t ns_sum, ns_max;     /* render time per frame (ns) */
        uint64_t loop_sum, loop_max; /* the loop's frame: render, dump and append (ns) */
        uint64_t upd0;               /* the Update count at the last log */
        uint64_t renders0;           /* the render count at the last log */
        uint64_t frames0;            /* the frame count at the last log */
        uint64_t hist[64];           /* commands by ID: which of them a voice is */
        uint64_t hist_off[64];       /* and how many of those were disabled */
        uint64_t clip;               /* stereo fold samples clamped to int16 */
        uint64_t ch_peak[6], ch_sq[6]; /* the sink's six mix buffers, in int16 units */
        uint64_t ch_n;                 /* samples those cover (for their rms) */
    } run;
    __attribute__((aligned(0x1000))) int16_t pcm[NBUF][FRAME_MAX * 2]; /* audout's blocks */
} AudRen;

static AudRen g_ar[AR_MAX];
static O2nSpin g_ar_mu = O2N_SPIN_INIT; /* the slots' handle and sys fields */
static O2nSpin g_render_mu = O2N_SPIN_INIT; /* one lock over all renderers' rendering */
static _Atomic int g_audren_up;
static Thread g_render_thread;
static AudioOutBuffer g_audbuf[NBUF];

/* The SDK functions the renderer calls (o2n/audren_cpu.h). */
static O2nAudRenSdk g_sdk;

void o2n_audren_set_sdk(const O2nAudRenSdk *sdk)
{
    g_sdk = *sdk;
}

bool o2n_audren_in_process(const O2nAudRenSdk *sdk)
{
    return sdk && sdk->exec != 0;
}

bool o2n_audren_active(void)
{
    return __atomic_load_n(&g_audren_up, __ATOMIC_ACQUIRE) != 0;
}

/* ---------- the work-buffer contract (nxnative dm_audren_work_size) ---------- */

static size_t ar_align(size_t n, size_t alignment)
{
    return (n + alignment - 1) & ~(alignment - 1);
}

/* Horizon's renderer service budget, through renderer revision 15. The SDK's
   local server sizes its own CPU command structures, so forwarding its size
   inflates the guest's service requirement; this is the service's. Unknown
   revisions keep the SDK requirement (0).

   Revision 16 (0x40564552, the Switch 2 SDK's parameter) stays outside the
   gate: this formula is the audren:u service's budget, derived from the
   revision 1-15 layouts, and no service of a later revision is known to size
   the same graph with it. It costs nothing here: in CPU + manual mode the
   renderer is the SDK's own, so its requirement is the real one and the game's
   allocation already serves it (hk_work_size then returns exactly that). */
size_t o2n_audren_work_size(const uint8_t *p, uint32_t revision)
{
    if ((revision & 0xffffff) != 0x564552 || revision < 0x31564552 || revision > 0x3f564552) {
        return 0;
    }
    unsigned r = (revision >> 24) - 0x30;
    size_t n[11];
    for (int i = 0; i < 11; i++) {
        if (i == 8) {
            n[i] = p[0x20]; /* voice-drop is a byte; the padding is not set */
            continue;
        }
        int32_t v = ((const int32_t *)p)[i];
        if (v < 0 || v > 0x100000) {
            return 0;
        }
        n[i] = (size_t)v;
    }
    size_t mix = n[2], sub = n[3], voices = n[4], sinks = n[5], effects = n[6], perf = n[7],
           splitters = n[9], dest = n[10], mixes = sub + 1;
    size_t size = ar_align(((sinks + sub) * 0x3c0 + n[1] * 4) * (mix + 6), 64);
    size += ar_align(mix * 4, 64) + sub * 0x400 + mixes * 0x940 + ar_align(mixes * 8, 16);
    size += voices * 0x1d0 + ar_align(voices * (r >= 15 ? 0x238 : 0x220), 16) +
            ar_align(voices * 8, 16);
    if (r >= 2) {
        size_t graph = mixes * mixes * 4 + mixes * 12 + 2 * ar_align(mixes, 64) / 8 +
                     ar_align(mixes * mixes, 64) / 8;
        size += ar_align(graph, 16);
        size += splitters * 0x20 +
                ar_align(dest * (r >= 12 ? (r >= 15 ? 0x130 : 8) : 0xe0), 16);
        if (r < 5) {
            size += ar_align(dest * 4, 16);
        }
    }
    size += (effects + voices * 4) * 0x20 + 0x50;
    if (r >= 12 && splitters && dest) {
        size += ar_align(dest * (r >= 14 ? 0xe0 : 0x80), 64);
    }
    size = ar_align(size + (r >= 9 ? effects * 0x80 : 0), 64);
    size += (sinks + sub) * 0x280 + effects * (r >= 9 ? 0x530 : 0x4b0) + sinks * 0x170 +
            voices * 0x100 + 0x40;
    if (perf) {
        size_t frame =
            (sub + voices + sinks + effects + 1) * (r >= 5 ? 0x18 : 0x10) + (r >= 5 ? 0x990 : 0x658);
        size += ar_align(frame * (perf + 1), 64) + 0xc0;
    }
    size_t commands = 0x18000;
    if (r >= 5) {
        commands = effects * 0x540 + sub * 0x3f24 + sinks * 0x130 + dest * 0x360 +
                   voices * (splitters * 0x50 + (r >= 8 ? 0x284 : 0x250)) +
                   (voices + sub + effects + sinks + 0x65) * 0x28 + 0x2c4;
    }
    return ar_align(size + commands + 0x7e, WORK_PAGE);
}

/* The service work size of a parameter whose revision the caller found. */
static size_t ar_service_work_size(const uint8_t *p)
{
    uint32_t revision = *(const uint32_t *)(p + 0x34);
    if ((revision & 0xffffff) != 0x564552) {
        revision = *(const uint32_t *)(p + 0x38);
    }
    return o2n_audren_work_size(p, revision);
}

/* ---------- the DeviceSink capture (nxnative capture) ---------- */

/* The command header layout and the DeviceSink's ID, read off the first
   command list that walks in exactly one layout (nxnative g_sink_id etc). */
static int g_sink_id = 0x13, g_hdr6, g_hdr21, g_sink4, g_sink5;

static int cmd_size(const uint8_t *q)
{
    int16_t n;
    memcpy(&n, q + (g_hdr21 ? 2 : g_hdr6 ? 4 : 6), sizeof n);
    return n;
}
static int cmd_id(const uint8_t *q)
{
    int16_t id;
    if (g_hdr21) {
        return q[1];
    }
    if (g_hdr6) {
        memcpy(&id, q + 6, sizeof id);
        return id;
    }
    return q[5];
}
static int cmd_on(const uint8_t *q)
{
    return g_hdr21 ? q[0] & 1 : g_hdr6 ? q[0x10] : q[4];
}
static int cmd_ok(const uint8_t *q, const uint8_t *end)
{
    size_t header = g_hdr21 ? 0x10 : g_hdr6 ? 0x11 : 8;
    if (q > end || (size_t)(end - q) < header) {
        return 0;
    }
    if (!g_hdr21) {
        uint32_t magic;
        memcpy(&magic, q, sizeof magic);
        if (magic != 0xcafebabeu) {
            return 0;
        }
    }
    int n = cmd_size(q);
    return n >= (int)header && (size_t)n <= (size_t)(end - q);
}
static int sink_body(void)
{
    return g_hdr21 ? -8 : 0;
}
static int cmd_walks(const uint8_t *cl, uint32_t ncmd, const uint8_t *end)
{
    const uint8_t *q = cl + 0x20;
    for (uint32_t i = 0; i < ncmd; i++) {
        if (!cmd_ok(q, end)) {
            return 0;
        }
        q += cmd_size(q);
    }
    return 1;
}


/* 32 kHz -> 48 kHz: a windowed sinc (Blackman, 16 taps, cutoff 0.9) in three
   phases, evaluated 8 input samples late, the last 15 kept across frames
   (nxnative up_3_2). */
enum { RS_T = 16 };

/* Six sink channels, then the stereo fold, per sample (nxnative capture):
   the front pair, center and LFE folded with the system default downmix
   coefficients (Q15), back-left and back-right to both sides. out holds
   eight samples per input sample: the six channels, then the stereo fold. */
static void ar_downmix(const int32_t *const *ch, uint32_t k, uint32_t samples, int32_t *out)
{
    enum { CF = 32768, CC = 23167, CL = 8224, CB = 23167 };
    for (uint32_t s = 0; s < samples; s++) {
        int32_t *f = out + 8 * s;
        if (k >= 6) {
            for (uint32_t j = 0; j < 6; j++) {
                f[j] = ch[j][s];
            }
            int64_t cc = (int64_t)ch[2][s] * CC + (int64_t)ch[3][s] * CL;
            f[6] = (int32_t)(((int64_t)ch[0][s] * CF + cc + (int64_t)ch[4][s] * CB) >> 15);
            f[7] = (int32_t)(((int64_t)ch[1][s] * CF + cc + (int64_t)ch[5][s] * CB) >> 15);
        } else {
            f[0] = ch[0][s];
            f[1] = k > 1 ? ch[1][s] : ch[0][s];
            for (uint32_t j = 2; j < 6; j++) {
                f[j] = 0;
            }
            f[6] = f[0];
            f[7] = f[1];
        }
    }
}

/* The 3 -> 2 resampler's taps: a fixed 0.9-cutoff windowed-sinc at the
   three phase offsets of the 3:2 ratio, generated offline (the old sin/cos
   code and its libm calls are gone; the values are the same to within
   1e-6, checked against libm in tests/audren_cpu.c). */
static const float k_h[3][RS_T] = {
    {0.00053818935584192505, -0.0033527054674868158, 0.010956011514179777,
     -0.025733138284783401, 0.047623284516109227, -0.072367985974863352,
     0.092318340377373159, 0.90003600792725891, 0.092318340377373159,
     -0.072367985974863339, 0.047623284516109192, -0.02573313828478339,
     0.01095601151417978, -0.0033527054674868115, 0.00053818935584192408,
     3.2457602980312548e-19},
    {0.00026088706353711514, -0.0017904152770966365, 0.004560940533980473,
     -0.0062987763837246864, -6.4605345653658063e-17, 0.029666678054506998,
     -0.12532239475137419, 0.76721611408473323, 0.44153423088915672,
     -0.15994330739637147, 0.071526873645045161, -0.028656675133657765,
     0.0088736233668440835, -0.0016476880219906623, -9.4689945761945301e-19,
     1.9909326411663003e-05},
    {1.9909326411663e-05, -9.4689945761945513e-19, -0.0016476880219906621,
     0.0088736233668440852, -0.028656675133657755, 0.071526873645045147,
     -0.15994330739637144, 0.44153423088915666, 0.76721611408473311,
     -0.12532239475137411, 0.029666678054506981, -6.4605345653658038e-17,
     -0.0062987763837246778, 0.0045609405339804687, -0.001790415277096633,
     0.00026088706353711623},
};

static uint32_t ar_up_3_2(int32_t *buf, uint32_t pos, const int32_t *in, uint32_t n,
                          int32_t *out, int nch)
{
    const float (*h)[RS_T] = k_h;
    memcpy(buf + nch * (RS_T - 1), in, (size_t)n * nch * 4);
    uint32_t m = 0;
    for (; pos < 3 * n; pos += 2, m++) {
        const int32_t *x = buf + nch * (pos / 3);
        const float *c = h[pos % 3];
        for (int j = 0; j < nch; j++) {
            float v = 0;
            for (int k = 0; k < RS_T; k++) {
                v += c[k] * (float)x[nch * k + j];
            }
            out[nch * m + j] = (int32_t)lrintf(v);
        }
    }
    memmove(buf, buf + nch * n, (RS_T - 1) * nch * 4);
    return m;
}

/* ---------- audio_dump (game.ini): the output's first seconds and levels ---------- */

/* True while the dump (its file and its per-second levels) is still running. */
static bool ar_dump_on(const AudRen *a)
{
    return a->dump_seconds &&
           a->dump_samples * 4 < (uint64_t)a->dump_seconds * 48000 * 4;
}

/* The peak and RMS of one block of the output, before (the stereo fold, still
   in the int32 the sink produces) and after (the int16 PCM) the conversion.
   fold NULL: a silent block, which counts for both as zeros. */
static void ar_stats_add(AudRen *a, const int32_t *fold, const int16_t *pcm, uint32_t n)
{
    double sq32 = a->stat.sq32, sq16 = a->stat.sq16;
    for (uint32_t s = 0; s < n; s++) {
        for (int j = 0; j < 2; j++) {
            int64_t v = fold ? fold[8 * s + 6 + j] : 0;
            int64_t m = v < 0 ? -v : v;
            if (m > a->stat.peak32) {
                a->stat.peak32 = (int32_t)m;
            }
            if (v > 32767 || v < -32768) {
                a->stat.clipped++;
            }
            sq32 += (double)(v * v);
            int32_t w = pcm ? pcm[2 * s + j] : 0;
            int32_t wm = w < 0 ? -w : w;
            if (wm > a->stat.peak16) {
                a->stat.peak16 = wm;
            }
            sq16 += (double)((int64_t)w * w);
        }
    }
    a->stat.sq32 = sq32;
    a->stat.sq16 = sq16;
    a->stat.n += n;
}

/* Once a second of the output: its peak and RMS on both sides of the int16
   conversion (in int16 sample units, so 32768 is full scale). */
static void ar_stats_log(AudRen *a)
{
    if (a->stat.n < 48000) {
        return;
    }
    double n = (double)a->stat.n;
    O2N_INFO("audren: dump %llu s: peak %d rms %d before the int16 conversion, %u clipped, "
             "peak %d rms %d after it (of 32768)",
             (unsigned long long)(a->dump_samples / 48000), (int)a->stat.peak32,
             (int)sqrt(a->stat.sq32 / n), (unsigned)a->stat.clipped, (int)a->stat.peak16,
             (int)sqrt(a->stat.sq16 / n));
    a->stat.n = 0;
    a->stat.peak32 = a->stat.peak16 = 0;
    a->stat.clipped = 0;
    a->stat.sq32 = a->stat.sq16 = 0;
}

/* The dump's RAM staging. A 5 ms block is 960 bytes, and an SD card write
   per block can block the render thread for milliseconds, which is the whole
   frame; staged here, the card is written once per chunk instead, 0.17 s of
   output apart. One dump runs at a time (the render thread's own slot), so
   one stage is enough. */
enum { DUMP_CHUNK = 0x8000 };
static uint8_t g_dump_stage[DUMP_CHUNK];
static size_t g_dump_used;

/* The staged bytes go to the file; a failed write ends the dump. */
static bool ar_dump_flush(AudRen *a)
{
    if (!a->dump || !g_dump_used) {
        return true;
    }
    size_t have = g_dump_used;
    size_t wrote = fwrite(g_dump_stage, 1, have, a->dump);
    g_dump_used = 0;
    if (wrote == have) {
        return true;
    }
    static int once;
    if (!once++) {
        O2N_ERR("audren: audio.raw: %lu of %lu bytes written; no more audio dump",
                (unsigned long)wrote, (unsigned long)have);
    }
    fclose(a->dump);
    a->dump = NULL;
    a->dump_seconds = 0;
    return false;
}

/* The first N seconds of the final PCM, to the log folder's audio.raw. The
   render thread writes it, a runtime thread and not a game thread, so the SD
   card may be written here; the writes are chunked (ar_dump_flush), never one
   per block. */
static void ar_dump_write(AudRen *a, const void *pcm, size_t bytes)
{
    if (!a->dump_seconds) {
        return;
    }
    uint64_t limit = (uint64_t)a->dump_seconds * 48000 * 4;
    uint64_t have = a->dump_samples * 4;
    if (have >= limit) {
        return;
    }
    if (!a->dump) {
        char path[O2N_PATH_MAX];
        int n = o2n_snprintf(path, sizeof path, "%s/audio.raw", o2n_log_dir());
        if (n <= 0 || (size_t)n >= sizeof path) {
            a->dump_seconds = 0;
            return;
        }
        a->dump = fopen(path, "wb");
        if (!a->dump) {
            O2N_ERR("audren: cannot create %s: no audio dump", path);
            a->dump_seconds = 0;
            return;
        }
        g_dump_used = 0;
        O2N_INFO("audren: writing the first %u s of the output to %s", a->dump_seconds, path);
    }
    if (bytes > (size_t)(limit - have)) {
        bytes = (size_t)(limit - have);
    }
    const uint8_t *src = (const uint8_t *)pcm;
    while (bytes) {
        size_t room = sizeof g_dump_stage - g_dump_used;
        size_t n = bytes < room ? bytes : room;
        memcpy(g_dump_stage + g_dump_used, src, n);
        g_dump_used += n;
        a->dump_samples += n / 4;
        src += n;
        bytes -= n;
        if (g_dump_used == sizeof g_dump_stage && !ar_dump_flush(a)) {
            return;
        }
    }
    if (a->dump_samples * 4 >= limit && ar_dump_flush(a) && a->dump) {
        fclose(a->dump);
        a->dump = NULL;
        O2N_INFO("audren: audio.raw complete (%llu stereo samples)",
                 (unsigned long long)a->dump_samples);
    }
}

/* The PCM audout plays for one rendered frame: got stereo samples of the
   sink's stereo fold, already the final 48 kHz PCM16, or a silent 5 ms block
   when the render found nothing. Returns the bytes written to out. */
static size_t ar_output_pcm(AudRen *a, int got, void *out, size_t cap)
{
    size_t n = got > 0 ? (size_t)got : (size_t)OUT_FRAME;
    size_t bytes = n * 2 * sizeof(int16_t);
    if (bytes > cap) {
        n = cap / (2 * sizeof(int16_t));
        bytes = n * 2 * sizeof(int16_t);
    }
    if (got > 0) {
        memcpy(out, a->stereo, bytes);
    } else {
        memset(out, 0, bytes);
    }
    return bytes;
}

/* The DeviceSink command's output: its six input channels and the sample
   rate are read off the command, the channels downmixed to stereo (and
   resampled when the rate is 32 kHz) into dst. Returns the stereo samples,
   0 when the command carries no usable output. */
static int ar_capture_sink(AudRen *a, const uint8_t *c, uint32_t rate, uint32_t samples,
                           const int32_t *mix, int16_t *dst)
{
    uint32_t nin = *(const uint32_t *)(c + (g_sink4 ? 0x120 : 0x130));
    int16_t in[6];
    for (uint32_t j = 0; j < 6; j++) {
        in[j] = g_sink4 && !g_sink5 ? ((const int8_t *)(c + 0x124))[j]
                                    : ((const int16_t *)(c + (g_sink4 ? 0x124 : 0x134)))[j];
    }
    if (!a->sink_logged++) {
        /* Every mix buffer the sink reads, in channel order: which bus each
           of the six is decides whether a silent bus is a bus the game never
           filled or a channel order that reads another one. */
        O2N_INFO("audren: DeviceSink inputs %u (%d %d %d %d %d %d) rate %u samples per frame %u",
                 nin, in[0], in[1], in[2], in[3], in[4], in[5], rate, samples);
    }
    if (!nin || samples > (rate == 48000 ? FRAME_MAX : FRAME_MAX * 2 / 3 - 1)) {
        a->run.unusable++;
        return 0;
    }
    if (rate != 48000 && rate != 32000) {
        static int once;
        if (!once++) {
            O2N_ERR("audren: renderer sample rate %u (the SDK takes 32000 or 48000): no sound",
                    rate);
        }
        a->run.unusable++;
        return 0;
    }
    const int32_t *ch[6];
    uint32_t k = nin > 6 ? 6 : nin;
    for (uint32_t j = 0; j < k; j++) {
        ch[j] = mix + (size_t)in[j] * samples;
    }
    /* What each of the sink's mix buffers carries: a bus that stays at zero
       while the game plays is a bus whose voices, music or sound effects the
       game never filled (or a channel order that reads the wrong buffer). */
    for (uint32_t j = 0; j < k; j++) {
        uint64_t pk = a->run.ch_peak[j], sq = 0;
        for (uint32_t s = 0; s < samples; s++) {
            int64_t v = ch[j][s];
            uint64_t m = (uint64_t)(v < 0 ? -v : v);
            if (m > pk) {
                pk = m;
            }
            sq += (uint64_t)(v * v);
        }
        a->run.ch_peak[j] = pk;
        a->run.ch_sq[j] += sq;
    }
    a->run.ch_n += samples;
    int32_t *st = a->frame;
    ar_downmix(ch, k, samples, st);
    uint32_t pos = a->up_pos;
    uint32_t nout = rate == 48000 ? samples : ar_up_3_2(a->up_buf, pos, st, samples, st, 8);
    a->up_pos = pos + 2 * nout - 3 * samples; /* pos steps by 2 per output (nxnative) */
    uint64_t loud = 0, clip = 0;
    /* Interleaved stereo: the fold's left and right of each sample, which the
       sink keeps as channels 6 and 7 of the eight it captures. The clamp is
       where a downmix louder than full scale turns into the static a clipped
       mix is heard as, so it is counted. */
    for (uint32_t s = 0; s < nout; s++) {
        for (int j = 0; j < 2; j++) {
            int32_t v = st[8 * s + 6 + j];
            if (v > 32767 || v < -32768) {
                clip++;
                v = v > 32767 ? 32767 : -32768;
            }
            dst[2 * s + j] = (int16_t)v;
            loud |= (uint64_t)v;
        }
    }
    a->run.clip += clip;
    if (ar_dump_on(a)) {
        ar_stats_add(a, st, dst, nout);
    }
    __atomic_fetch_add(&a->frames, 1, __ATOMIC_RELAXED);
    if (loud) {
        __atomic_fetch_add(&a->nonsilent, 1, __ATOMIC_RELAXED);
    }
    uint64_t f = __atomic_load_n(&a->frames, __ATOMIC_RELAXED);
    if (f == 200 || f % 12000 == 0) {
        O2N_INFO("audren: renderer %d rendered %llu frames, %llu of them not silent",
                 (int)(a - g_ar), (unsigned long long)f,
                 (unsigned long long)__atomic_load_n(&a->nonsilent, __ATOMIC_RELAXED));
    }
    return (int)nout;
}

/* The command list's DeviceSink command, when it walks and is on. */
static int capture(AudRen *a, const uint8_t *cl, size_t len, int16_t *dst)
{
    if (len < 0x20) {
        return 0;
    }
    uint32_t ncmd = *(const uint32_t *)(cl + 4), samples = *(const uint32_t *)(cl + 0x14),
             rate = *(const uint32_t *)(cl + 0x18);
    const int32_t *mix = *(const int32_t *const *)(cl + 8);
    const uint8_t *cend = cl + len;
    static int logged, hist_logged, layout_done;
    if (!layout_done && ncmd) {
        int w16 = cmd_walks(cl, ncmd, cend), w6, w21;
        g_hdr6 = 1;
        w6 = cmd_walks(cl, ncmd, cend);
        g_hdr6 = 0;
        g_hdr21 = 1;
        w21 = cmd_walks(cl, ncmd, cend);
        g_hdr21 = 0;
        if (w16 + w6 + w21 == 1) {
            layout_done = 1;
            if (w6) {
                g_hdr6 = 1;
                g_sink_id = 0x10;
                O2N_INFO("audren: command headers in the SDK 6 layout, DeviceSink is ID 0x10");
            }
            if (w21) {
                g_hdr21 = 1;
                O2N_INFO("audren: command headers in the SDK 21 layout, DeviceSink 0x140 bytes");
            }
        } else {
            static int skipped;
            if (!skipped++) {
                O2N_INFO("audren: command list %u commands walks in %s header layout: silent "
                         "frame, the layout is taken from a later list",
                         ncmd, w16 + w6 + w21 ? "more than one" : "no");
            }
            a->run.prefirst++;
            return 0;
        }
    }
    if (!layout_done) {
        a->run.prefirst++;
        return 0;
    }
    const uint8_t *c = cl + 0x20;
    for (uint32_t i = 0; i < ncmd; i++) {
        if (!cmd_ok(c, cend)) {
            if (!logged++) {
                O2N_ERR("audren: command %u in the command list is malformed (offset 0x%lx, list "
                        "0x%lx bytes)",
                        i, (unsigned long)(c - cl), (unsigned long)len);
            }
            a->run.malformed++;
            return 0;
        }
        c += cmd_size(c);
    }
    /* How many commands the frame carried, how many are on, and which IDs:
       a game whose voices are lost shows it here (voice commands stop
       appearing, or stop being enabled) before it shows in the mix levels. */
    {
        uint64_t on = 0;
        c = cl + 0x20;
        for (uint32_t i = 0; i < ncmd; i++) {
            int id = cmd_id(c) & 63, en = cmd_on(c) != 0;
            on += (uint64_t)en;
            a->run.hist[id]++;
            a->run.hist_off[id] += (uint64_t)!en;
            c += cmd_size(c);
        }
        a->run.cmds += ncmd;
        a->run.on += on;
        if (ncmd > a->run.cmds_max) {
            a->run.cmds_max = ncmd;
        }
    }
    if (!hist_logged && ncmd > 4) {
        hist_logged = 1;
        int hist[64] = {0}, hsz[64] = {0}, cand = -1, ncand = 0, cand4 = -1, ncand4 = 0,
            sink_sz = 0x148 + sink_body();
        const uint8_t *q = cl + 0x20;
        for (uint32_t i = 0; i < ncmd; i++) {
            int sz = cmd_size(q);
            hist[cmd_id(q) & 63]++;
            hsz[cmd_id(q) & 63] = sz;
            if (sz == sink_sz && *(const uint32_t *)(q + 0x130 + sink_body()) - 1 < 6) {
                cand = cmd_id(q);
                ncand++;
            }
            if (g_hdr6 && (sz == 0x130 || sz == 0x138) &&
                *(const uint32_t *)(q + 0x120) - 1 < 6) {
                cand4 = cmd_id(q);
                ncand4++;
                g_sink5 = sz == 0x138;
            }
            q += sz;
        }
        /* The command IDs and sizes of the first complete list: which of them
           are voices (one per voice, ~0x280 bytes) is read off this. */
        char line[224];
        int o = o2n_snprintf(line, sizeof line, "audren: first full command list: %u commands",
                             ncmd);
        for (int k = 0; k < 64 && o > 0; k++) {
            if (!hist[k]) {
                continue;
            }
            int w = o2n_snprintf(line + o, sizeof line - (size_t)o, ", 0x%x x%d (0x%x bytes)", k,
                                 hist[k], hsz[k]);
            if (w <= 0 || (size_t)w >= sizeof line - (size_t)o) {
                line[o] = 0;
                break;
            }
            o += w;
        }
        if (o > 0) {
            O2N_INFO("%s", line);
        }
        if (!hist[g_sink_id & 63] && ncand == 1) {
            O2N_INFO("audren: no command with ID 0x%x; the only 0x148-byte command is ID 0x%x, "
                     "taking it as DeviceSink",
                     g_sink_id, cand);
            g_sink_id = cand;
        } else if (!hist[g_sink_id & 63] && !ncand && ncand4 == 1) {
            O2N_INFO("audren: no command with ID 0x%x; the only 0x%x-byte command is ID 0x%x, taking "
                     "it as the SDK %d DeviceSink",
                     g_sink_id, g_sink5 ? 0x138 : 0x130, cand4, g_sink5 ? 5 : 4);
            g_sink_id = cand4;
            g_sink4 = 1;
        } else if (!hist[g_sink_id & 63]) {
            O2N_ERR("audren: no DeviceSink (ID 0x%x) in the command list, %d commands of 0x%x "
                    "bytes: the game will have no sound",
                    g_sink_id, ncand, sink_sz);
        }
    }
    c = cl + 0x20;
    for (uint32_t i = 0; i < ncmd; i++) {
        int size = cmd_size(c);
        if (cmd_id(c) == g_sink_id && cmd_on(c)) {
            const uint8_t *b = c + sink_body();
            const int32_t *up = *(const int32_t *const *)(b + (g_sink4 ? 0x118 : 0x128));
            (void)up;
            return ar_capture_sink(a, b, rate, samples, mix, dst);
        }
        c += size;
    }
    a->run.nosink++;
    return 0;
}

/* ---------- the update lock and the AudioRenderSystem offset ---------- */

/* adrp x16, page; ldr x17, [x16, #off]; ...; br x17 -> the function the GOT
   slot holds; else the address itself (nxnative plt_target). */
static void *plt_target(const uint32_t *pc)
{
    uint32_t a = pc[0], l = pc[1];
    if ((a & 0x9f00001fu) != 0x90000010u || (l & 0xffc003ffu) != 0xf9400211u) {
        return (void *)pc;
    }
    int64_t imm = (int64_t)((uint64_t)((((a >> 5) & 0x7ffff) << 2) | ((a >> 29) & 3)) << 43) >> 31;
    uint64_t page = ((uint64_t)pc & ~0xfffull) + (uint64_t)imm;
    return *(void **)(page + ((l >> 10) & 0xfff) * 8);
}

/* The update lock's offset in AudioRenderSystem, read off the SDK's own
   UpdateImpl code (nxnative lock_in): the prologue copies `this`, adds the
   offset into x0 and calls a PLT stub whose GOT slot the loader bound to one
   of the two lock functions. verify 0 skips that callee check, for a slot the
   loader has not bound yet: the add before the first call is still the lock.
   1: read and verified, 2: read unverified, 0: not read. */
static int lock_in(const uint32_t *f, int verify, size_t *off, int *os_mutex)
{
    if (!f) {
        return 0;
    }
    uint64_t lock_mutex = g_sdk.lock_mutex, sdk_lock = g_sdk.lock;
    uint32_t self = 1u << 0;
    int64_t add[32];
    for (int r = 0; r < 32; r++) {
        add[r] = -1;
    }
    int64_t x0 = -1;
    for (int i = 0; i < 24; i++) {
        uint32_t w = f[i];
        int rd = w & 31, rn = (w >> 5) & 31, rm = (w >> 16) & 31;
        if ((w & 0xffe0ffe0u) == 0xaa0003e0u) { /* mov xd, xm */
            if (self >> rm & 1) {
                self |= 1u << rd;
            }
            if (rd == 0) {
                x0 = add[rm];
            } else {
                add[rd] = add[rm];
            }
        } else if ((w & 0xffc00000u) == 0x91000000u && rn != 31 && (self >> rn & 1)) {
            add[rd] = (w >> 10) & 0xfff; /* add xd, x<this>, #imm12 */
            if (rd == 0) {
                x0 = add[rd];
            }
        } else if ((w & 0xfc000000u) == 0x94000000u) { /* the first bl */
            if (x0 < 0) {
                return 0;
            }
            if (!verify) {
                *off = (size_t)x0;
                *os_mutex = 0;
                return 2;
            }
            void *t = plt_target(f + i + (int32_t)(w << 6) / 64);
            if (!t || (t != (void *)(uintptr_t)lock_mutex &&
                       t != (void *)(uintptr_t)sdk_lock)) {
                return 0;
            }
            *off = (size_t)x0;
            *os_mutex = t == (void *)(uintptr_t)lock_mutex;
            return 1;
        }
    }
    return 0;
}

static int update_lock(size_t *off, int *os_mutex)
{
    /* From SDK 19 the lock is taken by UpdateImpl, which the runtime does not
       hook, so its code is intact; Update's own entry branches to the hook and
       cannot be read. Before 19 Update takes the lock itself and the guess
       stands (no game on hand needs it: all of them are 19 or later). */
    const uint32_t *impl = (const uint32_t *)(uintptr_t)g_sdk.update_impl;
    int r = lock_in(impl, 1, off, os_mutex);
    if (r == 1) {
        return 1;
    }
    r = lock_in(impl, 0, off, os_mutex);
    if (r == 2) {
        return 2;
    }
    O2N_ERR("audren: no update lock read off AudioRenderSystem::UpdateImpl: keeping +0x%lx, "
            "where command generation may race the game's RequestUpdate",
            (unsigned long)*off);
    return 0;
}

/* Where the AudioRenderSystem sits inside AudioRendererImpl, read off the
   SDK's own ExecuteAudioRendererRendering (nxnative impl_sys_off). */
static size_t impl_sys_off(void)
{
    static _Atomic size_t found;
    size_t k = __atomic_load_n(&found, __ATOMIC_RELAXED);
    if (k) {
        return k - 1;
    }
    size_t off = 0x60;
    const uint32_t *f = (const uint32_t *)(uintptr_t)g_sdk.exec_impl;
    for (int i = 0; f && i < 16; i++) {
        uint32_t w = f[i];
        if ((w & 0xffc003e0u) == 0x91000000u) {
            off = (w >> 10) & 0xfff; /* add xd, x0, #imm12 */
            break;
        }
        if ((w & 0x7c000000u) == 0x14000000u) {
            break; /* b / bl: no offset before the first branch */
        }
    }
    if (!__atomic_exchange_n(&found, off + 1, __ATOMIC_RELAXED)) {
        O2N_INFO("audren: AudioRenderSystem at +0x%lx in AudioRendererImpl", (unsigned long)off);
    }
    return off;
}

/* A count of system ticks in nanoseconds. armTicksToNs is libnx's conversion
   from the counter's own frequency (armGetSystemTickFreq, 19.2 MHz on the
   console); a fixed 24 MHz factor under-reported every duration here by a
   fifth, which made 60 s of output look like 52 s (115% of real time) and
   inflated the render times against the 5 ms a frame is worth. */
static uint64_t ar_ns(uint64_t ticks)
{
    return armTicksToNs(ticks);
}

/* ---------- one render frame (nxnative render_once) ---------- */

uint32_t o2n_audren_render(void *a, uint8_t *sys, int16_t *dst, int *nout)
{
    static int mode_done;
    static uint8_t *(*cbuf)(void *);
    static size_t (*cbsz)(void *), (*gen)(void *, void *, size_t);
    static void (*tmax)(void *, uint32_t), (*setup)(void *, const void *, size_t),
        (*process)(void *), (*lock)(void *), (*unlock)(void *);
    static size_t mu_off;
    static int gen20;
    if (!mode_done) {
        mode_done = 1;
        gen20 = g_sdk.gen20 != 0;
        cbuf = (uint8_t *(*)(void *))g_sdk.cbuf;
        cbsz = (size_t (*)(void *))g_sdk.cbsz;
        gen = (size_t (*)(void *, void *, size_t))g_sdk.gen;
        tmax = (void (*)(void *, uint32_t))g_sdk.tmax;
        setup = (void (*)(void *, const void *, size_t))g_sdk.setup;
        process = (void (*)(void *))g_sdk.process;
        mu_off = gen20 ? 0x2d0 : 0x1f0;
        g_sink_id = gen20 ? 0x14 : 0x13;
        int os_mutex = 0;
        int read = update_lock(&mu_off, &os_mutex);
        if (read && os_mutex) {
            lock = (void (*)(void *))g_sdk.lock_mutex;
            unlock = (void (*)(void *))g_sdk.unlock_mutex;
        } else {
            lock = (void (*)(void *))g_sdk.lock;
            unlock = (void (*)(void *))g_sdk.unlock;
        }
        O2N_INFO("audren: AudioRenderSystem in the SDK %s layout (update lock %s at +0x%lx%s)",
                 gen20 ? "20" : "16", os_mutex ? "nn::os::MutexType" : "SdkMutexType",
                 (unsigned long)mu_off,
                 read == 1 ? ", read off UpdateImpl"
                           : read == 2 ? ", unverified: its call's GOT slot was not bound"
                                       : ", a guess: not read off the SDK");
    }
    int md = gen20 ? *(int32_t *)(sys + 0x4c) : ((int (*)(void *))g_sdk.mode)(sys);
    int dv = gen20 ? *(int32_t *)(sys + 0x48) : ((int (*)(void *))g_sdk.device)(sys);
    if (md != 1 || dv != 1) {
        return 0x40299; /* manual rendering needs CPU + manual mode */
    }
    o2n_spin_lock(&g_render_mu);
    uint64_t t0 = armGetSystemTick();
    uint8_t *cl;
    size_t n;
    lock(sys + mu_off);
    if (gen20) {
        typedef struct {
            uint8_t *p;
            size_t n;
        } span_t;
        span_t sp = ((span_t (*)(void *, void *, size_t))g_sdk.gen20)(
            sys, *(uint8_t **)(sys + 0xf8), *(size_t *)(sys + 0x100));
        cl = sp.p;
        n = sp.n;
    } else {
        cl = cbuf(sys);
        n = gen(sys, cl, cbsz(sys));
    }
    unlock(sys + mu_off);
    AudRen *ar = a;
    if (ar) {
        __atomic_fetch_add(&ar->renders, 1, __ATOMIC_RELAXED);
    }
    uint64_t proc[16] __attribute__((aligned(16))) = {0};
    tmax(proc, 0xffffffffu);
    setup(proc, cl, n);
    process(proc);
    if (dst) {
        *nout = capture(ar, cl, n, dst);
    }
    o2n_spin_unlock(&g_render_mu);
    if (ar) {
        /* The frame is worth 5 ms: a mean or a peak above that is the render
           falling behind the sound card (the audio then breaks up), and a
           mix that starts to cost more is where dropped voices come from. */
        uint64_t dt = ar_ns(armGetSystemTick() - t0);
        ar->run.ns_sum += dt;
        if (dt > ar->run.ns_max) {
            ar->run.ns_max = dt;
        }
    }
    return 0;
}

/* ---------- the render thread and the audout output ---------- */

/* The game's frame wait. The SDK's own ExecuteAudioRendererRendering signals
   the renderer's event after every render; the runtime renders this renderer
   instead, so it signals here. nn::os::SignalSystemEvent only reads the
   event's kind (a local event, which is what the SDK created in the game's
   object, is a signal on the handle it owns): no game thread state, no lock of
   the game's. Called with the renderer's mu held, and Close clears the event
   under it before the SDK destroys it. */
static void ar_signal(AudRen *a)
{
    void *ev = __atomic_load_n(&a->ev, __ATOMIC_ACQUIRE);
    if (ev && g_sdk.signal_event) {
        ((void (*)(void *))g_sdk.signal_event)(ev);
    }
}

/* Blocks of the output kept queued: 15 ms of audio in front of the sound card,
   with the fourth block left free so the next frames are never held up by the
   queue and a hitch is caught up at once. */
enum { AUD_KEEP = NBUF - 1 };

/* The render thread's priority and core. Horizon counts down: the game's
   threads are 28..59, and 0x2c cannot meet a 5 ms frame once the game has
   every core busy (on Fire Emblem: Fortune's Weave the renderer produced
   60 s of audio in 80 s from the second minute on). So it runs in the
   runtime's service band, which stands in for a system service: the graphics
   service thread is 26, and 0x14 (20) is below what a runtime thread may
   have at all (svcCreateThread answers 0xe001, InvalidPriority: that failing
   threadCreate is the boot hang build 6803dbd194770acb had, no audio renderer
   and no frame). 26 is above every game thread, so the frame is not delayed
   behind them, and the thread blocks on audout's release event whenever it
   has nothing to mix, so it cannot starve a game thread pinned to its core.
   Ideal core 1: core 0 carries the game's main thread and core 2 the
   graphics service; the mask stays wide (gfx_service's pattern), so a busy
   ideal core cannot starve the output. */
enum { RENDER_PRIO = 26, RENDER_CORE = 1, RENDER_CORES = 0x7 };

/* The audout block a released buffer is, by the samples it carries (the
   service answers with its own AudioOutBuffer structs, not the runtime's). */
static int aud_block_of(const void *buffer)
{
    for (int i = 0; i < NBUF; i++) {
        if (g_audbuf[i].buffer == buffer) {
            return i;
        }
    }
    return -1;
}

/* Once a minute of output: what the output played, what the game's command
   lists carried, how long a frame took and whether the render kept up. A
   frame is 5 ms of audio, so a run whose frames took longer than that (or
   that dropped them) had the output dry, heard as gaps and clicks. */
static void ar_run_log(AudRen *a, uint64_t frames, uint64_t elapsed_ns)
{
    if (!frames) {
        return;
    }
    /* frames and elapsed_ns are the whole run's, for the rate; everything
       below is since the last line, so the counts are divided by the frames
       this line covers, not by the run's. */
    uint64_t run = frames - a->run.frames0;
    if (!run) {
        run = 1;
    }
    uint64_t content = frames * 5000000ull;
    unsigned pct = (unsigned)(content * 100 / (elapsed_ns ? elapsed_ns : 1));
    O2N_INFO("audren: %llu s of output in %llu s (%u%% of real time): %llu frames silent, "
             "%llu clipped samples; frames dropped: %llu with no sink, %llu malformed, %llu before "
             "the first update, %llu unusable",
             (unsigned long long)(content / 1000000000ull),
             (unsigned long long)(elapsed_ns / 1000000000ull), pct,
             (unsigned long long)a->run.silent, (unsigned long long)a->run.clip,
             (unsigned long long)a->run.nosink, (unsigned long long)a->run.malformed,
             (unsigned long long)a->run.prefirst, (unsigned long long)a->run.unusable);
    /* Pacing against the game: a frame the game never asked for is mixed from
       state it has already superseded, and a game frame the renderer does not
       mix leaves its changes unplayed. One render per update is the 5 ms
       cadence a sound card and the game's own audio thread both expect. The
       loop's own frame (render, dump and append) is what has to fit in 5 ms;
       the render time is the mix alone, over the renders it covers. Both are
       nanoseconds, printed in microseconds. */
    {
        uint64_t renders = __atomic_load_n(&a->renders, __ATOMIC_RELAXED) - a->run.renders0;
        uint64_t upd = __atomic_load_n(&a->updates, __ATOMIC_RELAXED) - a->run.upd0;
        O2N_INFO("audren: pacing: %llu frames since the last line, in %llu renders and %llu "
                 "updates (%u.%02u frames per update); loop %llu us mean, %llu us max of 5000; "
                 "render %llu us mean, %llu us max of 5000",
                 (unsigned long long)run,
                 (unsigned long long)renders, (unsigned long long)upd,
                 (unsigned)(upd ? run * 100 / upd / 100 : 0),
                 (unsigned)(upd ? run * 100 / upd % 100 : 0),
                 (unsigned long long)(a->run.loop_sum / run / 1000),
                 (unsigned long long)(a->run.loop_max / 1000),
                 (unsigned long long)(renders ? a->run.ns_sum / renders / 1000 : 0),
                 (unsigned long long)(a->run.ns_max / 1000));
    }
    /* The commands by ID, the most of first: which IDs a frame carries, how
       many per frame and whether they keep coming. The IDs are the SDK's own
       (CommandGenerator, sdk+0x23dac0 and its neighbours): 0x2..0x6 data
       source, 0x7 final mix, 0x8 voice, 0xb mix, 0xd voice mix, 0xf submix,
       0x14 device sink. A voice command that stops appearing while the game
       plays is the game never sending it; one that appears and is off is the
       mix dropping it. */
    {
        char line[256];
        int o = o2n_snprintf(line, sizeof line, "audren: command ids per frame:");
        for (int pick = 0; pick < 6 && o > 0; pick++) {
            int best = -1;
            for (int k = 0; k < 64; k++) {
                if (a->run.hist[k] && (best < 0 || a->run.hist[k] > a->run.hist[best])) {
                    best = k;
                }
            }
            if (best < 0) {
                break;
            }
            uint64_t n = a->run.hist[best], off = a->run.hist_off[best];
            a->run.hist[best] = 0; /* picked once; the entry is cleared for the reset below */
            a->run.hist_off[best] = 0;
            int w = o2n_snprintf(line + o, sizeof line - (size_t)o, " 0x%x x%u.%02u/%u.%02u", best,
                                 (unsigned)(n / run), (unsigned)(n * 100 / run % 100),
                                 (unsigned)(off / run), (unsigned)(off * 100 / run % 100));
            if (w <= 0 || (size_t)w >= sizeof line - (size_t)o) {
                line[o] = 0;
                break;
            }
            o += w;
        }
        if (o > 0) {
            O2N_INFO("%s", line);
        }
    }
    /* The sink's six mix buffers, one rms per bus: a bus that stays silent
       while the game plays is where its voices or sound effects do not
       arrive, and a channel order that reads the wrong buffer shows here too. */
    uint64_t n = a->run.ch_n ? a->run.ch_n : 1;
    int sq[6];
    for (int j = 0; j < 6; j++) {
        uint64_t v = a->run.ch_sq[j] / n, r = 0;
        while ((r + 1) * (r + 1) <= v) {
            r++; /* integer square root: the render thread need not use libm */
        }
        sq[j] = (int)r;
    }
    O2N_INFO("audren: levels: channels peak %llu %llu %llu %llu %llu %llu, rms %d %d %d %d %d %d "
             "(of 32768); commands %u.%02u mean, %u.%02u on, %llu most",
             (unsigned long long)a->run.ch_peak[0], (unsigned long long)a->run.ch_peak[1],
             (unsigned long long)a->run.ch_peak[2], (unsigned long long)a->run.ch_peak[3],
             (unsigned long long)a->run.ch_peak[4], (unsigned long long)a->run.ch_peak[5],
             sq[0], sq[1], sq[2], sq[3], sq[4], sq[5],
             (unsigned)(a->run.cmds / run), (unsigned)(a->run.cmds * 100 / run % 100),
             (unsigned)(a->run.on / run), (unsigned)(a->run.on * 100 / run % 100),
             (unsigned long long)a->run.cmds_max);
    memset(&a->run, 0, sizeof a->run);
    a->run.frames0 = frames;
    a->run.renders0 = __atomic_load_n(&a->renders, __ATOMIC_RELAXED);
    a->run.upd0 = __atomic_load_n(&a->updates, __ATOMIC_RELAXED);
}

/* Frames the loop may mix before it has to wait for the output again: the
   queue's target minus what audout holds, never more than the blocks that
   are free. A hitch hands several blocks back at once; refilling the queue
   bounds that catch-up to AUD_KEEP frames, so it always ends. */
static int ar_render_budget(int queued, int free_blocks)
{
    int room = AUD_KEEP - queued;
    if (room < 0) {
        room = 0;
    }
    return room < free_blocks ? room : free_blocks;
}

/* How long the loop waits for a released block before it checks again. The
   audio is 15 ms ahead, so the release event arrives every 5 ms; the timeout
   only wakes a renderer whose output stopped releasing, and a wake costs one
   wait, never a mix. */
enum { AR_RELEASE_WAIT_NS = 10000000 };

static void render_main(void *arg)
{
    (void)arg;
    AudRen *a = &g_ar[0];
    O2N_INFO("audren: render thread started (%d blocks of 5 ms, %d kept queued, paced by the "
             "output's release event)",
             NBUF, AUD_KEEP);
    int busy[NBUF];
    int queued = 0;
    memset(busy, 0, sizeof busy);
    for (int i = 0; i < NBUF; i++) {
        g_audbuf[i].buffer = a->pcm[i];
        g_audbuf[i].buffer_size = sizeof a->pcm[i];
        g_audbuf[i].data_size = (u64)OUT_FRAME * 2 * sizeof(int16_t);
        armDCacheFlush(a->pcm[i], sizeof a->pcm[i]);
    }
    for (int i = 0; i < AUD_KEEP; i++) {
        if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&g_audbuf[i]))) {
            busy[i] = 1;
            queued++;
        }
    }
    audoutStartAudioOut();
    uint64_t t0 = armGetSystemTick(), produced = 0;
    for (;;) {
        int free_blocks = 0, k = -1;
        for (int i = 0; i < NBUF; i++) {
            if (!busy[i]) {
                if (k < 0) {
                    k = i;
                }
                free_blocks++;
            }
        }
        if (ar_render_budget(queued, free_blocks) <= 0) {
            /* Nothing to mix: the output holds its target. Block on audout's
               release event, which fires when it has played a block back; a
               block left out of the queue is never played again (the output
               runs dry, which is silence and then a click), so every one it
               hands back is taken. Nothing here polls, and nothing mixes
               while the output is stalled. */
            AudioOutBuffer *rel = NULL;
            u32 nrel = 0;
            if (R_SUCCEEDED(audoutWaitPlayFinish(&rel, &nrel, (u64)AR_RELEASE_WAIT_NS)) && rel) {
                for (u32 i = 0; i < nrel; i++) {
                    int b = aud_block_of(rel[i].buffer);
                    if (b >= 0 && busy[b]) {
                        busy[b] = 0;
                        queued--;
                    }
                }
            }
            continue;
        }
        uint64_t lt0 = armGetSystemTick();
        uint8_t *sys;
        int got = 0;
        size_t bytes;
        o2n_spin_lock(&a->mu);
        sys = a->sys;
        int game = __atomic_exchange_n(&a->sink_n, 0, __ATOMIC_ACQUIRE);
        if (game > 0) {
            /* The game rendered this renderer itself through
               ExecuteAudioRendererRendering since the last block (the SDK's
               CPU + manual contract): that frame is this block's audio, and
               mixing another one would advance the voices twice. It is the
               frame the SDK itself gave the game, so it is also the one
               whose voices the game's next update expects to hear. */
            got = game;
            size_t n = (size_t)game;
            if (n * 2 * sizeof(int16_t) > sizeof a->pcm[0]) {
                n = sizeof a->pcm[0] / (2 * sizeof(int16_t));
            }
            bytes = n * 2 * sizeof(int16_t);
            memcpy(g_audbuf[k].buffer, a->game_pcm, bytes);
        } else {
            if (sys) {
                if (o2n_audren_render((void *)a, sys, a->stereo, &got) == 0) {
                    ar_signal(a); /* one frame rendered: the game's wait returns */
                }
            }
            /* The sink's stereo fold is the final PCM; a frame with no sink
               output is 5 ms of silence. */
            bytes = ar_output_pcm(a, got, g_audbuf[k].buffer, sizeof a->pcm[0]);
        }
        o2n_spin_unlock(&a->mu);
        if (got <= 0) {
            a->run.silent++;
            if (ar_dump_on(a)) {
                ar_stats_add(a, NULL, NULL, (uint32_t)(bytes / (2 * sizeof(int16_t))));
            }
        }
        ar_dump_write(a, g_audbuf[k].buffer, bytes);
        ar_stats_log(a);
        /* audout's service reads the samples out of this memory: it has to be
           in main memory before the buffer is queued (libnx does not flush). */
        armDCacheFlush(g_audbuf[k].buffer, bytes);
        g_audbuf[k].data_size = bytes;
        if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&g_audbuf[k]))) {
            busy[k] = 1;
            queued++;
        } else {
            /* A block that will not queue must not make the loop mix again
               at once: that would saturate a core and starve the game. One
               frame's sleep keeps the mixing at real time (200 frames a
               second), which is all a stopped output can take. */
            static int once;
            if (!once++) {
                O2N_ERR("audren: audoutAppendAudioOutBuffer failed: the output stops here");
            }
            svcSleepThread(5000000);
        }
        /* What the whole loop's frame cost: the 5 ms of audio it produced. */
        uint64_t ldt = ar_ns(armGetSystemTick() - lt0);
        a->run.loop_sum += ldt;
        if (ldt > a->run.loop_max) {
            a->run.loop_max = ldt;
        }
        if (++produced % 12000 == 0) {
            ar_run_log(a, produced, ar_ns(armGetSystemTick() - t0));
        }
    }
}

bool o2n_audren_start(uint32_t dump_seconds)
{
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) {
        O2N_ERR("audren: audoutInitialize: 0x%x; the CPU renderer has no output", (unsigned)rc);
        return false;
    }
    g_ar[0].dump_seconds = dump_seconds;
    rc = threadCreate(&g_render_thread, render_main, NULL, NULL, 0x10000, RENDER_PRIO, RENDER_CORE);
    if (R_SUCCEEDED(rc)) {
        /* -3: keep the ideal core, widen the mask (gfx_service's pattern). */
        Result mrc = svcSetThreadCoreMask(g_render_thread.handle, -3, RENDER_CORES);
        if (R_FAILED(mrc)) {
            O2N_ERR("audren: render thread core mask 0x%x: 0x%x; it stays on core %d",
                    RENDER_CORES, (unsigned)mrc, RENDER_CORE);
        }
        rc = threadStart(&g_render_thread);
        if (R_FAILED(rc)) {
            threadClose(&g_render_thread);
        }
    }
    if (R_FAILED(rc)) {
        O2N_ERR("audren: render thread: 0x%x; the CPU renderer has no output", (unsigned)rc);
        return false;
    }
    __atomic_store_n(&g_audren_up, 1, __ATOMIC_RELEASE);
    O2N_INFO("audren: CPU + manual renderer up (audout 48 kHz stereo, priority %d, cores 0x%x)",
             RENDER_PRIO, RENDER_CORES);
    return true;
}

/* ---------- the hooks ---------- */

static void cpu_manual(uint8_t *dst, const uint8_t *src)
{
    memcpy(dst, src, P_SIZE);
    *(int32_t *)(dst + P_DEVICE) = 1;
    *(int32_t *)(dst + P_MODE) = 1;
}


/* nxnative h_ar_WorkSize: the game sizes its work buffer from this. Return the
   larger of the SDK's requirement and the service's, so the game's own
   allocator serves both and hk_open never has to back the buffer. Runs on a
   game thread: pure arithmetic plus the SDK call, no libc allocator. */
static size_t hk_work_size(const uint8_t *param)
{
    static size_t (*orig)(const uint8_t *);
    if (!orig) {
        orig = (size_t (*)(const uint8_t *))g_sdk.work_size;
    }
    int manual = *(int32_t *)(param + P_DEVICE) == 1 && *(int32_t *)(param + P_MODE) == 1;
    uint8_t p[P_SIZE];
    if (!manual) {
        cpu_manual(p, param);
    }
    const uint8_t *q = manual ? param : p;
    size_t need = orig(q);
    size_t service = *(int32_t *)(param + P_DEVICE) == 0 ? ar_service_work_size(q) : 0;
    size_t want = service > need ? service : need;
    static int once;
    if (!once++) {
        O2N_INFO("audren: work buffer guest 0x%lx, service 0x%lx -> 0x%lx",
                 (unsigned long)need, (unsigned long)service, (unsigned long)want);
    }
    return want;
}

/* The work-buffer contract (nxnative ar_open): a DSP-opened renderer's buffer,
   when it is smaller than the local CPU renderer needs, is backed from the
   arena so that the game's own allocation still serves the SDK. p is the CPU +
   manual copy of the game's parameter. false: the arena could not back it
   (*owned stays NULL) and the open fails. */
static bool back_work(const uint8_t *p, void **work, size_t *sz, void **owned)
{
    *owned = NULL;
    if (!*work || ((uintptr_t)*work & (WORK_PAGE - 1)) || *sz < WORK_PAGE ||
        (*sz & (WORK_PAGE - 1))) {
        return true; /* not a page-aligned buffer: the SDK rejects it itself */
    }
    size_t (*size)(const uint8_t *) = (size_t (*)(const uint8_t *))g_sdk.work_size;
    size_t need = size(p);
    size_t service = ar_service_work_size(p), guest_need = service ? service : need;
    size_t want = guest_need > need ? guest_need : need;
    if (want <= *sz) {
        return true;
    }
    void *buf = o2n_gpu_arena_alloc(WORK_PAGE, want);
    if (!buf) {
        return false;
    }
    memset(buf, 0, want);
    *owned = buf;
    *work = buf;
    *sz = want;
    O2N_ERR("audren: the game skipped the work-size query: backing the local renderer work buffer "
            "%p+0x%lx from the arena (the service needs 0x%lx, the SDK 0x%lx)",
            buf, (unsigned long)want, (unsigned long)guest_need, (unsigned long)need);
    return true;
}

/* nxnative ar_open, the no-event form: CPU + manual, the work-buffer contract,
   the render slot.

   The event form of the open reaches this hook through the SDK's own call,
   already CPU + manual (hk_open_ev's copy), so the copy is idempotent here:
   cpu_manual over a CPU + manual parameter writes the same values back, the
   renderer is recorded once (the SDK's event form calls this form exactly
   once), and hk_open_ev then completes the slot with what only the game's
   parameter names. That is why no per-thread "inside an open" flag is needed:
   the nested call cannot be told apart, but it needs nothing told. */
static uint32_t hk_open(void **handle, const uint8_t *param, void *work, size_t sz)
{
    static uint32_t (*orig)(void **, const uint8_t *, void *, size_t);
    if (!orig) {
        orig = (uint32_t (*)(void **, const uint8_t *, void *, size_t))g_sdk.open;
    }
    int manual = *(int32_t *)(param + P_DEVICE) == 1 && *(int32_t *)(param + P_MODE) == 1;
    uint8_t p[P_SIZE];
    if (!manual) {
        cpu_manual(p, param);
    }
    const uint8_t *open_p = manual ? param : p;
    void *owned = NULL;
    if (!manual && !back_work(p, &work, &sz, &owned)) {
        O2N_ERR("audren: cannot allocate local renderer work buffer");
        return 0xf801;
    }
    uint32_t r = orig(handle, open_p, work, sz);
    if (r) {
        o2n_gpu_arena_free(owned);
        O2N_ERR("audren: SDK OpenAudioRenderer failed 0x%x", r);
        return r;
    }
    o2n_spin_lock(&g_ar_mu);
    AudRen *a = NULL;
    for (int i = 0; i < AR_MAX && !a; i++) {
        if (!g_ar[i].handle[0]) {
            a = &g_ar[i];
        }
    }
    if (a) {
        /* The dump belongs to the render thread and outlives the renderer it
           starts before (the render thread's first frames are already in
           audio.raw): a memset over the slot must not take its file, its
           seconds and its sample count with it, which silently ended the
           dump at the game's first open. */
        FILE *dump = a->dump;
        uint32_t dump_seconds = a->dump_seconds;
        uint64_t dump_samples = a->dump_samples;
        memset(a, 0, sizeof *a);
        a->dump = dump;
        a->dump_seconds = dump_seconds;
        a->dump_samples = dump_samples;
        a->handle[0] = handle[0];
        a->handle[1] = handle[1];
        a->owned = owned;
        a->manual = manual;
        __atomic_store_n(&a->open, 1, __ATOMIC_RELEASE);
    }
    o2n_spin_unlock(&g_ar_mu);
    if (!manual) {
        O2N_INFO("audren: renderer %d opened from the game (original device %d mode %d -> CPU / "
                 "manual)",
                 a ? (int)(a - g_ar) : -1, *(int32_t *)(param + P_DEVICE),
                 *(int32_t *)(param + P_MODE));
    }
    return r;
}

/* nxnative ar_open, the event form. The SDK's with-event overload opens the
   renderer through the no-event one and then re-reads the parameter it was
   given to pick its branch: device 1 + mode 1 creates the game's renderer
   event in ev, anything else asks the renderer for its DSP event, which a CPU
   renderer does not have (AudioRenderSystem::QuerySystemEvent returns 0x40299
   and the SDK aborts). So this hook hands the overload a CPU + manual copy
   while the game's parameter stays as it built it, and the nested no-event
   hook - which sees the copy - records the slot once.

   What the copy cannot carry is the game's own device, which decides the work
   buffer backing, so this hook backs it; and the renderer's event, which the
   runtime's render thread signals in place of the game's
   ExecuteAudioRendererRendering. */
static uint32_t hk_open_ev(void **handle, void *ev, const uint8_t *param, void *work, size_t sz)
{
    static uint32_t (*orig)(void **, void *, const uint8_t *, void *, size_t);
    if (!orig) {
        orig = (uint32_t (*)(void **, void *, const uint8_t *, void *, size_t))g_sdk.open_ev;
    }
    int device = *(int32_t *)(param + P_DEVICE), mode = *(int32_t *)(param + P_MODE);
    int manual = device == 1 && mode == 1;
    uint8_t p[P_SIZE];
    if (!manual) {
        cpu_manual(p, param);
    }
    const uint8_t *open_p = manual ? param : p;
    void *owned = NULL;
    if (device == 0 && !back_work(open_p, &work, &sz, &owned)) {
        O2N_ERR("audren: cannot allocate local renderer work buffer");
        return 0xf801;
    }
    uint32_t r = orig(handle, ev, open_p, work, sz);
    if (r) {
        o2n_gpu_arena_free(owned);
        O2N_ERR("audren: SDK OpenAudioRenderer (with event) failed 0x%x", r);
        return r;
    }
    if (manual) {
        /* The game asked for CPU + manual itself and drives the renderer (and
           its event) through ExecuteAudioRendererRendering: nothing to add. */
        O2N_INFO("audren: renderer opened from the game (explicit CPU / manual%s)",
                 ev ? ", the game drives its event" : "");
        return r;
    }
    o2n_spin_lock(&g_ar_mu);
    AudRen *a = NULL;
    for (int i = 0; i < AR_MAX && !a; i++) {
        if (g_ar[i].handle[0] == handle[0]) {
            a = &g_ar[i];
        }
    }
    if (a) {
        o2n_spin_lock(&a->mu);
        a->manual = 0; /* the runtime renders it, so Update clears its event */
        __atomic_store_n(&a->ev, ev, __ATOMIC_RELEASE);
        a->owned = owned;
        o2n_spin_unlock(&a->mu);
        owned = NULL; /* the slot releases it at close */
    }
    o2n_spin_unlock(&g_ar_mu);
    o2n_gpu_arena_free(owned); /* no slot: nothing will free it at close */
    O2N_INFO("audren: renderer %d opened from the game (original device %d mode %d -> CPU / "
             "manual%s)",
             a ? (int)(a - g_ar) : -1, device, mode,
             ev ? ", the runtime signals its event every frame" : "");
    if (!a) {
        O2N_ERR("audren: no renderer slot: this renderer is not rendered");
    } else if (ev && !g_sdk.signal_event) {
        O2N_ERR("audren: the SDK has no SignalSystemEvent: the game's frame wait is never woken");
    }
    return r;
}

/* nxnative h_ar_Close: stop this renderer's frames and their signal first, then
   the SDK (which destroys the renderer and the game's event). */
static void hk_close(void *obj, void *state)
{
    static void (*orig)(void *, void *);
    if (!orig) {
        orig = (void (*)(void *, void *))g_sdk.close;
    }
    void *owned = NULL;
    o2n_spin_lock(&g_ar_mu);
    AudRen *a = NULL;
    for (int i = 0; i < AR_MAX; i++) {
        if (g_ar[i].handle[0] == obj) {
            a = &g_ar[i];
            __atomic_store_n(&g_ar[i].open, 0, __ATOMIC_RELEASE);
            g_ar[i].handle[0] = NULL;
            owned = g_ar[i].owned;
            g_ar[i].owned = NULL;
            break;
        }
    }
    if (a) {
        /* The render thread reads sys and ev under mu, and holds it across a
           render and its signal: after this it sees neither, so the SDK below
           can destroy the renderer and the game's event, and a signal can no
           longer reach a freed event. The slot is held here and not reused
           until it is clear (g_ar_mu), so mu cannot belong to a later
           renderer. */
        o2n_spin_lock(&a->mu);
        __atomic_store_n(&a->ev, NULL, __ATOMIC_RELEASE);
        a->sys = NULL;
        o2n_spin_unlock(&a->mu);
    }
    o2n_spin_unlock(&g_ar_mu);
    orig(obj, state);
    o2n_gpu_arena_free(owned); /* after the SDK: the render thread and the SDK are done with it */
}

/* nxnative ar_of_sys: the renderer an AudioRenderSystem belongs to. The host's
   render thread drives slot 0; a game thread's ExecuteAudioRendererRendering
   call is the game's own explicit CPU + manual renderer, which the SDK runs
   itself. A system not seen yet belongs to the one open renderer whose system
   is not known: the game's first RequestUpdate (hk_update) or render names it,
   and the render thread renders only once it has. */
static AudRen *ar_of_sys(uint8_t *sys)
{
    o2n_spin_lock(&g_ar_mu);
    AudRen *found = NULL, *unk = NULL;
    int nunk = 0;
    for (int i = 0; i < AR_MAX && !found; i++) {
        if (!g_ar[i].handle[0]) {
            continue;
        }
        if (g_ar[i].sys == sys) {
            found = &g_ar[i];
        } else if (!g_ar[i].sys) {
            unk = &g_ar[i];
            nunk++;
        }
    }
    if (!found && nunk == 1) {
        found = unk;
        found->sys = sys;
    }
    o2n_spin_unlock(&g_ar_mu);
    return found;
}

/* nxnative h_ar_ImplExec: render one frame manually. */
static uint32_t hk_exec_impl(uint8_t *impl)
{
    uint8_t *sys = impl + impl_sys_off();
    AudRen *a = ar_of_sys(sys);
    if (!a) {
        O2N_ERR("audren: a render of a renderer the host did not open");
        return 0xf801;
    }
    if (!a->sys) {
        a->sys = sys;
    }
    if (a->manual) {
        /* The game opened a CPU + manual renderer itself: it runs the frames,
           so the SDK's own render (which the game expects) is the right one.
           Rendering it here as well would advance its voices twice. */
        static uint32_t (*orig)(void *);
        if (!orig) {
            orig = (uint32_t (*)(void *))g_sdk.exec_impl;
        }
        return orig(impl);
    }
    /* A frame the game rendered itself: its stereo fold is the output the
       render thread's next block plays. Rendering into a local buffer (as
       this did) threw the frame away and advanced the voices for nothing.
       No mu: the SDK's Update can call this while holding it, and a spin
       lock taken twice on one thread never releases. */
    int nout = 0;
    o2n_audren_render((void *)a, sys, a->game_pcm, &nout);
    if (nout > 0) {
        __atomic_store_n(&a->sink_n, nout, __ATOMIC_RELEASE);
    }
    return 0;
}

/* The update's response: a 0x40-byte header whose +0x04..+0x1c words are the
   sizes in bytes of the sections that follow it, in this order: behaviour,
   memory pools, voices, voice-channel resources, effects, performance. The
   voice section holds one 0x10-byte entry per voice: the samples of its wave
   buffer the DSP played (a u64) and the wave buffers it consumed (a u32). A
   game releases a one-shot voice when the played count reaches the buffer it
   queued, so a response that never moves leaves its voice pool full and no
   further sound effect starts: that is told apart here from a mix that loses
   a voice it was given.

   Two reads went wrong here and made every number meaningless: the voice
   section was looked for after the resource section as well (landing in the
   resources), and +0x0c was taken as a voice count when it is that section's
   size in bytes (0x400 = 64 voices of 0x10). */
enum {
    RESP_HEADER = 0x40,
    RESP_BEHAVIOUR = 0x04,
    RESP_POOLS = 0x08,
    RESP_VOICES = 0x0c,
    RESP_RESOURCES = 0x10,
    RESP_EFFECTS = 0x14,
    RESP_PERF = 0x18,
    RESP_TOTAL = 0x1c,
    RESP_VOICE = 0x10, /* one voice in the response */
    RESP_LOGS = 8,     /* response summaries logged in all */
    RESP_EVERY = 12000 /* updates between the later ones (a minute at 200 Hz) */
};

/* The voice section's offset and entry count, 0 when the header does not lead
   inside the buffer. Pure: tests/audren_cpu.c builds headers with it. */
static int resp_voices(const uint8_t *p, size_t on, uint64_t *voff, uint64_t *n)
{
    if (!p || on < RESP_HEADER + 4) {
        return 0;
    }
    uint32_t behav, pools, voices;
    memcpy(&behav, p + RESP_BEHAVIOUR, 4);
    memcpy(&pools, p + RESP_POOLS, 4);
    memcpy(&voices, p + RESP_VOICES, 4);
    uint64_t at = RESP_HEADER + (uint64_t)behav + pools;
    uint64_t cnt = voices / RESP_VOICE;
    if (!cnt || at >= on) {
        return 0;
    }
    if (at + cnt * RESP_VOICE > on) {
        cnt = (on - at) / RESP_VOICE;
    }
    if (!cnt) {
        return 0;
    }
    *voff = at;
    *n = cnt;
    return 1;
}

static void ar_response_log(AudRen *a, const void *o, size_t on)
{
    if (!o || on < RESP_HEADER + 4) {
        return;
    }
    const uint8_t *p = (const uint8_t *)o;
    if (!a->resp.hdr) {
        a->resp.hdr = 1;
        uint32_t v[8];
        for (int i = 0; i < 8; i++) {
            memcpy(&v[i], p + i * 4, 4);
        }
        O2N_INFO("audren: update response header: %#x %u %u %u %u %u %u %u (revision, then the "
                 "byte sizes of behaviour, pools, voices, resources, effects, performance and "
                 "the whole response)",
                 v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
    }
    uint64_t voff, n;
    if (!resp_voices(p, on, &voff, &n)) {
        a->resp.bad++;
        return;
    }
    uint64_t with = 0, maxp = 0, maxb = 0, shown = 0, sum = 0;
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t *q = p + voff + i * RESP_VOICE;
        uint64_t played;
        uint32_t buf;
        memcpy(&played, q, 8);
        memcpy(&buf, q + 8, 4);
        if (!played && !buf) {
            continue;
        }
        with++;
        sum += played;
        if (played > maxp) {
            maxp = played;
        }
        if (buf > maxb) {
            maxb = buf;
        }
        /* The first few voices with progress: played samples and wave
           buffers, one line each. */
        if (shown < 4) {
            shown++;
            O2N_INFO("audren: update response voice %llu: played %llu samples, %u wave buffers "
                     "consumed",
                     (unsigned long long)i, (unsigned long long)played, buf);
        }
    }
    uint64_t u = __atomic_load_n(&a->updates, __ATOMIC_RELAXED);
    if (a->resp.logs < RESP_LOGS && (!(u % RESP_EVERY) || a->resp.logs < 4)) {
        a->resp.logs++;
        O2N_INFO("audren: update #%llu response: %llu voices, %llu reporting progress (%llu "
                 "samples in all), up to %llu samples and %llu wave buffers consumed%s",
                 (unsigned long long)u, (unsigned long long)n, (unsigned long long)with,
                 (unsigned long long)sum, (unsigned long long)maxp, (unsigned long long)maxb,
                 a->resp.bad ? ", some responses did not fit their buffer" : "");
    }
}

/* nxnative h_ars_Update: run the SDK update, then clear the renderer's event,
   atomically against rendering: Horizon's Update clears it under the renderer's
   lock, so a signal from a frame rendered before this RequestUpdate is
   discarded and the game's next wait blocks until a frame processes it. */
static uint32_t hk_update(uint8_t *sys, void *o, size_t on, void *p, size_t pn, const void *in,
                          size_t inn)
{
    static uint32_t (*orig)(uint8_t *, void *, size_t, void *, size_t, const void *, size_t);
    if (!orig) {
        orig = (uint32_t (*)(uint8_t *, void *, size_t, void *, size_t, const void *, size_t))
            g_sdk.update;
    }
    AudRen *a = ar_of_sys(sys);
    if (!a || a->manual) {
        return orig(sys, o, on, p, pn, in, inn);
    }
    __atomic_fetch_add(&a->updates, 1, __ATOMIC_RELAXED);
    o2n_spin_lock(&a->mu);
    uint64_t r = __atomic_load_n(&a->renders, __ATOMIC_RELAXED);
    uint32_t res = orig(sys, o, on, p, pn, in, inn);
    void *ev = __atomic_load_n(&a->ev, __ATOMIC_ACQUIRE);
    if (res == 0 && ev && g_sdk.clear_event) {
        ((void (*)(void *))g_sdk.clear_event)(ev);
    }
    a->last_r = r;
    a->updated = 1;
    o2n_spin_unlock(&a->mu);
    /* A nonzero result is the SDK's own update refusing the game's frame:
       the game's voice and mix changes then never reach the renderer at all,
       which is silence for everything but what was set up before. Logged
       once, with the sizes the game passed. */
    if (res && !a->resp.res) {
        a->resp.res = res;
        O2N_ERR("audren: the game's renderer update failed 0x%x (out 0x%lx, perf 0x%lx, in "
                "0x%lx bytes): its voices and mixes never reach the renderer",
                res, (unsigned long)on, (unsigned long)pn, (unsigned long)inn);
    }
    if (res == 0) {
        ar_response_log(a, o, on);
    }
    return res;
}

#define FN(f) ((uint64_t)(uintptr_t)&(f))

const O2nHookDef g_o2n_audren_hooks[] = {
    {"_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE",
     FN(hk_work_size)},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameter"
     "EPvm",
     FN(hk_open)},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_"
     "22AudioRendererParameterEPvm",
     FN(hk_open_ev)},
    {"_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE", FN(hk_close)},
    {"_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRenderer"
     "RenderingEv",
     FN(hk_exec_impl)},
    {"_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm", FN(hk_update)},
};
const uint32_t g_o2n_audren_hook_count = O2N_ARRAY_SIZE(g_o2n_audren_hooks);

#define SYM(n, field) {n, (uint16_t)__builtin_offsetof(O2nAudRenSdk, field), false, false}

const O2nHookSym g_o2n_audren_syms[] = {
    SYM("_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE",
        work_size),
    SYM("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererPa"
        "rameterEPvm",
        open),
    SYM("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_"
        "22AudioRendererParameterEPvm",
        open_ev),
    SYM("_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE", close),
    SYM("_ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE", exec),
    SYM("_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRenderer"
        "RenderingEv",
        exec_impl),
    SYM("_ZN2nn5audio6server17AudioRenderSystem29ExecuteAudioRendererRenderingEv", exec_ars),
    SYM("_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm", update),
    SYM("_ZN2nn5audio6server17AudioRenderSystem10UpdateImplEPvmS3_mPKvm", update_impl),
    SYM("_ZNK2nn5audio6server17AudioRenderSystem16GetExecutionModeEv", mode),
    SYM("_ZNK2nn5audio6server17AudioRenderSystem18GetRenderingDeviceEv", device),
    SYM("_ZNK2nn5audio6server17AudioRenderSystem26GetCommandBufferWorkBufferEv", cbuf),
    SYM("_ZNK2nn5audio6server17AudioRenderSystem30GetCommandBufferWorkBufferSizeEv", cbsz),
    SYM("_ZN2nn5audio6server17AudioRenderSystem15GenerateCommandEPvm", gen),
    SYM("_ZN2nn5audio6server17AudioRenderSystem15GenerateCommandENS_4SpanISt4byteEE", gen20),
    SYM("_ZN2nn5audio3dsp20CommandListProcessor17SetProcessTimeMaxEj", tmax),
    SYM("_ZN2nn5audio3dsp20CommandListProcessor5SetupEPKvm", setup),
    SYM("_ZN2nn5audio3dsp20CommandListProcessor7ProcessEv", process),
    SYM("_ZN2nn2os12SdkMutexType4LockEv", lock),
    SYM("_ZN2nn2os12SdkMutexType6UnlockEv", unlock),
    SYM("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", lock_mutex),
    SYM("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", unlock_mutex),
    SYM("_ZN2nn2os16ClearSystemEventEPNS0_15SystemEventTypeE", clear_event),
    SYM("_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE", signal_event),
};
const uint32_t g_o2n_audren_sym_count = O2N_ARRAY_SIZE(g_o2n_audren_syms);
