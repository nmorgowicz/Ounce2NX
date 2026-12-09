/*
 * The native image registry (o2n/native_image.h). The video decoder's image
 * pools register their images here and the NVN layer looks them up, so a
 * handle the game got from nn::codec names the exact memory, pitch and
 * format the GPU must sample.
 *
 * A fixed table under a spinlock: game threads (the decoder's entry points)
 * and the game's own rendering threads (NVN texture creation) both call it,
 * and nothing here allocates or calls libc.
 */
#include "o2n/native_image.h"

#include <stddef.h>

#include "o2n/spin.h"

#define NI_RANGES 32

typedef struct {
    uint32_t base, count;
    O2nNiImage im;
    void *owner;
} NiRange;

static NiRange g_ni[NI_RANGES];
static O2nSpin g_ni_lk = O2N_SPIN_INIT;
static uint32_t g_ni_next;

uint32_t o2n_ni_alloc(uint32_t count)
{
    if (!count || count > O2N_NI_SPAN) {
        return 0;
    }
    o2n_spin_lock(&g_ni_lk);
    uint32_t base = g_ni_next ? g_ni_next : O2N_NI_FIRST;
    if (base < O2N_NI_FIRST || base > O2N_NI_LAST ||
        count - 1u > O2N_NI_LAST - base) {
        o2n_spin_unlock(&g_ni_lk);
        return 0;
    }
    g_ni_next = base + count;
    o2n_spin_unlock(&g_ni_lk);
    return base;
}

/* Whether im describes whole, separate images that lie in its own memory. */
static bool ni_valid(const O2nNiImage *im)
{
    if (!im || !im->mem || !im->count || !im->width || !im->height ||
        im->width > 0xffffu || im->height > 0xffffu) {
        return false;
    }
    uint64_t need;
    if (im->kind == O2N_NI_RGBA8) {
        if (im->chroma_stride || im->stride < im->width * 4u) {
            return false;
        }
        need = (uint64_t)im->stride * im->height;
    } else if (im->kind == O2N_NI_NV12) {
        /* An interleaved chroma row holds one U V pair a pixel, so an odd
           width still needs both bytes of its last pair. */
        uint32_t row = im->width + (im->width & 1u);
        if (im->stride < im->width || im->chroma_stride < row) {
            return false;
        }
        need = (uint64_t)im->stride * im->height +
               (uint64_t)im->chroma_stride * ((im->height + 1u) / 2u);
    } else {
        return false;
    }
    if (im->image_size < need) {
        return false;
    }
    /* Every image must lie after its predecessor without wrapping the
       address space: o2n_ni_lookup adds index * image_size to mem. */
    if (im->image_size > UINT64_MAX / im->count) {
        return false;
    }
    uint64_t span = im->image_size * im->count;
    if (span > UINTPTR_MAX - (uint64_t)(uintptr_t)im->mem) {
        return false;
    }
    return true;
}

static bool ni_overlaps(uint32_t base, uint32_t count)
{
    for (uint32_t k = 0; k < NI_RANGES; k++) {
        const NiRange *r = &g_ni[k];
        if (!r->count) {
            continue;
        }
        if (base < r->base + r->count && r->base < base + count) {
            return true;
        }
    }
    return false;
}

bool o2n_ni_register(uint32_t base, const O2nNiImage *im, void *owner)
{
    if (!im || !ni_valid(im) || base < O2N_NI_FIRST || base > O2N_NI_LAST ||
        im->count - 1u > O2N_NI_LAST - base) {
        return false;
    }
    o2n_spin_lock(&g_ni_lk);
    bool ok = false;
    if (!ni_overlaps(base, im->count)) {
        for (uint32_t k = 0; k < NI_RANGES && !ok; k++) {
            if (!g_ni[k].count) {
                g_ni[k].base = base;
                g_ni[k].count = im->count;
                g_ni[k].im = *im;
                g_ni[k].owner = owner;
                ok = true;
            }
        }
    }
    o2n_spin_unlock(&g_ni_lk);
    return ok;
}

void o2n_ni_unregister(uint32_t base, void *owner)
{
    o2n_spin_lock(&g_ni_lk);
    for (uint32_t k = 0; k < NI_RANGES; k++) {
        NiRange *r = &g_ni[k];
        if (r->count && r->base == base && (!owner || r->owner == owner)) {
            r->count = 0;
            r->owner = NULL;
        }
    }
    o2n_spin_unlock(&g_ni_lk);
}

bool o2n_ni_lookup(uint32_t handle, uint32_t *index, O2nNiImage *out)
{
    if (!out || handle < O2N_NI_FIRST || handle > O2N_NI_LAST) {
        return false;
    }
    bool ok = false;
    o2n_spin_lock(&g_ni_lk);
    for (uint32_t k = 0; k < NI_RANGES && !ok; k++) {
        const NiRange *r = &g_ni[k];
        if (r->count && handle >= r->base && handle - r->base < r->count) {
            uint32_t i = handle - r->base;
            *out = r->im;
            out->mem = (const uint8_t *)r->im.mem + (uint64_t)i * r->im.image_size;
            if (index) {
                *index = i;
            }
            ok = true;
        }
    }
    o2n_spin_unlock(&g_ni_lk);
    return ok;
}
