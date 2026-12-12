/* The compressed give-back's chunk states and store. See o2n/owncmp.h.
   Portable; no libc on the restore path (the exception entry calls it).
   o2n_cmp_save runs on one thread at a time (a reclaim pass holds
   g_busy); the restore path runs on game threads, against it, on atomics. */

#include "o2n/owncmp.h"

#ifdef __SWITCH__
#include <switch.h>
#endif

#include <stdlib.h>

#include "lz4.h"
#include "o2n/codec.h"
#include "o2n/util.h"

O2nOwnCmp g_o2n_owncmp;

/* Clock ticks, and nanoseconds of them (0 off the console: the host tests
   do not time). */
#ifdef __SWITCH__
static uint64_t cmp_clock(void)
{
    return armGetSystemTick();
}
static uint64_t cmp_ns(uint64_t ticks)
{
    return armTicksToNs(ticks);
}
#else
static uint64_t cmp_clock(void)
{
    return 0;
}
static uint64_t cmp_ns(uint64_t ticks)
{
    (void)ticks;
    return 0;
}
#endif

/* --- the in-RAM backend --------------------------------------------------- */

static size_t ram_save(void *ctx, const void *src, size_t n, void *scratch, size_t cap,
                       void **stored)
{
    (void)ctx;
    int got = LZ4_compress_fast((const char *)src, (char *)scratch, (int)n, (int)cap, 1);
    if (got <= 0 || (size_t)got > cap) {
        return 0;
    }
    void *p = malloc((size_t)got);
    if (!p) {
        return 0;
    }
    o2n_memcpy(p, scratch, (size_t)got);
    *stored = p;
    return (size_t)got;
}

static bool ram_load(void *ctx, const void *stored, size_t n, void *dst, size_t dstn)
{
    (void)ctx;
    return o2n_lz4_decompress(stored, n, dst, dstn) == (long)dstn;
}

static void ram_drop(void *ctx, void *stored, size_t n)
{
    (void)ctx;
    (void)n;
    free(stored);
}

static const O2nOwnBackend k_ram = {NULL, ram_save, ram_load, ram_drop};

const O2nOwnBackend *o2n_cmp_backend_ram(void)
{
    return &k_ram;
}

/* --- chunk states --------------------------------------------------------- */

/* The chunk index of addr, or UINT64_MAX outside the covered range. */
static uint64_t idx_of(const O2nOwnCmp *c, uint64_t addr)
{
    if (!o2n_cmp_ready(c) || addr < c->base || addr - c->base >= c->size) {
        return UINT64_MAX;
    }
    return (addr - c->base) >> O2N_GB_SHIFT;
}

/* Chunk index [*first, *end) of the whole chunks inside [addr, addr + size)
   within the covered range; false if there are none (a chunk covered in
   part stays: the rest of it is restored later). */
static bool inner(const O2nOwnCmp *c, uint64_t addr, uint64_t size, uint64_t *first,
                  uint64_t *end)
{
    if (!o2n_cmp_ready(c) || !size || addr + size < addr) {
        return false;
    }
    uint64_t lo = addr < c->base ? c->base : addr;
    uint64_t hi = addr + size > c->base + c->size ? c->base + c->size : addr + size;
    lo = (lo + O2N_GB_CHUNK - 1) & ~(O2N_GB_CHUNK - 1);
    hi &= ~(O2N_GB_CHUNK - 1);
    if (hi <= lo) {
        return false;
    }
    *first = (lo - c->base) >> O2N_GB_SHIFT;
    *end = (hi - c->base) >> O2N_GB_SHIFT;
    return true;
}

static bool bit(const O2nOwnCmp *c, uint64_t idx)
{
    return (__atomic_load_n(&c->bits[idx / 64], __ATOMIC_ACQUIRE) >> (idx % 64)) & 1;
}

bool o2n_cmp_is_compressed(const O2nOwnCmp *c, uint64_t addr)
{
    uint64_t idx = idx_of(c, addr);
    return idx != UINT64_MAX && bit(c, idx);
}

bool o2n_cmp_cold(const O2nOwnCmp *c, uint64_t addr)
{
    uint64_t idx = idx_of(c, addr);
    return idx != UINT64_MAX &&
           __atomic_load_n(&c->ages[idx], __ATOMIC_RELAXED) >= O2N_CMP_COLD_PASSES;
}

void o2n_cmp_age_pass(O2nOwnCmp *c)
{
    if (!o2n_cmp_ready(c)) {
        return;
    }
    uint64_t n = c->size >> O2N_GB_SHIFT;
    for (uint64_t i = 0; i < n; i++) {
        uint8_t age = __atomic_load_n(&c->ages[i], __ATOMIC_RELAXED);
        if (age < 255) {
            (void)__atomic_compare_exchange_n(&c->ages[i], &age, age + 1, false,
                                               __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        }
    }
}

uint64_t o2n_cmp_hash(const void *p)
{
    const uint64_t *w = (const uint64_t *)p;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < O2N_GB_CHUNK / 8; i++) {
        h ^= w[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

bool o2n_cmp_stable(O2nOwnCmp *c, uint64_t addr, uint64_t hash, uint64_t now)
{
    uint64_t idx = idx_of(c, addr);
    if (idx == UINT64_MAX) {
        return false;
    }
    /* The reclaim pass records, o2n_cmp_touch (game threads) resets; all
       atomics. now 0 is never (the host tests pass ticks of their own). */
    uint64_t at = __atomic_load_n(&c->hash_at[idx], __ATOMIC_RELAXED);
    if (now && at && __atomic_load_n(&c->hashes[idx], __ATOMIC_RELAXED) == hash) {
        return now >= at && now - at >= O2N_CMP_STABLE_NS;
    }
    __atomic_store_n(&c->hashes[idx], hash, __ATOMIC_RELAXED);
    __atomic_store_n(&c->hash_at[idx], now, __ATOMIC_RELAXED);
    return false;
}

void o2n_cmp_touch(O2nOwnCmp *c, uint64_t addr, uint64_t size)
{
    uint64_t first, end;
    if (!inner(c, addr, size, &first, &end)) {
        return;
    }
    for (uint64_t i = first; i < end; i++) {
        __atomic_store_n(&c->ages[i], 0, __ATOMIC_RELAXED);
        __atomic_store_n(&c->hashes[i], 0, __ATOMIC_RELAXED);
        __atomic_store_n(&c->hash_at[i], 0, __ATOMIC_RELAXED);
    }
}

/* --- the store ------------------------------------------------------------ */

/* The slot of addr (linear probing from the hash), or of the first empty or
   tombstone slot met when there is none. *found says which; *fresh says the
   slot was empty (not a tombstone). A tombstone does not end the probe: a
   live entry behind one (its key deleted from an earlier slot) must still be
   found, so the probe continues to the first empty slot or the end. */
static uint32_t slot(const O2nOwnCmp *c, uint64_t addr, bool *found, bool *fresh)
{
    /* fresh may be NULL: the callers that only look an entry up pass none. */

    uint64_t h = (addr >> O2N_GB_SHIFT) * 0x9e3779b97f4a7c15ull;
    uint32_t i = (uint32_t)(h >> 32) & (c->cap - 1);
    uint32_t tomb = c->cap; /* the first tombstone met, for insertion */
    *found = false;
    if (fresh) {
        *fresh = false;
    }
    for (uint32_t k = 0; k < c->cap; k++) {
        uint64_t a = __atomic_load_n(&c->e[i].addr, __ATOMIC_ACQUIRE);
        if (a == addr) {
            *found = true;
            return i;
        }
        if (a == 0) {
            if (fresh) {
                *fresh = true;
            }
            return i;
        }
        if (a == 1 && tomb == c->cap) {
            tomb = i;
        }
        i = (i + 1) & (c->cap - 1);
    }
    return tomb;
}

/* Empties the slot (the caller has dropped its bytes from the backend if it
   wants them gone for good). */
static void entry_remove(O2nOwnCmp *c, uint32_t i)
{
    O2nOwnEntry *e = &c->e[i];
    __atomic_fetch_sub(&c->store_bytes, e->bytes, __ATOMIC_RELAXED);
    __atomic_store_n(&e->addr, 1, __ATOMIC_RELEASE);
    __atomic_fetch_sub(&c->live, 1, __ATOMIC_RELAXED);
}

bool o2n_cmp_init(O2nOwnCmp *c, uint64_t base, uint64_t size, uint64_t *bits, uint8_t *ages,
                  uint64_t *hashes, uint64_t *hash_at, const O2nOwnBackend *backend,
                  uint32_t cap, uint64_t budget)
{
    if (!size || (size | base) & (O2N_GB_CHUNK - 1) || !bits || !ages || !hashes || !hash_at ||
        !backend || !backend->save || !backend->load || !backend->drop || !cap ||
        cap > O2N_CMP_ENTRIES_MAX || (cap & (cap - 1)) || !budget) {
        return false;
    }
    __atomic_store_n(&c->ready, 0, __ATOMIC_RELAXED);
    c->pad = 0;
    c->bits = bits;
    c->base = base;
    c->size = size;
    c->ages = ages;
    c->hashes = hashes;
    c->hash_at = hash_at;
    c->restore_pad = 0;
    c->wstack = 0;
    c->keptsp = 0;
    c->restore_busy = 0;
    c->window_pad = 0;
    c->backend = *backend;
    O2nOwnEntry *e = calloc(cap, sizeof(O2nOwnEntry));
    if (!e) {
        return false;
    }
    c->e = e;
    c->cap = cap;
    c->budget = budget;
    c->live = 0;
    c->used = 0;
    __atomic_store_n(&c->store_bytes, 0, __ATOMIC_RELAXED);
    c->given = 0;
    c->out = 0;
    c->too_big = 0;
    c->restores_fault = 0;
    c->restores_map = 0;
    c->restore_failed = 0;
    c->dropped_game = 0;
    c->trimmed = 0;
    c->compress_ns = 0;
    c->restore_ns = 0;
    c->restore_no_entry = 0;
    c->restore_not_saved = 0;
    __atomic_store_n(&c->ready, 1, __ATOMIC_RELEASE);
    return true;
}

uint64_t o2n_cmp_store_bytes(const O2nOwnCmp *c)
{
    return __atomic_load_n(&c->store_bytes, __ATOMIC_RELAXED);
}

uint32_t o2n_cmp_save(O2nOwnCmp *c, uint64_t addr, const void *src, size_t n)
{
    static uint8_t scratch[O2N_CMP_MAX_STORE];
    uint64_t idx = idx_of(c, addr);
    uint32_t used = __atomic_load_n(&c->used, __ATOMIC_RELAXED);
    uint32_t live = __atomic_load_n(&c->live, __ATOMIC_RELAXED);
    if (idx == UINT64_MAX || n != O2N_GB_CHUNK || addr & (O2N_GB_CHUNK - 1) || bit(c, idx) ||
        !(used < c->cap || live < used) || /* no slot is free */
        o2n_cmp_store_bytes(c) + sizeof(O2nOwnEntry) >= c->budget) {
        return 0;
    }
    uint64_t t0 = cmp_clock();
    void *stored = NULL;
    size_t bytes = c->backend.save(c->backend.ctx, src, n, scratch, O2N_CMP_MAX_STORE, &stored);
    __atomic_add_fetch(&c->compress_ns, cmp_ns(cmp_clock() - t0), __ATOMIC_RELAXED);
    if (!bytes || !stored) {
        __atomic_add_fetch(&c->too_big, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if (o2n_cmp_store_bytes(c) + sizeof(O2nOwnEntry) + bytes > c->budget) {
        c->backend.drop(c->backend.ctx, stored, bytes);
        return 0; /* the budget said no, not the compressor */
    }
    bool found, fresh;
    uint32_t i = slot(c, addr, &found, &fresh);
    if (found || i == c->cap) {
        c->backend.drop(c->backend.ctx, stored, bytes);
        return 0;
    }
    O2nOwnEntry *e = &c->e[i];
    e->stored = stored;
    e->bytes = (uint32_t)bytes;
    e->state = O2N_CMP_SAVED;
    __atomic_store_n(&e->addr, addr, __ATOMIC_RELEASE);
    __atomic_fetch_add(&c->live, 1, __ATOMIC_RELAXED);
    if (fresh) {
        __atomic_fetch_add(&c->used, 1, __ATOMIC_RELAXED);
    }
    __atomic_fetch_add(&c->store_bytes, bytes, __ATOMIC_RELAXED);
    return (uint32_t)bytes;
}

bool o2n_cmp_given(O2nOwnCmp *c, uint64_t addr)
{
    uint64_t idx = idx_of(c, addr);
    if (idx == UINT64_MAX) {
        return false;
    }
    uint64_t mask = 1ull << (idx % 64);
    if (__atomic_fetch_or(&c->bits[idx / 64], mask, __ATOMIC_ACQ_REL) & mask) {
        return false;
    }
    __atomic_add_fetch(&c->given, O2N_GB_CHUNK, __ATOMIC_RELAXED);
    __atomic_add_fetch(&c->out, O2N_GB_CHUNK, __ATOMIC_RELAXED);
    c->ages[idx] = 0;
    __atomic_store_n(&c->hashes[idx], 0, __ATOMIC_RELAXED);
    __atomic_store_n(&c->hash_at[idx], 0, __ATOMIC_RELAXED);
    return true;
}

/* The chunk at addr could not be unmapped after o2n_cmp_save stored it (or
   its mark must go for another reason): drops the store entry and the
   compressed mark, and takes its bytes back off the given total. */
void o2n_cmp_retract(O2nOwnCmp *c, uint64_t addr)
{
    if (!o2n_cmp_ready(c)) {
        return;
    }
    bool found;
    uint32_t i = slot(c, addr, &found, NULL);
    if (found) {
        O2nOwnEntry *e = &c->e[i];
        c->backend.drop(c->backend.ctx, e->stored, e->bytes);
        entry_remove(c, i);
    }
    uint64_t idx = (addr - c->base) >> O2N_GB_SHIFT;
    uint64_t mask = 1ull << (idx % 64);
    if (__atomic_fetch_and(&c->bits[idx / 64], ~mask, __ATOMIC_ACQ_REL) & mask) {
        __atomic_sub_fetch(&c->out, O2N_GB_CHUNK, __ATOMIC_RELAXED);
    }
}

uint32_t o2n_cmp_restore(O2nOwnCmp *c, uint64_t addr, void *dst, bool fault)
{
    uint64_t idx = idx_of(c, addr);
    if (idx == UINT64_MAX) {
        return 1;
    }
    uint64_t mask = 1ull << (idx % 64);
    if (!(__atomic_load_n(&c->bits[idx / 64], __ATOMIC_ACQUIRE) & mask)) {
        return 1; /* not compressed (any more): another path restored it */
    }
    uint64_t t0 = cmp_clock();
    bool found;
    uint32_t i = slot(c, addr, &found, NULL);
    bool ok = false;
    if (!found) {
        __atomic_add_fetch(&c->restore_no_entry, 1, __ATOMIC_RELAXED);
    } else {
        O2nOwnEntry *e = &c->e[i];
        uint32_t st = __atomic_load_n(&e->state, __ATOMIC_ACQUIRE);
        if (st == O2N_CMP_SAVED) {
            ok = c->backend.load(c->backend.ctx, e->stored, e->bytes, dst, O2N_GB_CHUNK);
            if (ok) {
                __atomic_store_n(&e->state, O2N_CMP_RESTORED, __ATOMIC_RELEASE);
            }
        } else {
            __atomic_add_fetch(&c->restore_not_saved, 1, __ATOMIC_RELAXED);
        }
    }
    __atomic_add_fetch(&c->restore_ns, cmp_ns(cmp_clock() - t0), __ATOMIC_RELAXED);
    if (!ok) {
        /* Keep the only stored copy and its mark for a later retry. The
           caller must keep the destination inaccessible on failure. */
        __atomic_add_fetch(&c->restore_failed, 1, __ATOMIC_RELAXED);
        return 2;
    }
    __atomic_fetch_and(&c->bits[idx / 64], ~mask, __ATOMIC_RELEASE);
    __atomic_add_fetch(fault ? &c->restores_fault : &c->restores_map, 1, __ATOMIC_RELAXED);
    __atomic_sub_fetch(&c->out, O2N_GB_CHUNK, __ATOMIC_RELAXED);
    c->ages[idx] = 0;
    __atomic_store_n(&c->hashes[idx], 0, __ATOMIC_RELAXED);
    __atomic_store_n(&c->hash_at[idx], 0, __ATOMIC_RELAXED);
    return 0;
}


uint64_t o2n_cmp_first_compressed(const O2nOwnCmp *c, uint64_t addr, uint64_t size)
{
    uint64_t first, end;
    if (!inner(c, addr, size, &first, &end)) {
        return UINT64_MAX;
    }
    for (uint64_t i = first; i < end; i++) {
        if (bit(c, i)) {
            return i;
        }
    }
    return UINT64_MAX;
}

void o2n_cmp_forget(O2nOwnCmp *c, uint64_t addr, uint64_t size)
{
    uint64_t first, end;
    if (!inner(c, addr, size, &first, &end)) {
        return;
    }
    for (uint64_t i = first; i < end; i++) {
        uint64_t mask = 1ull << (i % 64);
        if (__atomic_fetch_and(&c->bits[i / 64], ~mask, __ATOMIC_ACQ_REL) & mask) {
            __atomic_add_fetch(&c->dropped_game, 1, __ATOMIC_RELAXED);
            __atomic_sub_fetch(&c->out, O2N_GB_CHUNK, __ATOMIC_RELAXED);
            bool found;
            uint32_t s = slot(c, c->base + (i << O2N_GB_SHIFT), &found, NULL);
            if (found) {
                /* Retire the entry: its bytes are kept (a guest thread has
                   no reent, so free() here would abort) and o2n_cmp_trim
                   frees them with the game paused. The store still holds
                   them, so the budget accounts for them until then. */
                __atomic_store_n(&c->e[s].state, O2N_CMP_RETIRED, __ATOMIC_RELEASE);
            }
        }
    }
}

void o2n_cmp_trim(O2nOwnCmp *c)
{
    if (!o2n_cmp_ready(c)) {
        return;
    }
    for (uint32_t i = 0; i < c->cap; i++) {
        O2nOwnEntry *e = &c->e[i];
        uint32_t st;
        uint64_t a = __atomic_load_n(&e->addr, __ATOMIC_ACQUIRE);
        if (a && a != 1 &&
            (st = __atomic_load_n(&e->state, __ATOMIC_ACQUIRE)) != O2N_CMP_SAVED) {
            /* Restored or retired: the bytes are no longer needed; free
               them with the game paused (a guest thread never frees). */
            c->backend.drop(c->backend.ctx, e->stored, e->bytes);
            entry_remove(c, i);
            __atomic_add_fetch(&c->trimmed, 1, __ATOMIC_RELAXED);
        }
    }
}
