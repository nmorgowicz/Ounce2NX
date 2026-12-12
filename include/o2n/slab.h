#pragma once

/*
 * A small allocator over one fixed arena, usable from any thread (game threads
 * included: no libc, an O2nSpin lock). deko3d allocates through it (its device
 * allocator callbacks): objects on the service thread, and command buffer
 * control memory while a game thread records.
 *
 * The arena is split into pages of O2N_SLAB_PAGE bytes. A page either holds
 * blocks of one size class (16 bytes to half a page, powers of two), or is
 * part of a run of whole pages for one large block. A block of size class 2^k
 * is aligned to 2^k; a large block to a page. Alignments above a page fail.
 * This file is portable.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/spin.h"

#define O2N_SLAB_PAGE_SHIFT 16
#define O2N_SLAB_PAGE (1u << O2N_SLAB_PAGE_SHIFT)
#define O2N_SLAB_MIN_SHIFT 4
#define O2N_SLAB_CLASSES (O2N_SLAB_PAGE_SHIFT - O2N_SLAB_MIN_SHIFT) /* 16 B .. 32 KiB */
#define O2N_SLAB_MAX_PAGES 8192u                                    /* 512 MiB */

typedef struct {
    O2nSpin lock;
    uint8_t *base;      /* page aligned */
    uint32_t pages;
    uint32_t used_pages;
    uint64_t in_use;    /* bytes handed out (block sizes) */
    uint64_t peak;
    uint64_t fails;
    void *free_list[O2N_SLAB_CLASSES];
    /* Per page: 0 free; 1 + class for a small-block page; 0x80 the first
       page of a large block, 0x81 a following page. */
    uint8_t kind[O2N_SLAB_MAX_PAGES];
    uint32_t run[O2N_SLAB_MAX_PAGES]; /* pages of the large block that starts here */
} O2nSlab;

/* base must be page aligned; size is rounded down to whole pages. */
bool o2n_slab_init(O2nSlab *s, void *base, size_t size);
/* Makes the arena size bytes long (rounded down to whole pages, never
   smaller than now): for an arena whose memory grows at its end. Callers
   serialize grow with each other; allocations may run meanwhile. */
bool o2n_slab_grow(O2nSlab *s, size_t size);
/* Ends the arena after its last page still in use, rounded up to step bytes
   (a power of two, at least a page), never larger than now, and never below
   the highest page a block occupies: a block that survived the trim keeps its
   memory mapped, so its owns test stays true and its free stays on the slab.
   Returns the arena's size in bytes. Callers serialize it with grow;
   allocations may run meanwhile. */
size_t o2n_slab_trim(O2nSlab *s, size_t step);
/* NULL when out of memory or align > O2N_SLAB_PAGE. align 0 means 16. */
void *o2n_slab_alloc(O2nSlab *s, size_t align, size_t size);
void o2n_slab_free(O2nSlab *s, void *p);
/* The three below read the slab's pages under its lock, so a trim that runs
   on another thread cannot make a live block look foreign: owns/size stay
   true for every block the arena handed out, and a free never falls off the
   slab onto the caller's heap. */
/* Usable size of a block from o2n_slab_alloc (0 if p is not one). */
size_t o2n_slab_size(O2nSlab *s, const void *p);
bool o2n_slab_owns(const O2nSlab *s, const void *p);
