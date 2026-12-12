/* Host check of the graphics bind cache's want cache (nvn_dk.c's
 * bc_same / bc_same_mask / bc_want_same / bc_queue_init / bc_clear): the
 * skip test matches the want against the last emit's masks, and an
 * invalidation clears both the cache and the want masks of its queue only.
 * Compile and run on the host:
 *   gcc -std=c11 -Wall -Wextra -Werror tests/nvn_bind_cache.c -o nvn_bind_cache
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* --- deko3d types (deko3d.h): the real slot counts, so the masks compare
 * exactly what the replay compares. -------------------------------------- */
typedef struct {
    uint64_t addr;
    uint32_t size;
} DkBufExtents;
typedef uint32_t DkResHandle;
enum DkStage {
    DkStage_Vertex,
    DkStage_Fragment,
    DkStage_Geometry,
    DkStage_TessCtrl,
    DkStage_TessEval,
    DkStage_Compute,
    DkStage_MaxGraphics = DkStage_Compute + 1,
};
#define DK_NUM_UNIFORM_BUFS 16
#define DK_NUM_STORAGE_BUFS 16
#define DK_NUM_TEXTURE_BINDINGS 32
#define DK_NUM_IMAGE_BINDINGS 8
#define NVN_MAX_QUEUES 8

/* --- the helpers, the one definition nvn_dk.c uses -------------------- */
typedef struct {
    DkBufExtents ubo[DK_NUM_UNIFORM_BUFS], sbuf[DK_NUM_STORAGE_BUFS];
    DkResHandle tex[DK_NUM_TEXTURE_BINDINGS], img[DK_NUM_IMAGE_BINDINGS];
    uint32_t ubo_m, sbuf_m, tex_m, img_m; /* the slots that hold a value */
} StageBinds;
static StageBinds g_bc[NVN_MAX_QUEUES][DkStage_MaxGraphics];
static StageBinds g_bc_want[NVN_MAX_QUEUES][DkStage_MaxGraphics];
static bool g_bc_want_valid[NVN_MAX_QUEUES][DkStage_MaxGraphics];

static void bc_queue_init(uint32_t qi)
{
    if (qi < NVN_MAX_QUEUES) {
        memset(g_bc[qi], 0, sizeof(g_bc[qi]));
        memset(g_bc_want_valid[qi], 0, sizeof(g_bc_want_valid[qi]));
    }
}

static void bc_clear(uint32_t qi)
{
    if (qi < NVN_MAX_QUEUES) {
        memset(g_bc[qi], 0, sizeof(g_bc[qi]));
        /* The cached want-masks went with the cache they describe. */
        memset(g_bc_want_valid[qi], 0, sizeof(g_bc_want_valid[qi]));
    }
}

static bool bc_same(uint32_t kind, const void *want, const void *have, uint32_t i)
{
    if (kind < 2) {
        const DkBufExtents *a = (const DkBufExtents *)want + i;
        const DkBufExtents *b = (const DkBufExtents *)have + i;
        return a->addr == b->addr && a->size == b->size;
    }
    return ((const DkResHandle *)want)[i] == ((const DkResHandle *)have)[i];
}

static bool bc_same_mask(uint32_t kind, const void *want, const void *have, uint32_t wm,
                         uint32_t hm, uint32_t n)
{
    if (n < 32) {
        wm &= (1u << n) - 1u;
    }
    for (uint32_t m = wm; m; m &= m - 1u) {
        uint32_t i = (uint32_t)__builtin_ctz(m);
        if (!(hm >> i & 1) || !bc_same(kind, want, have, i)) {
            return false;
        }
    }
    return true;
}

static bool bc_want_same(const StageBinds *want, const StageBinds *cw)
{
    return bc_same_mask(0, want->ubo, cw->ubo, want->ubo_m, cw->ubo_m, DK_NUM_UNIFORM_BUFS) &&
           bc_same_mask(1, want->sbuf, cw->sbuf, want->sbuf_m, cw->sbuf_m,
                        DK_NUM_STORAGE_BUFS) &&
           bc_same_mask(2, want->tex, cw->tex, want->tex_m, cw->tex_m,
                        DK_NUM_TEXTURE_BINDINGS) &&
           bc_same_mask(3, want->img, cw->img, want->img_m, cw->img_m, DK_NUM_IMAGE_BINDINGS);
}

int main(void)
{
    memset(g_bc, 0, sizeof(g_bc));
    memset(g_bc_want, 0, sizeof(g_bc_want));
    memset(g_bc_want_valid, 0, sizeof(g_bc_want_valid));

    /* bc_same_mask: an empty want matches anything. */
    StageBinds a, b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    assert(bc_same_mask(0, a.ubo, b.ubo, 0, 0, DK_NUM_UNIFORM_BUFS));

    /* Identical bindings: match. */
    a.ubo[3].addr = 0x1000;
    a.ubo[3].size = 0x100;
    a.ubo_m = 1u << 3;
    b.ubo[3] = a.ubo[3];
    b.ubo_m = 1u << 3;
    assert(bc_same_mask(0, a.ubo, b.ubo, a.ubo_m, b.ubo_m, DK_NUM_UNIFORM_BUFS));

    /* A changed value: no match. */
    b.ubo[3].addr = 0x2000;
    assert(!bc_same_mask(0, a.ubo, b.ubo, a.ubo_m, b.ubo_m, DK_NUM_UNIFORM_BUFS));
    b.ubo[3].addr = 0x1000;
    b.ubo[3].size = 0x200;
    assert(!bc_same_mask(0, a.ubo, b.ubo, a.ubo_m, b.ubo_m, DK_NUM_UNIFORM_BUFS));

    /* A slot the cache does not hold: no match. */
    b.ubo_m = 0;
    assert(!bc_same_mask(0, a.ubo, b.ubo, a.ubo_m, b.ubo_m, DK_NUM_UNIFORM_BUFS));

    /* Bits past the slot count are not looked at. */
    a.ubo_m = (1u << 3) | (1u << 20);
    b.ubo_m = 1u << 3;
    assert(!bc_same_mask(0, a.ubo, b.ubo, a.ubo_m, b.ubo_m, DK_NUM_UNIFORM_BUFS));

    /* Handles: same match, different do not. */
    a.tex[7] = 0x1234;
    a.tex_m = 1u << 7;
    b.tex[7] = 0x1234;
    b.tex_m = 1u << 7;
    assert(bc_same_mask(2, a.tex, b.tex, a.tex_m, b.tex_m, DK_NUM_TEXTURE_BINDINGS));
    b.tex[7] = 0x4321;
    assert(!bc_same_mask(2, a.tex, b.tex, a.tex_m, b.tex_m, DK_NUM_TEXTURE_BINDINGS));

    /* bc_want_same: the whole want against the last emit's. */
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    a.ubo[0].addr = 0x10;
    a.ubo[0].size = 0x100;
    a.ubo_m = 1;
    a.sbuf[2].addr = 0x20;
    a.sbuf[2].size = 0x40;
    a.sbuf_m = 1u << 2;
    a.tex[5] = 0xAA;
    a.tex_m = 1u << 5;
    a.img[1] = 0xBB;
    a.img_m = 1u << 1;
    b = a;
    assert(bc_want_same(&a, &b));
    b.ubo[0].addr = 0x11;
    assert(!bc_want_same(&a, &b));
    b = a;
    b.sbuf[2].size = 0x41;
    assert(!bc_want_same(&a, &b));
    b = a;
    b.tex[5] = 0xAB;
    assert(!bc_want_same(&a, &b));
    b = a;
    b.img[1] = 0xBC;
    assert(!bc_want_same(&a, &b));
    b = a;
    b.ubo_m = 0;
    assert(!bc_want_same(&a, &b));

    /* bc_queue_init and bc_clear: both caches of the queue go, the others
       stay; the want cache dies with them (the skip test then fails). */
    g_bc[0][DkStage_Fragment].ubo[0].addr = 0x99;
    g_bc[0][DkStage_Fragment].ubo_m = 1;
    g_bc[1][DkStage_Vertex].tex[0] = 0x77;
    g_bc[1][DkStage_Vertex].tex_m = 1;
    g_bc_want_valid[0][DkStage_Fragment] = true;
    g_bc_want_valid[1][DkStage_Vertex] = true;
    bc_queue_init(0);
    assert(g_bc[0][DkStage_Fragment].ubo_m == 0);
    assert(!g_bc_want_valid[0][DkStage_Fragment]);
    assert(g_bc[1][DkStage_Vertex].tex_m == 1);
    assert(g_bc_want_valid[1][DkStage_Vertex]);
    bc_clear(1);
    assert(g_bc[1][DkStage_Vertex].tex_m == 0);
    assert(!g_bc_want_valid[1][DkStage_Vertex]);
    assert(g_bc[0][DkStage_Fragment].ubo_m == 0); /* untouched by the other's clear */

    /* An out-of-range queue index is ignored, not fatal. */
    bc_queue_init(NVN_MAX_QUEUES);
    bc_clear(NVN_MAX_QUEUES + 3);

    return 0;
}
