/* Host check: cc -std=c11 -Iinclude tests/slab_dkchunk.c src/common/slab.c \
 *   src/common/util.c
 *
 * The GPU arena now serves deko3d's small allocations too (nvn_dk.c
 * dk_alloc): the command buffer's control memory chunks (1 KiB each, the
 * size whose failure dropped a submit when the 80 MiB newlib heap filled)
 * caller's alignment is honoured up to a page, freed blocks are reused by
 * the same class, a block outside the arena is not taken for one, and a
 * block that outlives a trim keeps its ownership (the trim race: a live
 * block whose pages were dropped read as foreign and its free fell to the
 * caller's heap, killing the process). This is also where the slab trim
 * coverage lives now that the shader buffers are heap only.
 *
 * The arena lives in static storage: the slab's own arrays are large and
 * its base must be page aligned, which a stack object does not give. */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "o2n/slab.h"

#define CHUNK 1024u /* deko3d's CtrlMemChunk size class */

static _Alignas(4096) uint8_t raw[8 * O2N_SLAB_PAGE];
static O2nSlab slab;

int main(void)
{
    uintptr_t off = (uintptr_t)raw & (O2N_SLAB_PAGE - 1);
    uint8_t *base = off ? raw + (O2N_SLAB_PAGE - off) : raw;
    assert(((uintptr_t)base & (O2N_SLAB_PAGE - 1)) == 0);
    assert(o2n_slab_init(&slab, base, (size_t)(raw + sizeof(raw) - base)));

    /* A control chunk: 1 KiB, align 16, inside the arena. */
    void *a = o2n_slab_alloc(&slab, 16, CHUNK);
    assert(a && (uintptr_t)a % 16 == 0);
    assert(o2n_slab_owns(&slab, a) && o2n_slab_size(&slab, a) >= CHUNK);

    /* The caller's alignment is honoured up to a page. */
    void *b = o2n_slab_alloc(&slab, 256, CHUNK);
    assert(b && (uintptr_t)b % 256 == 0);
    void *c = o2n_slab_alloc(&slab, O2N_SLAB_PAGE, CHUNK);
    assert(c && (uintptr_t)c % O2N_SLAB_PAGE == 0);

    /* Free and reuse: the same class hands the block back out. */
    o2n_slab_free(&slab, a);
    void *d = o2n_slab_alloc(&slab, 16, CHUNK);
    assert(d && o2n_slab_owns(&slab, d));

    /* A block of another size class does not serve a 1 KiB request. */
    void *e = o2n_slab_alloc(&slab, 16, 64);
    assert(e && o2n_slab_size(&slab, e) < CHUNK);

    /* Outside the arena: not ours, and free of it is a no-op. */
    uint8_t outside[64];
    assert(!o2n_slab_owns(&slab, outside));
    o2n_slab_free(&slab, outside);

    /* Alignment above a page fails, as the arena documents. */
    assert(!o2n_slab_alloc(&slab, 2 * O2N_SLAB_PAGE, CHUNK));

    /* Many chunks at once, then all freed: the arena keeps working. */
    void *many[64];
    for (int i = 0; i < 64; i++) {
        many[i] = o2n_slab_alloc(&slab, 16, CHUNK);
        assert(many[i]);
    }
    for (int i = 0; i < 64; i++) {
        o2n_slab_free(&slab, many[i]);
    }
    void *again = o2n_slab_alloc(&slab, 16, CHUNK);
    assert(again && o2n_slab_owns(&slab, again));

    /* Trim race: a block that outlives a trim keeps its ownership, so its
       free routes to the slab and not to the caller's heap. The trim never
       drops the pages a live block occupies, so owns stays true across it. */
    uint8_t *live = o2n_slab_alloc(&slab, 16, 11280);
    assert(live && o2n_slab_owns(&slab, live));
    assert(o2n_slab_trim(&slab, O2N_SLAB_PAGE) == (size_t)slab.pages << O2N_SLAB_PAGE_SHIFT);
    assert(o2n_slab_owns(&slab, live) && o2n_slab_size(&slab, live) >= 11280);
    o2n_slab_free(&slab, live);
    /* The freed block went back to the slab (its page is reused), not to
       the heap: the next alloc of the same class hands it straight back. */
    uint8_t *re = o2n_slab_alloc(&slab, 16, 11280);
    assert(re == live && o2n_slab_owns(&slab, re));
    o2n_slab_free(&slab, re);
    return 0;
}
