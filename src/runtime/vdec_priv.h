#pragma once

/*
 * State shared by the nn::codec decoder's two halves (o2n/vdec.h):
 *  - vdec.c: the SDK entry points, on the game's threads (no libnx thread
 *    state, no newlib other than memcpy / memset; leaf SVCs only);
 *  - vdec_vpx.c: the worker, a libnx thread that runs libvpx, converts
 *    pictures to NV12 and owns every allocation (game threads never
 *    allocate or free: they ask the worker, and wait).
 *
 * Pictures live as NV12 frames; an image pool's native images (RGBA8 or
 * NV12, o2n/native_image.h) are written from them, in the pool's format,
 * before the sync event that announces the picture fires. The image memory
 * is the client's; the decoder only writes it.
 *
 * One spinlock (g_vd.lk) guards decoders, pools, pictures and sync point
 * events. Nothing slow runs under it in the usual path: decoding,
 * converting and the copies out to the game happen outside, with the
 * picture referenced, and the worker writes the picture into the image it
 * expects to fill before it takes the lock. Only when a picture waits for a
 * buffer and is delivered to a different image later does that copy run
 * under the lock (before the sync event fires).
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/native_image.h"
#include "o2n/spin.h"
#include "o2n/vdec.h"
#include "o2n/vdec_core.h"

#define VD_MAX_DEC 8
#define VD_MAX_POOL 64
/* As many pictures as the protocol's waiting queue (O2N_VD_PICS) can hold,
   plus the buffers' own (O2N_VD_BUFS) and the one being decoded: the worker
   blocks once the queue is full, but the buffers' pictures and the one in
   flight still need memory (vdec_vpx.c's frame_get). */
#define VD_MAX_FRAMES (O2N_VD_PICS + O2N_VD_BUFS + 1)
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
    /* The pool's native images (o2n/native_image.h): a block of handles and
       the pitch-linear layout the decoder writes and the GPU samples. The
       memory is the client's (InitializeDecoderImagePool's buffer), or an
       alias pool's images made elsewhere; the decoder only writes it. */
    uint32_t ni_base;
    uint8_t *mem;
    uint32_t kind; /* O2N_NI_* */
    uint32_t stride, cstride;
    uint64_t img_size;
    uint64_t size; /* bytes the client gave (not for an alias pool) */
    bool alias;    /* the handles are another owner's: do not unregister */
} VdPool;

/* One image of a pool, as the worker needs it outside the lock while it
   writes a picture into it. */
typedef struct {
    uint8_t *mem;
    uint32_t kind, stride, cstride;
    uint16_t w, h;
} VdImageTarget;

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
    /* Protocol calls the game made (g_vd.lk): registers, acquires and
       releases, and the pictures the core placed into buffers. Logged at
       Finalize: they show which way the game drives the decoder. */
    uint32_t nreg, nacq, nrel;
    /* Worker: the image it wrote before o2n_vd_done (vd_image_publish), so
       vd_apply does not write the same picture into the same image again.
       The worker alone touches these. */
    bool pub_valid;
    uint32_t pub_buf, pub_gen, pub_pic;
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
/* vdec.c, worker: the pool image the picture of the packet just taken will
   most likely land in (the oldest waiting buffer's, with no picture held
   back), for the worker to write during the decode and so keep the write
   off g_vd.lk. False when it cannot tell or that image is in use. */
bool vd_image_target(VdDec *d, uint32_t *buf, uint32_t *gen, VdImageTarget *t);
/* vdec.c, worker: writes pic's picture into t (the image vd_image_target
   gave), cleans the cache over it and remembers it for vd_apply. */
void vd_image_publish(VdDec *d, const VdImageTarget *t, uint32_t buf, uint32_t gen,
                      uint32_t pic);
/* vdec_vpx.c, launcher thread at boot. */
bool vd_worker_start(void);
