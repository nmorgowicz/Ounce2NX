#pragma once

/* The storage buffer snapshot's decisions and its file (nvn_snap.c), kept
   free of the GPU and libnx so the host tests (tests/nvn_snap_state.c) run
   them. */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The file: this header (little endian), then `captured` bytes. */
typedef struct {
    char magic[8]; /* "O2NSNAP1" */
    uint64_t key, gpu_addr, bound_size, present, record;
    uint32_t stage, slot, captured, requested, queue, pad;
} SnapHeader;
_Static_assert(sizeof(SnapHeader) == 72, "snapshot header layout");

/* Bytes to copy from a buffer of `bound` bytes when `requested` were asked
   for: never more than is bound, whole words; 0 when there is nothing. */
static inline uint32_t nvn_snap_bytes(uint64_t bound, uint32_t requested)
{
    return bound < requested ? (uint32_t)bound & ~3u : requested;
}

typedef enum { SNAP_PENDING, SNAP_COMPLETE, SNAP_QUEUE_ERROR } SnapVerdict;

/* Whether the copy may be read. A queue in an error state (checked before the
   fence and again after it) makes a passed fence meaningless: the channel's
   syncpoint can advance when the GPU gave up on the work. Only a passed fence
   with no error before and after is a completed copy. */
static inline SnapVerdict nvn_snap_verdict(bool error_before, bool fence_passed,
                                           bool error_after)
{
    if (error_before) {
        return SNAP_QUEUE_ERROR;
    }
    if (!fence_passed) {
        return SNAP_PENDING;
    }
    return error_after ? SNAP_QUEUE_ERROR : SNAP_COMPLETE;
}

/* Writes the file whole to `tmp`, then renames it to `path`: a file at `path`
   is always complete. Any failure removes `tmp` and leaves no file at `path`. */
static inline bool nvn_snap_write(const char *tmp, const char *path, const SnapHeader *h,
                                  const void *data)
{
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(h, sizeof(*h), 1, f) == 1 && fwrite(data, h->captured, 1, f) == 1 &&
              fflush(f) == 0;
    if (f && fclose(f) != 0) {
        ok = false;
    }
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) {
        remove(tmp);
        remove(path);
    }
    return ok;
}
