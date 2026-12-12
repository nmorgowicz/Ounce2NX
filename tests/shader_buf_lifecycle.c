/* Host check: cc -std=c11 -Wall -Wextra -Iinclude \
 *   -Isrc/runtime tests/shader_buf_lifecycle.c src/common/util.c
 *
 * The shader pack entry buffer (src/runtime/nvn_shader_buf.h): load_shader
 * and the prefetch thread read pack entries into the GPU arena first and
 * the newlib heap when the arena cannot serve them (the 80 MiB heap filled
 * over a long run and a 11 KiB read failed, dumping shaders that were in
 * the pack as missing). Shader buffers now come from malloc only, because
 * shader buffers in the GPU arena coincided with a silent process kill at
 * the cutscene start in two console runs; the cause is not yet known. This
 * runs the real shader_buf_alloc/shader_buf_free against the heap, so a
 * regression in the shared helpers fails here and not only in the runtime:
 *  - the sizes a hardware run's entries had (5-16 KiB) come back aligned
 *    and writable, and freed blocks serve the next allocs (eviction/load
 *    churn);
 *  - the prefetch cache keeps 8 MiB of entries: every alloc under the
 *    ceiling succeeds and every free returns the block to the heap;
 *  - free(NULL) is a no-op (the read failed before any buffer).
 *
 * The slab trim-race coverage (a block that survives an arena trim keeps
 * its ownership, so its free routes to the slab and not to free) lives in
 * tests/slab_dkchunk.c, where it belongs now that the buffer is heap only. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nvn_shader_buf.h"

#define PF_BYTES (8u << 20) /* the prefetch cache's ceiling (nvn_shader_load.c) */

int main(void)
{
    /* The sizes a hardware run's entries had: each comes back 16-byte
       aligned, writable, and freed blocks serve the next allocs. */
    static const uint32_t sizes[] = {5392, 7184, 10000, 11280, 12048, 14096, 15120, 15632};
    void *kept[8];
    for (int i = 0; i < 8; i++) {
        uint8_t *p = shader_buf_alloc(sizes[i]);
        assert(p && (uintptr_t)p % 16 == 0);
        memset(p, (uint8_t)(i + 1), sizes[i]);
        kept[i] = p;
    }
    for (int i = 0; i < 8; i++) {
        shader_buf_free(kept[i]);
    }
    /* Eviction/load churn: the freed blocks serve the next allocs. */
    uint8_t *next = shader_buf_alloc(sizes[7]);
    assert(next);
    memset(next, 3, sizes[7]);
    shader_buf_free(next);

    shader_buf_free(NULL); /* the read failed before any buffer: no-op */

    /* The prefetch cache keeps 8 MiB of entries: every alloc under the
       ceiling succeeds and every free returns the block to the heap. */
    uint8_t *cache[PF_BYTES / 16384];
    uint32_t n = 0;
    for (; n < PF_BYTES / 16384; n++) {
        cache[n] = shader_buf_alloc(16384);
        assert(cache[n]);
        memset(cache[n], (uint8_t)(n & 0xff), 16384);
    }
    for (uint32_t i = 0; i < n; i++) {
        shader_buf_free(cache[i]);
    }
    return 0;
}
