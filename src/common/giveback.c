/* Memory given back from the game's GPU-only pools. See o2n/giveback.h.
   Portable; no libc. */

#include "o2n/giveback.h"
#include "o2n/mapstat.h"

O2nMapStat g_o2n_mapstat;

size_t o2n_gb_words(uint64_t size)
{
    return (size_t)(((size >> O2N_GB_SHIFT) + 63) / 64);
}

bool o2n_gb_init(O2nGiveback *g, uint64_t base, uint64_t size, uint64_t *bits)
{
    if (!g || !bits || !size || ((base | size) & (O2N_GB_CHUNK - 1)) || base + size < base) {
        return false;
    }
    g->base = base;
    g->size = size;
    g->bits = bits;
    g->out = g->peak = g->given = g->taken = g->faults = g->reclaimed = 0;
    g->dropped = NULL;
    g->drop_bytes = 0;
    return true;
}

static bool bit(const O2nGiveback *g, uint64_t idx)
{
    return (__atomic_load_n(&g->bits[idx / 64], __ATOMIC_ACQUIRE) >> (idx % 64)) & 1;
}

static void set_bits(O2nGiveback *g, uint64_t first, uint64_t n)
{
    for (uint64_t i = first; i < first + n; i++) {
        __atomic_fetch_or(&g->bits[i / 64], 1ull << (i % 64), __ATOMIC_ACQ_REL);
    }
    uint64_t now = __atomic_add_fetch(&g->out, n << O2N_GB_SHIFT, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g->given, n << O2N_GB_SHIFT, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&g->peak, __ATOMIC_RELAXED);
    while (now > peak && !__atomic_compare_exchange_n(&g->peak, &peak, now, true,
                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

/* Clears the set bits of [first, first + n); returns the bytes they cover. */
static uint64_t clear_bits(O2nGiveback *g, uint64_t first, uint64_t n)
{
    uint64_t was = 0;
    for (uint64_t i = first; i < first + n; i++) {
        uint64_t m = 1ull << (i % 64);
        was += (__atomic_fetch_and(&g->bits[i / 64], ~m, __ATOMIC_ACQ_REL) & m) != 0;
    }
    uint64_t bytes = was << O2N_GB_SHIFT;
    uint64_t cur = __atomic_load_n(&g->out, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(&g->out, &cur, cur > bytes ? cur - bytes : 0, true,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    return bytes;
}

/* Sets or clears the dropped notes of [first, first + n). */
static void note_drops(O2nGiveback *g, uint64_t first, uint64_t n, bool on)
{
    if (!g->dropped) {
        return;
    }
    for (uint64_t i = first; i < first + n; i++) {
        uint64_t m = 1ull << (i % 64);
        if (on) {
            __atomic_fetch_or(&g->dropped[i / 64], m, __ATOMIC_ACQ_REL);
        } else {
            __atomic_fetch_and(&g->dropped[i / 64], ~m, __ATOMIC_ACQ_REL);
        }
    }
}

/* Chunk indexes [*first, *end) of the whole chunks inside [addr, addr + size)
   (inner) or of every chunk it touches (outer), within the covered range.
   False if none. */
static bool span(const O2nGiveback *g, uint64_t addr, uint64_t size, bool outer, uint64_t *first,
                 uint64_t *end)
{
    if (!g || !g->bits || !size) {
        return false;
    }
    uint64_t hi = addr + size < addr ? UINT64_MAX : addr + size;
    uint64_t gend = g->base + g->size;
    uint64_t lo = addr > g->base ? addr : g->base;
    hi = hi < gend ? hi : gend;
    if (lo >= hi) {
        return false;
    }
    uint64_t a, b;
    if (outer) {
        a = (lo - g->base) >> O2N_GB_SHIFT;
        b = (hi - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT;
    } else {
        a = (lo - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT;
        b = (hi - g->base) >> O2N_GB_SHIFT;
    }
    if (a >= b) {
        return false;
    }
    *first = a;
    *end = b;
    return true;
}

bool o2n_gb_is_out(const O2nGiveback *g, uint64_t addr)
{
    uint64_t a, b;
    return span(g, addr, 1, true, &a, &b) && bit(g, a);
}

uint64_t o2n_gb_out(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += bit(g, i);
    }
    return n << O2N_GB_SHIFT;
}

uint64_t o2n_gb_give(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b, given = 0;
    if (!ops || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        bool take = false;
        if (i < b && !bit(g, i)) {
            const void *p = (const void *)(uintptr_t)(g->base + (i << O2N_GB_SHIFT));
            take = ops->all_zero(p, (size_t)O2N_GB_CHUNK) == 1;
        }
        if (take) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t at = g->base + (run << O2N_GB_SHIFT);
            if (ops->unmap(at, n << O2N_GB_SHIFT) == 0) {
                set_bits(g, run, n);
                note_drops(g, run, n, false);
                given += n << O2N_GB_SHIFT;
            }
            n = 0;
        }
    }
    return given;
}

uint64_t o2n_gb_drop(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b, dropped = 0;
    if (!ops || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        if (i < b && !bit(g, i)) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t bytes = n << O2N_GB_SHIFT;
            set_bits(g, run, n);
            if (ops->unmap(g->base + (run << O2N_GB_SHIFT), bytes) == 0) {
                note_drops(g, run, n, true);
                dropped += bytes;
                o2n_mapstat_add(&g_o2n_mapstat.gb_dropped_runs, 1);
                o2n_mapstat_add(&g_o2n_mapstat.gb_dropped_bytes, bytes);
            } else {
                clear_bits(g, run, n);
                __atomic_sub_fetch(&g->given, bytes, __ATOMIC_RELAXED);
            }
            n = 0;
        }
    }
    __atomic_add_fetch(&g->drop_bytes, dropped, __ATOMIC_RELAXED);
    return dropped;
}

uint64_t o2n_gb_drop_check(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!g || !g->dropped || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += bit(g, i) && ((__atomic_load_n(&g->dropped[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1);
    }
    return n << O2N_GB_SHIFT;
}

uint32_t o2n_gb_back(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b;
    if (!ops || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        if (i < b && bit(g, i)) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t bytes = n << O2N_GB_SHIFT;
            uint32_t rc = ops->map(g->base + (run << O2N_GB_SHIFT), bytes);
            if (rc) {
                return rc;
            }
            o2n_mapstat_add(&g_o2n_mapstat.gb_mapped_runs, 1);
            o2n_mapstat_add(&g_o2n_mapstat.gb_mapped_bytes, bytes);
            __atomic_add_fetch(&g->taken, clear_bits(g, run, n), __ATOMIC_RELAXED);
            n = 0;
        }
    }
    return 0;
}

uint64_t o2n_gb_mark_out(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!span(g, addr, size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != size) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i)) {
            return 0; /* given back already: the caller would hold it twice */
        }
    }
    set_bits(g, a, b - a);
    note_drops(g, a, b - a, false);
    __atomic_add_fetch(&g->given, size, __ATOMIC_RELAXED);
    uint64_t out = __atomic_add_fetch(&g->out, size, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&g->peak, __ATOMIC_RELAXED);
    while (out > peak &&
           !__atomic_compare_exchange_n(&g->peak, &peak, out, true, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
    }
    return size;
}

O2nReclaimResult o2n_gb_reclaim(O2nGiveback *g, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops)
{
    uint64_t a, b;
    if (!ops || !size || ((addr | size) & (O2N_GB_CHUNK - 1)) || addr + size < addr ||
        !span(g, addr, size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != size) {
        return O2N_RECLAIM_BUSY;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i)) {
            return O2N_RECLAIM_BUSY;
        }
    }
    if (!ops->plain(addr, size) || ops->protect(addr, size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    if (ops->all_zero((const void *)(uintptr_t)addr, (size_t)size) != 1) {
        ops->protect(addr, size, true);
        return O2N_RECLAIM_NOT_ZERO;
    }
    set_bits(g, a, b - a);
    if (ops->unmap(addr, size)) {
        clear_bits(g, a, b - a);
        __atomic_sub_fetch(&g->given, size, __ATOMIC_RELAXED);
        ops->protect(addr, size, true);
        return O2N_RECLAIM_FAILED;
    }
    note_drops(g, a, b - a, false);
    __atomic_add_fetch(&g->reclaimed, size, __ATOMIC_RELAXED);
    return O2N_RECLAIM_DONE;
}

uint64_t o2n_gb_forget(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    note_drops(g, a, b - a, false);
    return clear_bits(g, a, b - a);
}

/* Sets or clears the bits of map for the whole chunks of [addr, addr + size). */
static void map_bits(uint64_t *map, const O2nGiveback *g, uint64_t addr, uint64_t size, bool on)
{
    uint64_t a, b;
    if (!map || !span(g, addr, size, false, &a, &b)) {
        return;
    }
    for (uint64_t i = a; i < b; i++) {
        uint64_t m = 1ull << (i % 64);
        if (on) {
            __atomic_fetch_or(&map[i / 64], m, __ATOMIC_ACQ_REL);
        } else {
            __atomic_fetch_and(&map[i / 64], ~m, __ATOMIC_ACQ_REL);
        }
    }
}

static bool map_bit(const uint64_t *map, uint64_t i)
{
    return map && ((__atomic_load_n(&map[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1);
}

static void keep_bits(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size, bool on)
{
    map_bits(k->bits, g, addr, size, on);
}

uint64_t o2n_gb_keep_made_over(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                               uint64_t *lost)
{
    uint64_t a, b, kept = 0, gone = 0;
    if (lost) {
        *lost = 0;
    }
    if (!k || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        bool noted = map_bit(k->bits, i), was_lost = map_bit(k->lost, i);
        kept += noted;
        gone += was_lost && bit(g, i);
        if ((noted || was_lost) && k->reused && !map_bit(k->reused, i)) {
            __atomic_fetch_or(&k->reused[i / 64], 1ull << (i % 64), __ATOMIC_ACQ_REL);
        }
    }
    if (lost) {
        *lost = gone << O2N_GB_SHIFT;
    }
    return kept << O2N_GB_SHIFT;
}

bool o2n_gb_kept_reused(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!k || !k->reused || !span(g, addr, size, true, &a, &b)) {
        return false;
    }
    for (uint64_t i = a; i < b; i++) {
        if (map_bit(k->reused, i)) {
            return true;
        }
    }
    return false;
}

bool o2n_gb_is_lost(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr)
{
    uint64_t a, b;
    return k && k->lost && span(g, addr, 1, true, &a, &b) && map_bit(k->lost, a);
}

void o2n_gb_keep_forget(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    if (!k) {
        return;
    }
    map_bits(k->reused, g, addr, size, false);
    map_bits(k->lost, g, addr, size, false);
}

uint64_t o2n_gb_kept_check(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr,
                           uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!k || !k->bits || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += (__atomic_load_n(&k->bits[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1;
    }
    return n << O2N_GB_SHIFT;
}

void o2n_gb_keep_remove(O2nGbKeep *k, const O2nGiveback *g, uint32_t i)
{
    if (!k || i >= k->n) {
        return;
    }
    keep_bits(k, g, k->e[i].addr, k->e[i].size, false);
    k->bytes -= k->e[i].size;
    for (uint32_t j = i + 1; j < k->n; j++) {
        k->e[j - 1] = k->e[j];
    }
    k->n--;
}

uint64_t o2n_gb_keep(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, kept = 0;
    if (!k || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t lo = g->base + (a << O2N_GB_SHIFT), hi = g->base + (b << O2N_GB_SHIFT);
    for (uint32_t i = 0; i < k->n;) {
        const O2nGbKept *e = &k->e[i];
        if (e->addr < hi && lo < e->addr + e->size) {
            o2n_gb_keep_remove(k, g, i);
        } else {
            i++;
        }
    }
    const uint64_t most = O2N_GB_KEEP_RUN >> O2N_GB_SHIFT;
    for (uint64_t i = a; i < b;) {
        if (bit(g, i)) {
            i++;
            continue;
        }
        uint64_t j = i;
        while (j < b && j - i < most && !bit(g, j)) {
            j++;
        }
        if (k->n == O2N_GB_KEEP_MAX) {
            k->pushed += k->e[0].size;
            o2n_gb_keep_remove(k, g, 0);
        }
        uint64_t at = g->base + (i << O2N_GB_SHIFT), bytes = (j - i) << O2N_GB_SHIFT;
        k->e[k->n++] = (O2nGbKept){at, bytes};
        keep_bits(k, g, at, bytes, true);
        k->bytes += bytes;
        kept += bytes;
        i = j;
    }
    return kept;
}

O2nReclaimResult o2n_gb_reclaim_kept(O2nGbKeep *k, O2nGiveback *g, const O2nGbKept *e,
                                     const O2nReclaimOps *ops)
{
    uint64_t a, b;
    if (!ops || !e || !e->size || ((e->addr | e->size) & (O2N_GB_CHUNK - 1)) ||
        !span(g, e->addr, e->size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != e->size) {
        return O2N_RECLAIM_BUSY;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i)) {
            return O2N_RECLAIM_BUSY;
        }
    }
    if (!ops->plain(e->addr, e->size) || ops->protect(e->addr, e->size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    int zero = ops->all_zero((const void *)(uintptr_t)e->addr, (size_t)e->size);
    if (zero <= 0) {
        /* Not all zero: on the console a finalized pool's memory keeps its
           bytes, and a pool made over them later may be drawn as they are
           (a title's character-creation textures did). Unmapping them would
           lose them, and a copy would only cost the physical memory the
           give-back frees. The game uses the memory again: the caller
           forgets the run (NOT_ZERO). Unreadable: leave it noted (FAILED). */
        ops->protect(e->addr, e->size, true);
        return zero == 0 ? O2N_RECLAIM_NOT_ZERO : O2N_RECLAIM_FAILED;
    }
    set_bits(g, a, b - a);
    if (ops->unmap(e->addr, e->size)) {
        clear_bits(g, a, b - a);
        __atomic_sub_fetch(&g->given, e->size, __ATOMIC_RELAXED);
        ops->protect(e->addr, e->size, true);
        return O2N_RECLAIM_FAILED;
    }
    if (k) {
        map_bits(k->lost, g, e->addr, e->size, true);
    }
    return O2N_RECLAIM_DONE;
}
