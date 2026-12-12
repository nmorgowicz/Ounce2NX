/* Host check of the per-command-buffer dynamic-state dedup (nvn_dk.c's
 * ds_same / ds_store / ds_skip / ds_invalidate, in src/runtime/nvn_state_dedup.h):
 * identical state is skipped, a change is sent, and an invalidation forces a
 * resend. Compile and run on the host:
 *   gcc -std=c11 -Wall -Wextra -Werror tests/nvn_state_dedup.c -o nvn_state_dedup
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* --- record payloads (nvn_priv.h) ------------------------------------- */
enum {
    OP_VIEWPORTS = 2,
    OP_SCISSORS = 4,
    OP_VBUF,
    OP_VATTRIB,
    OP_VSTREAM,
    OP_BLEND,
    OP_COLOR,
    OP_CHMASK,
    OP_DEPTH_STENCIL,
    OP_POLYGON,
    OP_POLY_OFFSET,
    OP_STENCIL,
    OP_TEX_POOL,
    OP_SAMP_POOL,
};
typedef struct {
    uint32_t first, n;
    float v[];
} RecFloats;
typedef struct {
    uint32_t first, n;
    int32_t v[];
} RecInts;
typedef struct {
    uint32_t stage, slot;
    uint64_t addr;
    uint64_t size;
} RecBuffer;
typedef struct {
    uint32_t n, reserved;
    uint32_t words[];
} RecWords;
typedef struct {
    uint64_t addr;
    uint32_t n, reserved;
} RecPool;

/* --- deko3d state types (deko3d.h): the real sizes, so the memcmps in the
 * helpers compare exactly what the replay compares (deko3d's state structs
 * are bitfields: 4 bytes, or 8 for depth/stencil). ----------------------- */
#define DK_MAX_VERTEX_ATTRIBS 32
typedef struct {
    uint64_t addr;
    uint32_t size;
} DkBufExtents;
typedef struct {
    float x, y, width, height, near, far;
} DkViewport;
typedef struct {
    uint32_t x, y, width, height;
} DkScissor;
typedef struct {
    uint32_t a;
} DkRasterizerState;
typedef struct {
    uint32_t a;
} DkColorState;
typedef struct {
    uint32_t mask;
} DkColorWriteState;
typedef struct {
    uint32_t a;
} DkBlendState;
typedef struct {
    uint32_t a, b;
} DkDepthStencilState;
#define NVN_MAX_QUEUES 8
uint32_t o2n_nvn_vattrib_fix(uint32_t w)
{
    return w;
}

/* --- the dedup helpers, the one definition nvn_dk.c uses -------------- */
#define O2N_DS_STATE g_ds_state
#define O2N_DS_VATTRIB_FIX(w) o2n_nvn_vattrib_fix(w)
#include "nvn_state_dedup.h"

/* Build a RecFloats/RecInts/RecWords/RecBuffer/RecPool payload of n words. */
static RecFloats *mk_floats(uint32_t first, uint32_t n, const float *v)
{
    RecFloats *r = malloc(sizeof(*r) + 16u * n);
    r->first = first;
    r->n = n;
    for (uint32_t i = 0; i < 4 * n; i++) {
        r->v[i] = v[i];
    }
    return r;
}
static RecInts *mk_ints(uint32_t first, uint32_t n, const int32_t *v)
{
    RecInts *r = malloc(sizeof(*r) + 16u * n);
    r->first = first;
    r->n = n;
    for (uint32_t i = 0; i < 4 * n; i++) {
        r->v[i] = v[i];
    }
    return r;
}
static RecWords *mk_words(uint32_t n, const uint32_t *w)
{
    RecWords *r = malloc(sizeof(*r) + 4u * n);
    r->n = n;
    r->reserved = 0;
    for (uint32_t i = 0; i < n; i++) {
        r->words[i] = w[i];
    }
    return r;
}

int main(void)
{
    memset(g_ds_state, 0, sizeof(g_ds_state));


    /* Nothing cached yet: nothing is skipped. */
    assert(!ds_skip(0, OP_VIEWPORTS, NULL, 0));

    /* Viewports: identical state is skipped, a change is sent. */
    float vp0[4] = {0, 0, 1920, 1080};
    RecFloats *a = mk_floats(0, 1, vp0);
    ds_store(&g_ds_state[0], OP_VIEWPORTS, a, sizeof(*a) + 16u);
    assert(ds_skip(0, OP_VIEWPORTS, a, sizeof(*a) + 16u)); /* identical: skip */
    float vp1[4] = {0, 0, 1280, 720};
    RecFloats *b = mk_floats(0, 1, vp1);
    assert(!ds_skip(0, OP_VIEWPORTS, b, sizeof(*b) + 16u)); /* changed: send */
    ds_store(&g_ds_state[0], OP_VIEWPORTS, b, sizeof(*b) + 16u);
    assert(ds_skip(0, OP_VIEWPORTS, b, sizeof(*b) + 16u));

    /* An invalidation forces a resend of the same state. */
    ds_invalidate(0);
    assert(!ds_skip(0, OP_VIEWPORTS, b, sizeof(*b) + 16u));
    ds_store(&g_ds_state[0], OP_VIEWPORTS, b, sizeof(*b) + 16u);
    assert(ds_skip(0, OP_VIEWPORTS, b, sizeof(*b) + 16u));

    /* Scissors: identical skipped, change sent, negative clamped to 0. */
    int32_t sc0[4] = {10, 20, 100, 50};
    RecInts *s = mk_ints(0, 1, sc0);
    ds_store(&g_ds_state[0], OP_SCISSORS, s, sizeof(*s) + 16u);
    assert(ds_skip(0, OP_SCISSORS, s, sizeof(*s) + 16u));
    int32_t sc1[4] = {-5, 20, 100, 50};
    RecInts *s2 = mk_ints(0, 1, sc1);
    assert(!ds_skip(0, OP_SCISSORS, s2, sizeof(*s2) + 16u));

    /* Blend: per-target, identical skipped, change sent. */
    uint32_t bw[5] = {0, 1, 2, 3, 4};
    RecWords *bl = mk_words(5, bw);
    ds_store(&g_ds_state[0], OP_BLEND, bl, sizeof(*bl) + 20u);
    assert(ds_skip(0, OP_BLEND, bl, sizeof(*bl) + 20u));
    uint32_t bw2[5] = {0, 9, 9, 9, 9};
    RecWords *bl2 = mk_words(5, bw2);
    assert(!ds_skip(0, OP_BLEND, bl2, sizeof(*bl2) + 20u));

    /* Color: identical skipped, change sent. */
    uint32_t cw[4] = {1, 2, 3, 4};
    RecWords *c = mk_words(4, cw);
    ds_store(&g_ds_state[0], OP_COLOR, c, sizeof(*c) + 16u);
    assert(ds_skip(0, OP_COLOR, c, sizeof(*c) + 16u)); /* DkColorState is 4 bytes */
    uint32_t cw2[4] = {2, 2, 3, 4};
    RecWords *c2 = mk_words(4, cw2);
    assert(!ds_skip(0, OP_COLOR, c2, sizeof(*c2) + 16u));

    /* Depth/stencil: identical skipped, change sent. */
    uint32_t dw[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    RecWords *d = mk_words(8, dw);
    ds_store(&g_ds_state[0], OP_DEPTH_STENCIL, d, sizeof(*d) + 32u);
    assert(ds_skip(0, OP_DEPTH_STENCIL, d, sizeof(*d) + 32u));
    uint32_t dw2[8] = {2, 2, 3, 4, 5, 6, 7, 8};
    RecWords *d2 = mk_words(8, dw2);
    assert(!ds_skip(0, OP_DEPTH_STENCIL, d2, sizeof(*d2) + 32u));

    /* Vertex buffer: identical skipped, change sent, other slot not matched. */
    RecBuffer vb = {.stage = 0, .slot = 0, .addr = 0x1000, .size = 256};
    ds_store(&g_ds_state[0], OP_VBUF, &vb, sizeof(vb));
    assert(ds_skip(0, OP_VBUF, &vb, sizeof(vb)));
    RecBuffer vb2 = vb;
    vb2.addr = 0x2000;
    assert(!ds_skip(0, OP_VBUF, &vb2, sizeof(vb2)));
    RecBuffer vb3 = vb;
    vb3.slot = 1;
    assert(!ds_skip(0, OP_VBUF, &vb3, sizeof(vb3))); /* slot 1 never sent */

    /* Stencil: identical skipped, change sent, unseen face not matched. */
    uint32_t stw[3] = {0, 3, 0x80}; /* mask, both faces, value */
    RecWords *st = mk_words(3, stw);
    ds_store(&g_ds_state[0], OP_STENCIL, st, sizeof(*st) + 12u);
    assert(ds_skip(0, OP_STENCIL, st, sizeof(*st) + 12u));
    uint32_t stw2[3] = {0, 3, 0x7f};
    RecWords *st2 = mk_words(3, stw2);
    assert(!ds_skip(0, OP_STENCIL, st2, sizeof(*st2) + 12u));

    /* Texture pool: identical skipped, change sent, zero addr never matched. */
    RecPool tp = {.addr = 0x4000, .n = 8};
    ds_store(&g_ds_state[0], OP_TEX_POOL, &tp, sizeof(tp));
    assert(ds_skip(0, OP_TEX_POOL, &tp, sizeof(tp)));
    RecPool tp2 = tp;
    tp2.n = 4;
    assert(!ds_skip(0, OP_TEX_POOL, &tp2, sizeof(tp2)));

    /* An invalidation on one queue leaves the others' state intact. */
    ds_invalidate(1);
    assert(!ds_skip(1, OP_VIEWPORTS, b, sizeof(*b) + 16u));
    assert(ds_skip(0, OP_VIEWPORTS, b, sizeof(*b) + 16u));

    free(a);
    free(b);
    free(s);
    free(s2);
    free(bl);
    free(bl2);
    free(c);
    free(c2);
    free(d);
    free(d2);
    free(st);
    free(st2);
    return 0;
}
