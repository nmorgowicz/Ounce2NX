#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nvn_priv.h"
#include "nvn_progress.h"

/* Each queue's command ring and list progress (nvn_dk.c builds and submits
   them; the stall reports in nvn_stall.c read them). Service thread only. */

/* Each queue's command ring: 16 MiB. With 4 MiB the service thread waited
   for command memory 12.9 ms a frame (8.1 of it in presents) while the GPU
   was busy 30.1 of 35.1 ms (gameplay): the
   ring, not the game's own frame pacing, limited how far ahead of the GPU the
   commands could be, so after a present the GPU held a few milliseconds of
   work and could run dry while the game prepared its next submit. The frame
   pacing summary gives the command memory a frame.
   Only the first queue gets that much, like the scratch memory: games draw
   on one queue, and the others carry copies and fences (one game: queue 2
   made 3 submits in a run, queue 3 about 1.5 small ones a frame, queue 4
   none), so they get RING_SLICES_SMALL slices (4 MiB), 36 MiB less in all.
   A queue that runs out waits for the GPU to pass its oldest slice; the
   frame pacing summary gives that wait ("other submits waited"). */
#define RING_SLICES 64
#define RING_SLICES_SMALL 16
#define RING_SLICE (256u << 10)
#define QB_OLD 8 /* replaced QueueBlock blocks a queue keeps until it closes */

/* A GPU memory block of a queue's own (queue_block), its size, and the
   smaller blocks it replaced: commands not yet run may still use them, so
   they go at queue_fini. */
typedef struct {
    DkMemBlock mem;
    uint32_t size;
    DkMemBlock old[QB_OLD];
    uint32_t nold;
} QueueBlock;
#define PROG_N 256u /* list progress slots per queue (list_passed) */

typedef struct {
    uint64_t value, ts; /* a deko3d counter report: the counter, then the GPU timestamp */
} ProgSlot;

typedef struct {
    DkMemBlock ring;
    DkMemBlock c0; /* the queue's graphics bank 0 block (c0_stage) */
    uint32_t nslices; /* RING_SLICES or RING_SLICES_SMALL */
    uint32_t slice;
    bool armed[RING_SLICES];
    DkFence fence[RING_SLICES];
    uint32_t touched[RING_SLICES];
    uint32_t ntouched;
    DkFence finish;
    /* List progress (list_passed): the seq-th list this queue ends
       (ring_submit) ends with a timestamp report into slot seq % PROG_N of
       prog, which the CPU reads uncached. */
    DkMemBlock prog;
    volatile ProgSlot *prog_cpu;
    DkGpuAddr prog_gpu;
    uint32_t seq;                    /* lists ended so far */
    uint32_t sent_seq;               /* the newest list whose kickoff was accepted */
    bool sent_valid;                 /* sent_seq is meaningful (a list may still be prepared) */
    uint64_t sent_rec;               /* that list's last record (a fault's bracket) */
    uint8_t prog_ok[PROG_N];         /* that list's slot got its report */
    uint64_t list_rec[PROG_N];       /* that list's last record (a GPU fault's bracket) */
    uint32_t slice_seq[RING_SLICES]; /* the list a slice was last in */
    bool slice_prog[RING_SLICES];    /* ... and that list's report came after all of it */
    bool slice_fenced[RING_SLICES];  /* ... and a fence came after all of it too */
    /* clear_slices: the block of the 2D image the queue clears and copies
       into slices of 3D textures. copy_slices: the block a slice of a 3D
       texture passes through. blit_image: the 2D images of a blit's source
       and destination slices. */
    QueueBlock clr, stg, bsrc, bdst;
    /* What the image holds after the queue's commands so far: the format,
       size and colour of its last clear of every channel (clr_ok), so a
       clear of the next slice with the same only copies it again. */
    bool clr_ok;
    uint32_t clr_fmt, clr_w, clr_h, clr_rgba[4];
} QueueRing;
static inline bool list_was_sent(const QueueRing *r, uint32_t seq)
{
    return r->sent_valid && seq <= r->sent_seq;
}

extern QueueRing g_rings[NVN_MAX_QUEUES];

/* Has the GPU passed the end of list seq of ring r? 1 yes, 0 no, -1 not
   known from memory (no report for that list, or its slot already holds a
   later list's): the caller then waits on a fence. A fence wait is a call
   into the GPU driver even for a fence long passed: in one run
   the service thread spent about 4% of its samples in those calls (about
   1.5 ms a frame; how many calls, and how many inside the replay, was not
   measured: the summary now counts them). The report is a timestamp at the
   crop unit, like the frame pacing ones: written once the work before it
   has gone through. */
static inline int list_passed(const QueueRing *r, uint32_t seq)
{
    uint32_t age = r->seq - seq;
    if (!r->prog_cpu || age == 0 || age > PROG_N || !r->prog_ok[seq % PROG_N]) {
        return -1;
    }
    return r->prog_cpu[seq % PROG_N].ts != 0;
}

/* The newest list of ring r whose progress report is in: the GPU has
   finished at least up to it. -1: none (nothing sent, or reports off). */
static inline int64_t newest_passed(const QueueRing *r)
{
    for (uint32_t back = 1; back <= PROG_N && back <= r->seq; back++) {
        uint32_t s = r->seq - back;
        if (list_passed(r, s) == 1) {
            return (int64_t)s;
        }
    }
    return -1;
}

/* The list of ring r that record rec is in (its index), or -1 when the ring
   does not reach back to it. */
static inline int64_t list_of_rec(const QueueRing *r, uint64_t rec)
{
    for (uint32_t back = 0; back < PROG_N && back < r->seq; back++) {
        uint32_t s = r->seq - 1 - back;
        if (r->list_rec[s % PROG_N] >= rec &&
            (s == 0 || r->list_rec[(s - 1) % PROG_N] < rec)) {
            return (int64_t)s;
        }
    }
    return -1;
}

/* The newest list the GPU has finished, by the best evidence there is: the
   draw markers' fences first (they signal where they were queued, so they
   are stream-ordered), the crop unit's end-of-list timestamp reports only
   when no marker has passed. The reports are written when the 3D pipeline
   drains, and with a deep pipeline they can trail the fences — and real
   completion — by dozens of lists (a stuck queue 1 named lists the GPU had
   passed long before, and the fatal report's bracket ended 40 lists and
   some 8000 records short of where the GPU actually hung). */
static inline int64_t newest_passed_any(uint32_t qi, const QueueRing *r)
{
    if (nvn_progress_marker_nkeys || nvn_progress_op_mask) {
        uint64_t done;
        if (nvn_progress_marker_bracket(qi, &done)) {
            int64_t s = list_of_rec(r, done);
            if (s >= 0) {
                return s;
            }
            /* The ring's list records no longer reach the marker: every
               list it names has passed. */
            return (int64_t)r->seq - 1;
        }
    }
    return newest_passed(r);
}

/* A ring wait that lasts is looked at while it lasts: each wait is a slice
   this long, and after RING_STALL_NS without the fence passing (the GPU is
   not moving) the queue's unpassed list is reported. The wait itself still
   has no deadline. */
#define RING_WAIT_SLICE_NS 100000000ull  /* 100 ms */
#define RING_STALL_NS 1000000000ull      /* 1 s */
