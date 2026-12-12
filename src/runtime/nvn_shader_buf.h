#pragma once

/*
 * The shader pack entry buffer (nvn_shader_load.c): the bytes a pack entry
 * is read into, from malloc alone. Both the load path and the prefetch
 * thread use it, and the host check (tests/shader_buf_lifecycle.c) runs
 * the real helpers against the heap.
 *
 * malloc only, because shader buffers in the GPU arena coincided with a
 * silent process kill at the cutscene start in two console runs; the cause
 * is not yet known.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* NULL when malloc cannot serve size. */
static inline uint8_t *shader_buf_alloc(size_t size)
{
    return (uint8_t *)malloc(size);
}

/* Frees what shader_buf_alloc returned (NULL is a no-op). */
static inline void shader_buf_free(uint8_t *buf)
{
    free(buf); /* free(NULL) is a no-op */
}
