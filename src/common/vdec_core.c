#include "o2n/vdec_core.h"

#include <string.h>

/* The protocol core of the nn::codec video decoder (o2n/vdec_core.h). Ported
   from nxnative's dm/host/hle_codec_video.c (MIT): its buffer, queue and
   event rules, without its locks, threads and codecs. */

static void drop_pic(O2nVdDropped *d, uint32_t pic)
{
    if (pic != O2N_VD_NO_PIC && d && d->n < sizeof(d->pic) / sizeof(d->pic[0])) {
        d->pic[d->n++] = pic;
    }
}

/* Removes i from a ring of indices, keeping the others' order. */
static void drop_index(uint32_t *q, uint32_t *head, uint32_t *count, uint32_t cap, uint32_t i)
{
    uint32_t n = 0, tmp[O2N_VD_BUFS];
    for (uint32_t k = 0; k < *count; k++) {
        uint32_t v = q[(*head + k) % cap];
        if (v != i) {
            tmp[n++] = v;
        }
    }
    for (uint32_t k = 0; k < n; k++) {
        q[k] = tmp[k];
    }
    *head = 0;
    *count = n;
}

static bool push(uint32_t *q, uint32_t head, uint32_t *count, uint32_t cap, uint32_t i)
{
    if (*count >= cap) {
        return false;
    }
    q[(head + *count) % cap] = i;
    (*count)++;
    return true;
}

void o2n_vd_init(O2nVdCore *c)
{
    memset(c, 0, sizeof(*c));
    for (uint32_t i = 0; i < O2N_VD_BUFS; i++) {
        c->buf[i].pic = O2N_VD_NO_PIC;
    }
}

int o2n_vd_pending(const O2nVdCore *c)
{
    return (int)c->nheld + (int)c->qcount + (c->busy ? 1 : 0);
}

/* Waiting pictures and a pending end of stream into the released buffers,
   in release order. */
static void fill(O2nVdCore *c, O2nVdFilled *f, O2nVdDropped *d)
{
    while (c->pcount && (c->nheld || c->eos_pending)) {
        uint32_t i = c->pend[c->phead];
        c->phead = (c->phead + 1) % O2N_VD_BUFS;
        c->pcount--;
        O2nVdBuf *b = &c->buf[i];
        drop_pic(d, b->pic);
        b->pic = O2N_VD_NO_PIC;
        if (c->nheld) {
            O2nVdHeld h = c->held[0];
            memmove(c->held, c->held + 1, sizeof(c->held[0]) * (O2N_VD_PICS - 1));
            c->nheld--;
            b->pic = h.pic;
            b->w = h.w;
            b->h = h.h;
            b->ts = h.ts;
            b->eos = h.eos;
            c->pictures++;
            /* The picture is in its buffer now: the caller writes it into
               the buffer's pool image (vdec.c's vd_apply) before the sync
               event fires. A game that never releases holds its buffers
               for good, so this is the only moment its picture reaches the
               image the GPU samples. */
        } else {
            b->w = b->h = 0;
            b->ts = 0;
            b->eos = true;
            c->eos_pending = false;
        }
        b->filled = true;
        b->filled_gen = b->gen;
        if (f && f->n < O2N_VD_BUFS) {
            f->idx[f->n++] = i;
        }
    }
}

/* The event says a packet can come: it comes up when one was taken (took)
   or room came back (before: the count before the change), not at every
   release. nxnative found a player that counts each signal as one packet it
   may send: raised at every release, its count grew while a seek held the
   samples back, and the packets it then sent overran the queue. */
static int ready(const O2nVdCore *c, int before, bool took)
{
    if (o2n_vd_pending(c) >= O2N_VD_READY) {
        return O2N_VD_EV_CLEAR;
    }
    return took || before >= O2N_VD_READY ? O2N_VD_EV_SIGNAL : O2N_VD_EV_KEEP;
}

uint32_t o2n_vd_register(O2nVdCore *c, uint32_t i, uint32_t pool, uint32_t pidx, bool *fifo_full,
                         O2nVdFilled *filled, O2nVdDropped *drop, int *ev)
{
    *fifo_full = false;
    *ev = O2N_VD_EV_KEEP;
    if (i >= O2N_VD_BUFS) {
        return O2N_VD_RC_BAD_ARG;
    }
    O2nVdBuf *b = &c->buf[i];
    drop_pic(drop, b->pic);
    drop_index(c->fifo, &c->fhead, &c->fcount, O2N_VD_FIFO, i);
    drop_index(c->pend, &c->phead, &c->pcount, O2N_VD_BUFS, i);
    /* A new generation, as at a Release: the handle Acquire gives for it is
       reached when a picture lands, not at once. */
    uint32_t gen = b->gen + 1;
    memset(b, 0, sizeof(*b));
    b->reg = true;
    b->pic = O2N_VD_NO_PIC;
    b->pool = pool;
    b->pidx = pidx;
    b->gen = gen ? gen : 1;
    push(c->pend, c->phead, &c->pcount, O2N_VD_BUFS, i);
    *fifo_full = !push(c->fifo, c->fhead, &c->fcount, O2N_VD_FIFO, i);
    int before = o2n_vd_pending(c);
    fill(c, filled, drop);
    *ev = ready(c, before, false);
    return 0;
}

uint32_t o2n_vd_unregister(O2nVdCore *c, uint32_t i, O2nVdDropped *drop)
{
    if (i >= O2N_VD_BUFS) {
        return O2N_VD_RC_BAD_ARG;
    }
    O2nVdBuf *b = &c->buf[i];
    drop_pic(drop, b->pic);
    b->pic = O2N_VD_NO_PIC;
    b->reg = false;
    b->filled = false;
    b->gen++;
    drop_index(c->fifo, &c->fhead, &c->fcount, O2N_VD_FIFO, i);
    drop_index(c->pend, &c->phead, &c->pcount, O2N_VD_BUFS, i);
    return 0;
}

int o2n_vd_reset(O2nVdCore *c, O2nVdDropped *drop)
{
    /* The queue starts again at its head. A packet being decoded keeps its
       input slot (the one before the head) until it is done: while it is
       busy, at most O2N_VD_HOLD - 1 packets queue, and they never wrap onto
       it. */
    c->qcount = 0;
    for (uint32_t k = 0; k < c->nheld; k++) {
        drop_pic(drop, c->held[k].pic);
    }
    c->nheld = 0;
    c->eos_pending = false;
    c->epoch++;
    c->reopen = true;
    return O2N_VD_EV_SIGNAL;
}

int o2n_vd_start(const O2nVdCore *c)
{
    return o2n_vd_pending(c) < O2N_VD_READY ? O2N_VD_EV_SIGNAL : O2N_VD_EV_KEEP;
}

uint32_t o2n_vd_submit(O2nVdCore *c, uint64_t size, int64_t ts, bool eos, uint32_t *slot,
                       int *ev)
{
    if (o2n_vd_pending(c) >= O2N_VD_HOLD) {
        c->refused++;
        *ev = O2N_VD_EV_CLEAR;
        return O2N_VD_RC_BUSY;
    }
    uint32_t s = (c->qhead + c->qcount) % O2N_VD_HOLD;
    c->q[s].ts = ts;
    c->q[s].size = size;
    c->q[s].eos = eos;
    c->qcount++;
    c->submits++;
    *slot = s;
    *ev = ready(c, 0, true);
    return 0;
}

uint32_t o2n_vd_acquire(O2nVdCore *c, uint32_t *idx, uint32_t *gen)
{
    if (!c->fcount) {
        return O2N_VD_RC_NONE;
    }
    uint32_t i = c->fifo[c->fhead];
    c->fhead = (c->fhead + 1) % O2N_VD_FIFO;
    c->fcount--;
    *idx = i;
    *gen = c->buf[i].gen;
    return 0;
}

uint32_t o2n_vd_release(O2nVdCore *c, uint32_t i, O2nVdFilled *filled, O2nVdDropped *drop,
                        int *ev)
{
    *ev = O2N_VD_EV_KEEP;
    if (i >= O2N_VD_BUFS || !c->buf[i].reg) {
        return O2N_VD_RC_BAD_ARG;
    }
    O2nVdBuf *b = &c->buf[i];
    b->gen++;
    b->filled = false;
    /* Its picture is no longer the client's to read. */
    drop_pic(drop, b->pic);
    b->pic = O2N_VD_NO_PIC;
    /* A buffer released before its picture came is still waiting for one:
       once in the queue, under its new generation. */
    drop_index(c->pend, &c->phead, &c->pcount, O2N_VD_BUFS, i);
    push(c->pend, c->phead, &c->pcount, O2N_VD_BUFS, i);
    push(c->fifo, c->fhead, &c->fcount, O2N_VD_FIFO, i);
    int before = o2n_vd_pending(c);
    fill(c, filled, drop);
    *ev = ready(c, before, false);
    return 0;
}

uint32_t o2n_vd_props(const O2nVdCore *c, uint32_t i, uint16_t *w, uint16_t *h, int64_t *ts,
                      bool *eos)
{
    if (i >= O2N_VD_BUFS) {
        return O2N_VD_RC_BAD_ARG;
    }
    const O2nVdBuf *b = &c->buf[i];
    if (!b->filled) {
        return O2N_VD_RC_NONE;
    }
    *w = b->w;
    *h = b->h;
    *ts = b->ts;
    *eos = b->eos;
    return 0;
}

bool o2n_vd_sync_reached(const O2nVdCore *c, uint32_t i, uint32_t gen)
{
    if (i >= O2N_VD_BUFS) {
        return true;
    }
    return c->buf[i].filled && c->buf[i].filled_gen >= gen;
}

bool o2n_vd_take(O2nVdCore *c, uint32_t *slot, O2nVdPacket *p, uint32_t *epoch, bool *reopen)
{
    if (c->busy || !c->qcount || c->nheld >= O2N_VD_PICS) {
        return false;
    }
    *slot = c->qhead;
    *p = c->q[c->qhead];
    c->qhead = (c->qhead + 1) % O2N_VD_HOLD;
    c->qcount--;
    c->busy = true;
    *epoch = c->epoch;
    *reopen = c->reopen;
    c->reopen = false;
    return true;
}

int o2n_vd_done(O2nVdCore *c, uint32_t epoch, uint32_t pic, uint16_t w, uint16_t h, int64_t ts,
                bool eos, O2nVdFilled *filled, O2nVdDropped *drop)
{
    int before = o2n_vd_pending(c);
    c->busy = false;
    if (epoch != c->epoch) {
        /* A Stop / Flush came since the packet was taken. */
        drop_pic(drop, pic);
    } else {
        if (pic != O2N_VD_NO_PIC && c->nheld < O2N_VD_PICS) {
            O2nVdHeld *x = &c->held[c->nheld++];
            x->pic = pic;
            x->w = w;
            x->h = h;
            x->ts = ts;
            x->eos = eos;
        } else {
            drop_pic(drop, pic);
            if (eos) {
                c->eos_pending = true;
            }
        }
        fill(c, filled, drop);
    }
    return ready(c, before, false);
}
