#pragma once

/* The storage buffer snapshot's decisions and data layout (nvn_snap.c), kept
   free of the GPU and libnx so the host tests (tests/nvn_snap_state.c) run
   them. */

#include <stdbool.h>
#include <stdint.h>

/* The file: this header (little endian), then `captured` bytes. */
typedef struct {
    char magic[8]; /* "O2NSNAP1" */
    uint64_t key, gpu_addr, bound_size, present, record;
    uint32_t stage, slot, captured, requested, queue, pad;
} SnapHeader;
_Static_assert(sizeof(SnapHeader) == 72, "snapshot header layout");

/* The render-target snapshot's file (game.ini target_snapshot,
   logs/target-snapshot-<key>.bin), little endian: one TsFileHeader, then `count`
   entries, each a TsEntry followed by its `bytes` of data (none for a
   skipped entry). A surface's data is its texels as linear rows, top row
   first: `height` rows of `row_bytes` (width * bpp) bytes, packed, for one
   level and one layer, in the texture's own format (depth formats too:
   ZF32 is one float per texel, Z24S8 a word with depth in its low 24 bits
   and stencil in its top 8, ZF32_X24S8 a float then a stencil word). */
typedef struct {
    char magic[8]; /* "O2NTSNP1" */
    uint64_t key;     /* the shader key the snapshot was armed with */
    uint64_t present; /* game presents seen when it was taken */
    uint64_t record;  /* the draw's record number on its queue */
    uint32_t queue;   /* the draw's queue slot + 1 */
    uint32_t count;   /* entries that follow */
    uint32_t entry_size; /* sizeof(TsEntry) */
    uint32_t seen;    /* render targets bound in the frame before the draw */
} TsFileHeader;
_Static_assert(sizeof(TsFileHeader) == 48, "target snapshot header layout");

enum { TS_BEFORE = 1, TS_AFTER = 2, TS_UBO = 3 };
/* A surface's role when it was last bound: colour target index 0 to 7, or
   TS_ROLE_DEPTH for the depth/stencil target. */
#define TS_ROLE_DEPTH 8u
/* Why an entry was not copied (TsEntry.skipped). */
enum {
    TS_TAKEN = 0,
    TS_SKIP_GONE = 1,      /* finalized, or its slot holds another texture now */
    TS_SKIP_VIEW = 2,      /* no image view of the bound level and layer */
    TS_SKIP_MS = 3,        /* multisampled */
    TS_SKIP_3D = 4,        /* a 3D texture */
    TS_SKIP_FORMAT = 5,    /* no plain per-texel format (compressed or unknown) */
    TS_SKIP_COUNT = 6,     /* past the surface limit */
    TS_SKIP_BYTES = 7,     /* past the byte limit */
    TS_SKIP_BUFFER = 8,    /* a texel buffer */
    TS_SKIP_UNMAPPED = 9,  /* a source range was unmapped */
    TS_SKIP_UNCOMMITTED = 10, /* source memory was given back or not committed */
};

typedef struct {
    uint32_t kind;       /* TS_BEFORE, TS_AFTER or TS_UBO */
    uint32_t tex;        /* texture slot (the id the runtime logs); 0 for a UBO */
    uint32_t role;       /* surfaces: see TS_ROLE_DEPTH; UBO: its NVN stage (0 vertex, 1 fragment) */
    uint32_t slot;       /* UBO: binding slot; surfaces: 0 */
    uint32_t nvn_format; /* surfaces: NVN format (the view's when it sets one) */
    uint32_t dk_format;  /* surfaces: DkImageFormat */
    uint32_t width, height; /* surfaces: of the copied level; a UBO: its size by 1 */
    uint32_t layers;     /* layers copied: 1 */
    uint32_t level;      /* the copied level, counted in the image deko3d holds */
    uint32_t layer;      /* the copied layer */
    uint32_t bpp;        /* bytes per texel; 1 for a UBO */
    uint32_t row_bytes;  /* bytes per row; a UBO's size */
    uint32_t layout;     /* 0: linear rows (the GPU copy detiled it) */
    uint32_t skipped;    /* TS_TAKEN, or TS_SKIP_*: no data follows */
    uint32_t pad;
    uint64_t gpu;        /* the texture's storage or the UBO's GPU address */
    uint64_t bytes;      /* data bytes that follow */
} TsEntry;
_Static_assert(sizeof(TsEntry) == 80, "target snapshot entry layout");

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

typedef enum { SNAP_GPU_ACTIVE, SNAP_GPU_ABANDONED, SNAP_GPU_RETIRED } SnapGpuLifetime;

/* A failed queue may signal later fences without completing their work.
   Only queue destruction, or a passed fence on a healthy queue, retires
   the GPU's references to staging memory. */
static inline SnapGpuLifetime nvn_snap_gpu_lifetime(bool queue_destroyed, bool queue_failed,
                                                    bool fence_passed)
{
    if (queue_destroyed || (!queue_failed && fence_passed)) {
        return SNAP_GPU_RETIRED;
    }
    return queue_failed ? SNAP_GPU_ABANDONED : SNAP_GPU_ACTIVE;
}

