#pragma once

/*
 * State shared by the nn::codec decoder's two halves (o2n/vdec.h):
 *  - vdec.c: the SDK entry points, on the game's threads (no libnx thread
 *    state, no newlib other than memcpy / memset; leaf SVCs only);
 *  - vdec_vpx.c: the worker, a libnx thread that runs libvpx, converts
 *    pictures to NV12 and owns every allocation (game threads never
 *    allocate or free: they ask the worker, and wait).
 *
 * One spinlock (g_vd.lk) guards decoders, pools, pictures and sync point
 * events. Nothing slow runs under it: decoding, converting and the copies
 * out to the game happen outside, with the picture referenced.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/spin.h"
#include "o2n/vdec.h"
#include "o2n/vdec_core.h"

#define VD_MAX_DEC 8
#define VD_MAX_POOL 64
#define VD_MAX_FRAMES 48
#define VD_MAX_SPT 64

#define VD_MAGIC 0x4456324fu      /* "O2VD": a decoder type or a pool type the runtime made */
#define VD_SYNC_MAGIC 0x5356324fu /* "O2VS": a sync handle the runtime made */
#define VD_SPT_MAGIC 0x5456324fu  /* "O2VT": a sync point event the runtime made */

/* Where the runtime keeps its fields in the SDK's opaque types. The SDK's
   decoder type is 0x260 bytes with its event at +8 (its Initialize clears
   0x260 bytes, GetVp9DecoderSubmissionReadyEvent answers type + 8); its
   image pool type at least 0x18 (InitializeDecoderImagePool clears 0x18);
   a sync point event 0x80 (the player keeps one at +0x128 and the next
   field at +0x1a8). A SystemEventType is 0x30 bytes or less (its state byte
   is at +0x28). */
#define VD_EVENT_OFF 0x8
#define VD_SPT_OFF 0x40

enum { VD_VP8, VD_VP9, VD_H264, VD_AV1 };

enum {
    VD_REQ_NONE,
    VD_REQ_GROW, /* input slot req_slot to at least req_size bytes */
    VD_REQ_FREE, /* Finalize: codec, input slots and pictures go */
};

/* A decoded picture: NV12, w × h at stride w. refs: the decoder's (waiting
   list or buffer) and each reader's; 0 free, its memory kept for the next. */
typedef struct {
    uint8_t *mem;
    uint32_t cap;
    uint16_t w, h;
    bool bt709, full;
    uint32_t refs;
} VdFrame;

typedef struct {
    uint32_t magic;
    uint16_t w, h;
    uint32_t fmt, count;
    void *type; /* the client's pool type */
} VdPool;

/* In the client's decoder type. */
typedef struct {
    uint32_t magic;
    uint32_t key;
} VdTypeHead;

/* In the client's sync point event, at VD_SPT_OFF (its SystemEventType at
   +0). */
typedef struct {
    uint32_t magic;
    uint32_t armed;
    uint32_t want[4]; /* the sync handle: magic, decoder key, index, generation */
    uint32_t sig;     /* reached on the worker: the notifier signals it */
} VdSpt;

typedef struct {
    uint32_t key; /* 0 free, else index + 1 | generation << 8 */
    uint32_t gen;
    int codec;
    uint16_t w, h;
    void *type;
    void *event; /* the submission-ready SystemEventType, in the type */
    int ev_want;  /* O2N_VD_EV_*: the state the worker left for the notifier */
    bool ev_pend; /* ev_want is to be applied */
    O2nVdCore c;
    uint8_t *in[O2N_VD_HOLD];
    uint32_t in_cap[O2N_VD_HOLD];
    bool quit;
    uint32_t req; /* VD_REQ_*, back to 0 when done (address-waited) */
    uint32_t req_slot;
    uint64_t req_size;
    uint32_t req_ok;
    O2nSpin rq; /* one request at a time */
    /* Statistics (worker). */
    uint64_t dec_n, dec_ns, dec_max, cvt_ns, nopic;
    uint32_t once; /* errors logged once (bits) */
    /* Picture properties asked for before the picture came (game threads,
       g_vd.lk): with the SDK's movie player, its frame read then fails. */
    uint32_t props_early;
} VdDec;

typedef struct {
    O2nVdecSdk sdk;
    O2nSpin lk;
    VdDec dec[VD_MAX_DEC];
    VdPool pool[VD_MAX_POOL];
    VdFrame frm[VD_MAX_FRAMES];
    void *spt[VD_MAX_SPT]; /* armed sync point events */
    uint32_t work;         /* worker wake counter (address-waited) */
    uint32_t nseq;         /* notifier wake counter (address-waited) */
    bool worker_up;
    uint32_t worker_want; /* 0 at boot; 1 deferred; 2 asked for; 3 started or failed */
    /* Pictures the game read out (ReadDecoderOutputImage*, game threads,
       atomic): all reads, and those with no picture to read (black). The
       first read with a picture logs what the game's memory holds after it
       (read_noted). */
    uint32_t reads, reads_black;
    bool read_noted;
} VdState;

extern VdState g_vd;

/* vdec.c, with g_vd.lk held: what a protocol call let go of and filled. sdk:
   the caller is a thread the SDK knows (a game thread), which signals the
   events at once; else (the worker) they are left for the notifier, and the
   result says whether to wake it (vd_wake_notifier, after the lock). */
bool vd_apply(VdDec *d, const O2nVdFilled *f, const O2nVdDropped *drop, int ev, bool sdk);
void vd_wake_worker(void);
void vd_wake_notifier(void);
/* vdec_vpx.c, launcher thread at boot. */
bool vd_worker_start(void);
