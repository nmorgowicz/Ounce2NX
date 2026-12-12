/* Diagnostic file writer: launcher main thread only (uses newlib and fsdev),
   see o2n/diagfile.h. */

#include "o2n/diagfile.h"

#include <switch.h>

#include <stdio.h>
#include <string.h>

#include "o2n/log.h"
#include "o2n/gfx.h"

#define QUEUE 8u /* power of two */

static O2nDiagFile *g_queue[QUEUE];
static uint32_t g_head; /* the writer's: next file to write */
static uint32_t g_tail; /* the poster's: next free place */
static uint8_t g_buf[O2N_DIAGFILE_STEP];

bool o2n_diagfile_busy(const O2nDiagFile *d)
{
    return __atomic_load_n(&d->state, __ATOMIC_ACQUIRE) != 0;
}

bool o2n_diagfile_post(O2nDiagFile *d)
{
    if (o2n_diagfile_busy(d)) {
        return false;
    }
    uint32_t t = __atomic_load_n(&g_tail, __ATOMIC_RELAXED);
    if (t - __atomic_load_n(&g_head, __ATOMIC_ACQUIRE) >= QUEUE) {
        return false;
    }
    d->writes = d->seg = 0;
    d->at = d->seg_at = d->t_open = d->t_write = 0;
    d->t_post = armGetSystemTick();
    d->ok = true;
    d->f = NULL;
    __atomic_store_n(&d->state, 1u, __ATOMIC_RELAXED);
    g_queue[t & (QUEUE - 1)] = d;
    __atomic_store_n(&g_tail, t + 1, __ATOMIC_RELEASE);
    return true;
}

/* The segments' next bytes, copied into buf. */
static size_t seg_fill(O2nDiagFile *d, uint8_t *buf, size_t max)
{
    size_t n = 0;
    while (n < max && d->seg < d->nsegs) {
        const O2nDiagSeg *s = &d->segs[d->seg];
        if (d->seg_at >= s->size) {
            d->seg++;
            d->seg_at = 0;
            continue;
        }
        uint64_t left = s->size - d->seg_at;
        size_t k = left < max - n ? (size_t)left : max - n;
        memcpy(buf + n, (const uint8_t *)s->p + d->seg_at, k);
        d->seg_at += k;
        n += k;
    }
    return n;
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void close_file(O2nDiagFile *d, bool finished)
{
    if (d->f && fclose((FILE *)d->f) != 0) {
        d->ok = false;
    }
    d->f = NULL;
    bool ok = d->ok && finished && d->at == d->size;
    uint64_t now = armGetSystemTick();
    O2N_INFO("diagnostic file %s: %lu of %lu KiB written in %u writes, %lu ms writing, %lu ms "
             "after it was handed over%s",
             base_name(d->path), (unsigned long)(d->at >> 10), (unsigned long)(d->size >> 10),
             d->writes, (unsigned long)(armTicksToNs(d->t_write) / 1000000ull),
             (unsigned long)(armTicksToNs(now - d->t_post) / 1000000ull),
             ok ? "" : finished ? " (failed)" : " (not finished at the stop)");
    if (d->done) {
        d->done(d, ok);
    }
    __atomic_store_n(&d->state, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_head, g_head + 1, __ATOMIC_RELEASE);
}

/* One write of the oldest file; true while files are left. */
static bool step(void)
{
    if (g_head == __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE)) {
        return false;
    }
    O2nDiagFile *d = g_queue[g_head & (QUEUE - 1)];
    if (!d->f) {
        FILE *f = fopen(d->path, "wb");
        if (!f) {
            O2N_ERR("diagnostic file: cannot open %s", d->path);
            d->ok = false;
            close_file(d, true);
            return true;
        }
        /* Each write is one piece; the pieces are big enough without the
           FILE buffer. */
        setvbuf(f, NULL, _IONBF, 0);
        d->f = f;
        d->t_open = armGetSystemTick();
    }
    size_t n = 0;
    if (d->at < d->size) {
        size_t max = d->size - d->at < sizeof(g_buf) ? (size_t)(d->size - d->at) : sizeof(g_buf);
        n = d->fill ? d->fill(d, d->at, g_buf, max) : seg_fill(d, g_buf, max);
        if (n > max) {
            n = 0;
        }
    }
    if (n) {
        uint64_t t0 = armGetSystemTick();
        bool w = fwrite(g_buf, n, 1, (FILE *)d->f) == 1;
        d->t_write += armGetSystemTick() - t0;
        d->writes++;
        d->at += n;
        if (!w) {
            d->ok = false;
        }
    } else if (d->at < d->size) {
        d->ok = false; /* the maker's data ended early */
    }
    if (!d->ok || d->at >= d->size) {
        close_file(d, true);
    }
    return true;
}

void o2n_diagfile_tick(void)
{
    uint32_t head = g_head;
    step();
    if (head != g_head) {
        o2n_gfx_kick();
    }
}

void o2n_diagfile_finish(uint64_t budget_ns)
{
    uint64_t t0 = armGetSystemTick();
    while (armTicksToNs(armGetSystemTick() - t0) < budget_ns && step()) {
    }
    if (g_head != __atomic_load_n(&g_tail, __ATOMIC_ACQUIRE)) {
        O2nDiagFile *d = g_queue[g_head & (QUEUE - 1)];
        close_file(d, false);
    }
}
