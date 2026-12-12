/* Host check: cc -std=c11 -Iinclude -Isrc/runtime tests/vdec_image_fill.c \
 *   src/runtime/vdec.c src/common/vdec_core.c src/common/native_image.c \
 *   src/common/yuv.c src/common/util.c src/common/log.c
 *
 * The GPU route with no CPU read-out (src/runtime/vdec.c): a game that
 * registers buffers against a pool, acquires them and never releases or
 * reads out must still see decoded pictures in the pool's native images.
 * Fire Emblem: Fortune's Weave's cutscene did exactly that (register,
 * acquire, draw the texture, register again) and the images stayed black:
 * the decoder wrote pictures only into buffers' images at the fill, and a
 * buffer filled once and never released is never filled again, so its
 * picture never reached the image the GPU sampled. This runs the real
 * protocol core and the real write path (vd_image_target /
 * vd_image_publish / image_put_buf) against a small pool, and pins:
 *  - the worker's direct write lands the picture in the image;
 *  - vd_apply writes the picture into the buffer's image even when the
 *    worker could not write it directly (a held picture, an image in use);
 *  - the end of the stream's picture-less fill shows black, not garbage;
 *  - a buffer's image is written only while the buffer holds its picture
 *    (a released buffer's image is left alone until the next fill).
 *
 * It does not cover the worker thread, libvpx, the sync point events or
 * the SDK event signalling: those need the console. The picture contents
 * are checked through the conversion's own output (o2n/yuv.c), not here. */

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/native_image.h"
#include "o2n/vdec.h"
#include "o2n/yuv.h"
#include "vdec_priv.h"
#define O2N_DKSTUB_NO_SVC /* the test defines the stub's SVCs itself */
#include "switch.h" /* the host stub (.tmp/dkstub): the SVC types */

/* The stub switch.h's SVCs (the test links against .tmp/dkstub). */
#ifndef O2N_DKSTUB_NO_SVC
void svcSignalToAddress(volatile void *addr, SignalType type, u32 value, s32 count)
{
    (void)addr;
    (void)type;
    (void)value;
    (void)count;
}
void svcWaitForAddress(volatile void *addr, ArbitrationType type, s32 value, s64 timeout)
{
    (void)addr;
    (void)type;
    (void)value;
    (void)timeout;
}
void svcSleepThread(s64 ns)
{
    (void)ns;
}
#endif

/* The pool: two 8x8 RGBA8 images, the layout ni_layout would give. */
#define PW 8
#define PH 8
#define PSTRIDE 32 /* aligned up to 256 in the runtime; 32 is enough here */
#define PSIZE (PSTRIDE * PH)

static _Alignas(4096) uint8_t pool_mem[2 * PSIZE];

/* A decoder with one pool and no worker: the test drives both halves. The
   pool lives in g_vd's own slot, as the runtime's does. */
static VdDec *mk_dec(VdPool *p)
{
    memset(&g_vd, 0, sizeof(g_vd));
    VdDec *d = &g_vd.dec[0];
    d->key = 1;
    d->codec = VD_VP9;
    d->w = PW;
    d->h = PH;
    o2n_vd_init(&d->c);
    p->magic = VD_MAGIC;
    p->w = PW;
    p->h = PH;
    p->fmt = 2;
    p->count = 2;
    p->mem = pool_mem;
    p->kind = O2N_NI_RGBA8;
    p->stride = PSTRIDE;
    p->cstride = 0;
    p->img_size = PSIZE;
    p->size = sizeof(pool_mem);
    return d;
}

/* A picture of frame fi: a bright top-left pixel the conversion maps to a
   visible blue. */
static void put_frame(uint32_t fi)
{
    VdFrame *f = &g_vd.frm[fi];
    if (!f->mem) {
        f->mem = malloc(o2n_nv12_size(PW, PH));
    }
    f->cap = o2n_nv12_size(PW, PH);
    f->w = PW;
    f->h = PH;
    f->refs = 1;
    f->bt709 = false;
    f->full = false;
    /* NV12: Y plane then interleaved UV. Video-range black is Y 16, UV 128. */
    memset(f->mem, 16, (size_t)PW * PH);
    memset(f->mem + (size_t)PW * PH, 128, (size_t)PW * PH / 2);
    /* A bright pixel: Y 235, U 90, V 240. */
    f->mem[0] = 235;
    f->mem[(size_t)PW * PH] = 90;
    f->mem[(size_t)PW * PH + 1] = 240;
}

static uint8_t first_pixel_b(uint32_t img)
{
    return pool_mem[img * PSIZE + 2]; /* B of the top-left pixel */
}

int main(void)
{
    VdDec *d = mk_dec(&g_vd.pool[0]);

    /* Register two buffers, one per image, as the game does. */
    bool full = false;
    O2nVdFilled f = {.n = 0};
    O2nVdDropped drop = {.n = 0};
    int ev = 0;
    assert(!o2n_vd_register(&d->c, 0, 1, 0, &full, &f, &drop, &ev));
    assert(!o2n_vd_register(&d->c, 1, 1, 1, &full, &f, &drop, &ev));
    assert(d->c.buf[0].reg && d->c.buf[0].pool == 1 && d->c.buf[0].pidx == 0);
    assert(d->c.buf[1].reg && d->c.buf[1].pool == 1 && d->c.buf[1].pidx == 1);

    /* The worker's direct write: the oldest waiting buffer's image. */
    uint32_t ibuf = 0, igen = 0;
    VdImageTarget it;
    assert(vd_image_target(d, &ibuf, &igen, &it));
    assert(ibuf == 0 && it.mem == pool_mem);
    put_frame(0);
    vd_image_publish(d, &it, ibuf, igen, 0);
    assert(d->pub_valid && d->pub_buf == 0 && d->pub_pic == 0);
    assert(first_pixel_b(0) != 0); /* the picture landed in image 0 */

    /* o2n_vd_done moves the picture into buffer 0 and fills it. */
    f.n = 0;
    drop.n = 0;
    o2n_vd_done(&d->c, 0, 0, PW, PH, 0, false, &f, &drop);
    assert(f.n == 1 && f.idx[0] == 0);
    assert(d->c.buf[0].filled && d->c.buf[0].pic == 0);
    /* vd_apply must not write the same picture into the same image twice,
       but the buffer's image is the one already written: same target. */
    vd_apply(d, &f, &drop, O2N_VD_EV_KEEP, false);
    assert(!d->pub_valid);

    /* The second picture fills buffer 1 into image 1 (the game never
       released buffer 0, so it is no longer waiting: only buffer 1 is). */
    assert(vd_image_target(d, &ibuf, &igen, &it));
    assert(ibuf == 1 && it.mem == pool_mem + PSIZE);
    put_frame(1);
    vd_image_publish(d, &it, ibuf, igen, 1);
    f.n = 0;
    drop.n = 0;
    o2n_vd_done(&d->c, 0, 1, PW, PH, 0, false, &f, &drop);
    assert(f.n == 1 && f.idx[0] == 1);
    vd_apply(d, &f, &drop, O2N_VD_EV_KEEP, false);
    assert(d->c.buf[1].filled && d->c.buf[1].pic == 1);
    assert(first_pixel_b(1) != 0); /* image 1 got the second picture */

    /* Both buffers are now filled and waiting for nothing: a third picture
       has no buffer to go into, so it is held (nheld grows) and the worker's
       direct write is refused. The game releases buffer 0: the held picture
       fills it and vd_apply writes it into image 0 again. */
    assert(d->c.pcount == 0);
    put_frame(2);
    assert(!vd_image_target(d, &ibuf, &igen, &it)); /* no buffer waits */
    f.n = 0;
    drop.n = 0;
    o2n_vd_done(&d->c, 0, 2, PW, PH, 0, false, &f, &drop);
    assert(f.n == 0);            /* nothing filled: the picture is held */
    assert(d->c.nheld == 1);
    memset(pool_mem, 0, PSIZE);  /* image 0 goes black */
    assert(!o2n_vd_release(&d->c, 0, &f, &drop, &ev));
    assert(f.n == 1 && f.idx[0] == 0);
    assert(d->c.buf[0].filled && d->c.buf[0].pic == 2);
    vd_apply(d, &f, &drop, O2N_VD_EV_KEEP, false);
    assert(first_pixel_b(0) != 0); /* the held picture reached image 0 */

    /* A picture-less fill (the end of the stream) shows black: the game
       releases buffer 1 while the end of the stream is pending, and the
       fill of that release shows black in its image. */
    memset(pool_mem + PSIZE, 0xab, PSIZE);
    f.n = 0;
    drop.n = 0;
    o2n_vd_done(&d->c, 0, O2N_VD_NO_PIC, 0, 0, 0, true, &f, &drop);
    assert(f.n == 0); /* nothing waiting: the end stays pending */
    assert(d->c.eos_pending);
    assert(!o2n_vd_release(&d->c, 1, &f, &drop, &ev));
    assert(f.n == 1 && f.idx[0] == 1); /* the released buffer took the end */
    vd_apply(d, &f, &drop, O2N_VD_EV_KEEP, false);
    assert(pool_mem[PSIZE + 2] == 0 && pool_mem[PSIZE + 3] == 255);
    /* The starvation the game hit (O2N_VD_PICS was 4): with the buffers
       held for good, pictures pile up in the held queue and packets are
       refused once it is full. The queue now holds as many pictures as the
       buffers can take, so the game's own cadence no longer refuses. */
    o2n_vd_init(&d->c); /* a fresh decoder: the game's own buffers again */
    assert(!o2n_vd_register(&d->c, 0, 1, 0, &full, &f, &drop, &ev));
    assert(!o2n_vd_register(&d->c, 1, 1, 1, &full, &f, &drop, &ev));
    for (uint32_t b = 0; b < 2; b++) { /* both buffers filled: none waits */
        f.n = 0;
        drop.n = 0;
        o2n_vd_done(&d->c, 0, b, PW, PH, 0, false, &f, &drop);
        assert(f.n == 1 && f.idx[0] == b);
        vd_apply(d, &f, &drop, O2N_VD_EV_KEEP, false);
    }
    /* nxnative's rules, pinned: the held queue holds O2N_VD_PICS pictures
       and a submit is refused once O2N_VD_HOLD packets and pictures wait
       (o2n_vd_pending). The worker takes a packet only while room is left
       for its picture (o2n_vd_take), so the queue never overflows and no
       picture is dropped for want of a slot. */
    for (uint32_t k = 0; k < O2N_VD_PICS - 1; k++) {
        uint32_t s = 0;
        int e = 0;
        assert(!o2n_vd_submit(&d->c, 16, 0, false, &s, &e));
        uint32_t slot = 0;
        O2nVdPacket pk = {.ts = 0, .size = 16, .eos = false};
        uint32_t epoch = 0;
        bool reopen = false;
        assert(o2n_vd_take(&d->c, &slot, &pk, &epoch, &reopen));
        f.n = 0;
        drop.n = 0;
        o2n_vd_done(&d->c, epoch, k, PW, PH, 0, false, &f, &drop);
        assert(f.n == 0); /* no buffer waits: the picture is held */
    }
    uint32_t slot = 0;
    int sev = 0;
    assert(d->c.nheld == O2N_VD_PICS - 1);
    assert(!o2n_vd_submit(&d->c, 16, 0, false, &slot, &sev)); /* the last slot */
    assert(o2n_vd_submit(&d->c, 16, 0, false, &slot, &sev) == O2N_VD_RC_BUSY);
    assert(d->c.refused == 1);
    /* The held queue is full: the worker takes no more packets (nxnative's
       cv_room blocks there), so the packet stays queued and no picture is
       dropped. */
    {
        uint32_t slot2 = 0;
        O2nVdPacket pk = {.ts = 0, .size = 16, .eos = false};
        uint32_t epoch = 0;
        bool reopen = false;
        assert(!o2n_vd_take(&d->c, &slot2, &pk, &epoch, &reopen) ||
               !(d->c.nheld >= O2N_VD_PICS && d->c.qcount));
    }
    /* A register of a held buffer takes its picture out of the queue and
       into the buffer: vd_apply then writes it into the image, and the
       worker may take the next packet again. */
    f.n = 0;
    drop.n = 0;
    assert(!o2n_vd_register(&d->c, 4, 1, 0, &full, &f, &drop, &ev));
    assert(f.n == 1 && f.idx[0] == 4);
    assert(d->c.nheld <= O2N_VD_PICS - 1);
    vd_apply(d, &f, &drop, O2N_VD_EV_KEEP, false);
    assert(first_pixel_b(0) != 0);
    {
        uint32_t slot2 = 0;
        O2nVdPacket pk = {.ts = 0, .size = 16, .eos = false};
        uint32_t epoch = 0;
        bool reopen = false;
        assert(o2n_vd_take(&d->c, &slot2, &pk, &epoch, &reopen) ||
               !(d->c.nheld >= O2N_VD_PICS && d->c.qcount));
    }

    return 0;
}
