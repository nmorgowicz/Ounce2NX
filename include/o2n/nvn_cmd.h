#pragma once

/*
 * NVN command buffers, recorded by the runtime (src/runtime/nvn.c).
 *
 * The game records on its own threads. Each NVN command becomes a record in
 * the game's command memory: {u32 op, u32 size}, then the payload, padded to
 * 8 bytes. The GPU never reads these records. At submit, the graphics
 * service thread replays them into deko3d.
 *
 * As in NVN, command memory holds only commands. What strings a recording
 * together lives in the game's control memory, as 8-byte entries:
 *   0                          end of the list
 *   1 << 62 | len/8 << 44 | addr/8    a piece of records (addr, len bytes)
 *   2 << 62 | addr/8           the list goes on at addr (control memory ran out)
 * The command handle is the address of the first entry.
 *
 * Counts follow NVN, because games position their memory rings with them:
 * GetCommandMemoryUsed counts the record bytes since the last
 * AddCommandMemory; GetControlMemoryUsed counts the entries written into the
 * last AddControlMemory block.
 *
 * The record lives in place, inside the game's NVNcommandBuffer. It is
 * portable and runs on game threads (no libc).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_NVN_CMD_MAGIC 0x434E5632u /* "2VNC" */

/* NVNcommandBufferMemoryEvent */
#define O2N_NVN_OUT_OF_COMMAND_MEMORY 0
#define O2N_NVN_OUT_OF_CONTROL_MEMORY 1

#define O2N_NVN_CTL_PIECE 1ull
#define O2N_NVN_CTL_LINK 2ull
#define O2N_NVN_PIECE_MAX (((1ull << 18) - 1) * 8)
#define O2N_NVN_REC_MAX 0x10000u /* largest record, header included */

/* NVN2 push constants (nvnCommandBufferPush{Graphics,Compute}Constants).
   The game pushes bytes into blocks: graphics has six blocks, compute two,
   each O2N_NVN_PUSH_SIZE bytes. A record snapshots the pushed bytes at
   record time. domain 0 is graphics, 1 compute; off is the byte offset
   inside the block. off and size are multiples of 4: deko3d's constant
   pushes take 32-bit words. */
#define O2N_NVN_PUSH_SIZE 0x100u
#define O2N_NVN_PUSH_BLOCKS_GFX 6u
#define O2N_NVN_PUSH_BLOCKS_COMPUTE 2u

typedef struct {
    uint32_t domain; /* 0 graphics, 1 compute */
    uint32_t block;
    uint32_t off;  /* byte offset inside the block */
    uint32_t size; /* bytes in data */
    uint8_t data[];
} RecPush;
_Static_assert(sizeof(RecPush) == 16, "push constant record header");

typedef void (*O2nNvnMemCb)(void *cmdbuf, int event, size_t min_size, void *data);

typedef struct {
    uint32_t magic;      /* 0x00 */
    uint32_t recording;  /* 0x04 */
    uint8_t *cur;        /* 0x08 write position in the current command memory */
    uint64_t game10;     /* 0x10 left to the game: SDK code inlined into games writes here
                            (seen on NVN1 titles); the runtime never uses it */
    uint8_t *end;        /* 0x18 */
    uint8_t *piece;      /* 0x20 first record of the open piece (NULL: none) */
    O2nNvnMemCb cb;      /* 0x28 */
    void *cb_data;       /* 0x30 */
    void *dev;           /* 0x38 */
    uint64_t cmd_used;   /* 0x40 */
    uint64_t cmd_size;   /* 0x48 */
    uint8_t *ctl;        /* 0x50 write position in the current control memory */
    uint8_t *ctl_end;    /* 0x58 */
    uint64_t ctl_used;   /* 0x60 */
    uint64_t ctl_size;   /* 0x68 */
    uint64_t *handle;    /* 0x70 the recording's first entry (NULL: none yet) */
    uint64_t pending;    /* 0x78 a closed piece not yet written into control memory */
    int64_t copy_row;    /* 0x80 SetCopyRowStride: command buffer state */
    int64_t copy_image;  /* 0x88 SetCopyImageStride */
    uint32_t drops;      /* 0x90 records dropped for lack of memory */
    uint32_t cb_depth;   /* 0x94 inside the game's memory callback */
} O2nNvnCmd;

_Static_assert(offsetof(O2nNvnCmd, game10) == 0x10, "game-owned bytes");
/* The game's NVNcommandBuffer: 0xA0 bytes in the NVN headers; a 160-byte
   record ran this title. */
_Static_assert(sizeof(O2nNvnCmd) <= 0xA0, "NVNcommandBuffer");

void o2n_nvn_cmd_init(O2nNvnCmd *c, void *dev);
void o2n_nvn_cmd_set_callback(O2nNvnCmd *c, O2nNvnMemCb cb);
void o2n_nvn_cmd_set_callback_data(O2nNvnCmd *c, void *data);
/* mem is the CPU address of the command memory (pool storage + offset). */
void o2n_nvn_cmd_add_command(O2nNvnCmd *c, void *mem, size_t size);
void o2n_nvn_cmd_add_control(O2nNvnCmd *c, void *mem, size_t size);
void o2n_nvn_cmd_begin(O2nNvnCmd *c);
/* The handle, or 0 when there was no control memory for the end entry. */
uint64_t o2n_nvn_cmd_end(O2nNvnCmd *c);
/* Room for a record of op with payload bytes; returns the payload (8-byte
   aligned) or NULL (not recording, or no memory: counted in drops). */
void *o2n_nvn_cmd_put(O2nNvnCmd *c, uint32_t op, uint32_t payload);
/* One nvnCommandBufferPush{Graphics,Compute}Constants call. Valid calls are
   recorded as RecPush with the caller's bytes inline; invalid ones
   (including off or size not a multiple of 4) are dropped without a
   record. Returns one of O2N_NVN_PUSH_*. */
enum {
    O2N_NVN_PUSH_OK = 0,
    O2N_NVN_PUSH_BAD_DOMAIN, /* domain is not 0 or 1 */
    O2N_NVN_PUSH_BAD_BLOCK,  /* block past the domain's block count */
    O2N_NVN_PUSH_BAD_RANGE,  /* off/size outside the block, unaligned, or no data */
    O2N_NVN_PUSH_DROPPED,    /* not recording, or out of command memory */
};
int o2n_nvn_cmd_push(O2nNvnCmd *c, uint32_t op, uint32_t domain, uint64_t block,
                     uint64_t off, uint64_t size, const void *data);
/* nvnCommandBufferCallCommands: the recording at handle runs here. Its
   pieces join this recording's control list (its command memory must stay
   as it is until the list is submitted, as in NVN). Returns false when the
   list at handle is bad or control memory ran out (drops counts it). */
bool o2n_nvn_cmd_call(O2nNvnCmd *c, uint64_t handle);
/* nvnCommandBufferCopyCommands: the recording's records are copied into
   this recording's command memory (its own memory may be reused after). */
bool o2n_nvn_cmd_copy(O2nNvnCmd *c, uint64_t handle);
/* Bytes left in the current command and control memory. */
size_t o2n_nvn_cmd_command_free(const O2nNvnCmd *c);
size_t o2n_nvn_cmd_control_free(const O2nNvnCmd *c);

typedef void (*O2nNvnRecFn)(void *ctx, uint32_t op, const void *payload, uint32_t size);

typedef struct {
    uint32_t records;
    uint32_t pieces;
    uint32_t links;
    int bad;            /* 0, or why the walk stopped: 1 bad entry, 2 bad record, 3 too long */
    uint64_t bad_at;    /* address of the bad entry or record */
} O2nNvnWalk;

/* How far ahead of each record the walk prefetches the command memory. */
#define O2N_NVN_WALK_AHEAD 256u

/* Calls fn for each record of the list at handle, in order. */
void o2n_nvn_cmd_walk(uint64_t handle, O2nNvnRecFn fn, void *ctx, O2nNvnWalk *out);

#define O2N_NVN_CTL_ADDR_MASK ((1ull << 44) - 1)
#define O2N_NVN_CTL_LEN_MASK ((1ull << 18) - 1)
/* Entries in one list before the walk gives up (a cycle in bad memory). */
#define O2N_NVN_WALK_MAX_ENTRIES (1u << 22)

/* o2n_nvn_cmd_walk inlined into its caller: with fn a static function the
   compiler inlines too, a record costs no call (the service thread's replay,
   nvn_dk.c replay_list). */
static inline __attribute__((always_inline)) void
o2n_nvn_cmd_walk_inline(uint64_t handle, O2nNvnRecFn fn, void *ctx, O2nNvnWalk *out)
{
    O2nNvnWalk w = {0};
    const uint64_t *e = (const uint64_t *)(uintptr_t)handle;
    uint32_t steps = 0;
    while (e && ((uintptr_t)e & 7) == 0) {
        if (++steps > O2N_NVN_WALK_MAX_ENTRIES) {
            w.bad = 3;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        uint64_t v = *e;
        if (v == 0) {
            break;
        }
        uint64_t kind = v >> 62;
        const uint8_t *addr = (const uint8_t *)(uintptr_t)((v & O2N_NVN_CTL_ADDR_MASK) << 3);
        if (kind == O2N_NVN_CTL_LINK) {
            w.links++;
            e = (const uint64_t *)addr;
            continue;
        }
        if (kind != O2N_NVN_CTL_PIECE) {
            w.bad = 1;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        uint64_t len = ((v >> 44) & O2N_NVN_CTL_LEN_MASK) << 3;
        w.pieces++;
        const uint8_t *p = addr, *end = addr + len;
        while (p < end) {
            const uint32_t *h = (const uint32_t *)p;
            /* The records ahead, while this one is replayed: a record took
               1 to 5% less time with it in two titles.
               A prefetch never faults, past the piece's end included. */
            __builtin_prefetch(p + O2N_NVN_WALK_AHEAD);
            uint32_t size = h[1];
            if (size < 8 || (size & 7) || size > (uint64_t)(end - p) || size > O2N_NVN_REC_MAX) {
                w.bad = 2;
                w.bad_at = (uint64_t)(uintptr_t)p;
                break;
            }
            w.records++;
            if (fn) {
                fn(ctx, h[0], h + 2, size - 8);
            }
            p += size;
        }
        if (w.bad) {
            break;
        }
        e++;
    }
    if (out) {
        *out = w;
    }
}

/* One record of a flattened list: what o2n_nvn_cmd_walk_inline would have
   called fn with. */
typedef struct {
    uint32_t op;
    const void *pl;
    uint32_t size;
} O2nNvnFlatEnt;

/* Walks the list at handle into ents through push (push returns false when
   there is no room) and copies the walk result to out. Returns false when
   cut short or push failed; the records pushed before that are the walk's
   callback sequence up to where it stopped. Same entry and record format
   and same order as o2n_nvn_cmd_walk_inline. */
static inline __attribute__((always_inline)) bool
o2n_nvn_cmd_walk_flat(uint64_t handle, bool (*push)(uint32_t, const void *, uint32_t, void *),
                      void *ctx, O2nNvnWalk *out)
{
    O2nNvnWalk w = {0};
    const uint64_t *e = (const uint64_t *)(uintptr_t)handle;
    uint32_t steps = 0;
    bool ok = true;
    while (e && ((uintptr_t)e & 7) == 0) {
        if (++steps > O2N_NVN_WALK_MAX_ENTRIES) {
            w.bad = 3;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        uint64_t v = *e;
        if (v == 0) {
            break;
        }
        uint64_t kind = v >> 62;
        const uint8_t *addr = (const uint8_t *)(uintptr_t)((v & O2N_NVN_CTL_ADDR_MASK) << 3);
        if (kind == O2N_NVN_CTL_LINK) {
            w.links++;
            e = (const uint64_t *)addr;
            continue;
        }
        if (kind != O2N_NVN_CTL_PIECE) {
            w.bad = 1;
            w.bad_at = (uint64_t)(uintptr_t)e;
            break;
        }
        uint64_t len = ((v >> 44) & O2N_NVN_CTL_LEN_MASK) << 3;
        w.pieces++;
        const uint8_t *p = addr, *end = addr + len;
        while (p < end) {
            const uint32_t *h = (const uint32_t *)p;
            /* The records ahead, while this one is replayed: a record took
               1 to 5% less time with it in two titles.
               A prefetch never faults, past the piece's end included. */
            __builtin_prefetch(p + O2N_NVN_WALK_AHEAD);
            uint32_t size = h[1];
            if (size < 8 || (size & 7) || size > (uint64_t)(end - p) || size > O2N_NVN_REC_MAX) {
                w.bad = 2;
                w.bad_at = (uint64_t)(uintptr_t)p;
                break;
            }
            w.records++;
            if (!push(h[0], h + 2, size - 8, ctx)) {
                ok = false;
                w.bad = 2;
                w.bad_at = (uint64_t)(uintptr_t)p;
                break;
            }
            p += size;
        }
        if (w.bad) {
            break;
        }
        e++;
    }
    if (out) {
        *out = w;
    }
    return ok && !w.bad;
}

