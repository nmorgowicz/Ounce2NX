#include "o2n/slab.h"

#define KIND_FREE 0u
#define KIND_LARGE 0x80u
#define KIND_LARGE_TAIL 0x81u

static unsigned class_of(size_t size)
{
    unsigned c = 0;
    size_t s = (size_t)1 << O2N_SLAB_MIN_SHIFT;
    while (s < size) {
        s <<= 1;
        c++;
    }
    return c;
}

static size_t class_size(unsigned c)
{
    return (size_t)1 << (O2N_SLAB_MIN_SHIFT + c);
}

bool o2n_slab_init(O2nSlab *s, void *base, size_t size)
{
    uint8_t *p = (uint8_t *)s;
    for (size_t i = 0; i < sizeof(*s); i++) {
        p[i] = 0;
    }
    if (((uintptr_t)base & (O2N_SLAB_PAGE - 1)) != 0) {
        return false;
    }
    size_t pages = size >> O2N_SLAB_PAGE_SHIFT;
    if (pages == 0) {
        return false;
    }
    if (pages > O2N_SLAB_MAX_PAGES) {
        pages = O2N_SLAB_MAX_PAGES;
    }
    s->base = base;
    s->pages = (uint32_t)pages;
    return true;
}

bool o2n_slab_grow(O2nSlab *s, size_t size)
{
    size_t pages = size >> O2N_SLAB_PAGE_SHIFT;
    if (!s->base || pages > O2N_SLAB_MAX_PAGES || pages < s->pages) {
        return false;
    }
    o2n_spin_lock(&s->lock);
    s->pages = (uint32_t)pages;
    o2n_spin_unlock(&s->lock);
    return true;
}

size_t o2n_slab_trim(O2nSlab *s, size_t step)
{
    if (!s->base) {
        return 0;
    }
    size_t sp = step >> O2N_SLAB_PAGE_SHIFT;
    sp = sp ? sp : 1;
    o2n_spin_lock(&s->lock);
    uint32_t used = s->pages;
    while (used > 0 && s->kind[used - 1] == KIND_FREE) {
        used--;
    }
    /* Never trim below the highest page a block occupies: a live block that
       survived the trim keeps its memory mapped, so its owns test stays true
       and its free stays on the slab instead of falling to the caller's heap.
       used_pages counts every page under a block (small pages and large
       runs), so the last one in use is at pages - used_pages. */
    uint32_t floor = s->pages - s->used_pages;
    if (used < floor) {
        used = floor;
    }
    size_t keep = (used + sp - 1) / sp * sp;
    if (keep < s->pages) {
        s->pages = (uint32_t)keep;
    }
    size_t out = (size_t)s->pages << O2N_SLAB_PAGE_SHIFT;
    o2n_spin_unlock(&s->lock);
    return out;
}

bool o2n_slab_owns(const O2nSlab *s, const void *p)
{
    const uint8_t *b = (const uint8_t *)p;
    o2n_spin_lock((O2nSpin *)&s->lock);
    bool own = s->base && b >= s->base && b < s->base + ((size_t)s->pages << O2N_SLAB_PAGE_SHIFT);
    o2n_spin_unlock((O2nSpin *)&s->lock);
    return own;
}

/* First run of n free pages; -1 if none. Lock held. */
static long find_run(O2nSlab *s, uint32_t n)
{
    uint32_t start = 0, len = 0;
    for (uint32_t i = 0; i < s->pages; i++) {
        if (s->kind[i] == KIND_FREE) {
            if (len == 0) {
                start = i;
            }
            if (++len == n) {
                return (long)start;
            }
        } else {
            len = 0;
        }
    }
    return -1;
}

static void account(O2nSlab *s, long delta)
{
    s->in_use = (uint64_t)((long)s->in_use + delta);
    if (s->in_use > s->peak) {
        s->peak = s->in_use;
    }
}

void *o2n_slab_alloc(O2nSlab *s, size_t align, size_t size)
{
    if (align == 0) {
        align = 16;
    }
    if (size == 0) {
        size = 1;
    }
    if (align > O2N_SLAB_PAGE || (align & (align - 1)) != 0 || !s->base) {
        s->fails++;
        return NULL;
    }
    size_t need = size > align ? size : align;
    void *out = NULL;
    o2n_spin_lock(&s->lock);
    if (need <= O2N_SLAB_PAGE / 2) {
        unsigned c = class_of(need);
        if (!s->free_list[c]) {
            long pg = find_run(s, 1);
            if (pg >= 0) {
                s->kind[pg] = (uint8_t)(1 + c);
                s->used_pages++;
                uint8_t *page = s->base + ((size_t)pg << O2N_SLAB_PAGE_SHIFT);
                size_t bs = class_size(c);
                /* Thread the page's blocks onto the free list, lowest first. */
                for (size_t off = O2N_SLAB_PAGE; off >= bs; off -= bs) {
                    void **blk = (void **)(page + off - bs);
                    *blk = s->free_list[c];
                    s->free_list[c] = blk;
                }
            }
        }
        if (s->free_list[c]) {
            void **blk = (void **)s->free_list[c];
            s->free_list[c] = *blk;
            out = blk;
            account(s, (long)class_size(c));
        }
    } else {
        uint32_t n = (uint32_t)((need + O2N_SLAB_PAGE - 1) >> O2N_SLAB_PAGE_SHIFT);
        long pg = find_run(s, n);
        if (pg >= 0) {
            s->kind[pg] = KIND_LARGE;
            s->run[pg] = n;
            for (uint32_t i = 1; i < n; i++) {
                s->kind[pg + i] = KIND_LARGE_TAIL;
            }
            s->used_pages += n;
            out = s->base + ((size_t)pg << O2N_SLAB_PAGE_SHIFT);
            account(s, (long)((size_t)n << O2N_SLAB_PAGE_SHIFT));
        }
    }
    if (!out) {
        s->fails++;
    }
    o2n_spin_unlock(&s->lock);
    return out;
}

size_t o2n_slab_size(O2nSlab *s, const void *p)
{
    if (!o2n_slab_owns(s, p)) {
        return 0;
    }
    size_t off = (size_t)((const uint8_t *)p - s->base);
    uint32_t pg = (uint32_t)(off >> O2N_SLAB_PAGE_SHIFT);
    o2n_spin_lock(&s->lock);
    uint8_t k = s->kind[pg];
    size_t out = 0;
    if (k >= 1 && k <= O2N_SLAB_CLASSES) {
        size_t bs = class_size(k - 1u);
        out = (off & (bs - 1)) == 0 ? bs : 0;
    } else if (k == KIND_LARGE && (off & (O2N_SLAB_PAGE - 1)) == 0) {
        out = (size_t)s->run[pg] << O2N_SLAB_PAGE_SHIFT;
    }
    o2n_spin_unlock(&s->lock);
    return out;
}

void o2n_slab_free(O2nSlab *s, void *p)
{
    if (!p || !o2n_slab_owns(s, p)) {
        return;
    }
    size_t off = (size_t)((uint8_t *)p - s->base);
    uint32_t pg = (uint32_t)(off >> O2N_SLAB_PAGE_SHIFT);
    o2n_spin_lock(&s->lock);
    uint8_t k = s->kind[pg];
    if (k >= 1 && k <= O2N_SLAB_CLASSES) {
        unsigned c = k - 1u;
        /* Small-block pages are not returned to the free page pool: blocks
           of one class are reused by that class. */
        void **blk = (void **)p;
        *blk = s->free_list[c];
        s->free_list[c] = blk;
        account(s, -(long)class_size(c));
    } else if (k == KIND_LARGE && (off & (O2N_SLAB_PAGE - 1)) == 0) {
        uint32_t n = s->run[pg];
        for (uint32_t i = 0; i < n; i++) {
            s->kind[pg + i] = KIND_FREE;
        }
        s->run[pg] = 0;
        s->used_pages -= n;
        account(s, -(long)((size_t)n << O2N_SLAB_PAGE_SHIFT));
    }
    o2n_spin_unlock(&s->lock);
}
