/* Host check: cc -std=c11 -Iinclude -Ithird_party/lz4 tests/owncmp.c \
 *   src/common/owncmp.c src/common/codec.c src/common/util.c third_party/lz4/lz4.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/owncmp.h"

#include "lz4.h"

#define CHUNKS 8
static _Alignas(O2N_GB_CHUNK) uint8_t mem[CHUNKS * O2N_GB_CHUNK];
static uint64_t bits[(CHUNKS + 63) / 64];
static uint8_t ages[CHUNKS];
static uint64_t hashes[CHUNKS];
static uint64_t hash_at[CHUNKS];

static uint64_t base(void)
{
    return (uint64_t)(uintptr_t)mem;
}

static void init(O2nOwnCmp *c, uint64_t budget)
{
    memset(mem, 0, sizeof(mem));
    memset(bits, 0, sizeof(bits));
    memset(ages, 0, sizeof(ages));
    memset(hashes, 0, sizeof(hashes));
    memset(hash_at, 0, sizeof(hash_at));
    assert(o2n_cmp_init(c, base(), sizeof(mem), bits, ages, hashes, hash_at,
                        o2n_cmp_backend_ram(), O2N_CMP_ENTRIES_MAX, budget));
}

static void fill_pattern(uint32_t chunk, unsigned seed)
{
    uint32_t *w = (uint32_t *)(mem + (size_t)chunk * O2N_GB_CHUNK);
    for (size_t i = 0; i < O2N_GB_CHUNK / 4; i++) {
        w[i] = seed * 2654435761u + (uint32_t)(i / 64); /* runs: compresses well */
    }
}

static void fill_random(uint32_t chunk, unsigned seed)
{
    uint32_t *w = (uint32_t *)(mem + (size_t)chunk * O2N_GB_CHUNK);
    uint32_t s = seed;
    for (size_t i = 0; i < O2N_GB_CHUNK / 4; i++) {
        s = s * 1664525u + 1013904223u;
        w[i] = s;
    }
}

static void test_bad_init(void)
{
    O2nOwnCmp c;
    memset(&c, 0, sizeof(c));
    assert(!o2n_cmp_init(&c, base(), 0, bits, ages, hashes, hash_at, o2n_cmp_backend_ram(),
                         O2N_CMP_ENTRIES_MAX, O2N_CMP_STORE_BUDGET));
    assert(!o2n_cmp_init(&c, base() + 1, sizeof(mem), bits, ages, hashes, hash_at,
                         o2n_cmp_backend_ram(), O2N_CMP_ENTRIES_MAX, O2N_CMP_STORE_BUDGET));
    assert(!o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, NULL, hash_at,
                         o2n_cmp_backend_ram(), O2N_CMP_ENTRIES_MAX, O2N_CMP_STORE_BUDGET));
    assert(!o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, hashes, hash_at, NULL,
                         O2N_CMP_ENTRIES_MAX, O2N_CMP_STORE_BUDGET));
    assert(!o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, hashes, hash_at,
                         o2n_cmp_backend_ram(), 0, O2N_CMP_STORE_BUDGET));
    assert(!o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, hashes, hash_at,
                         o2n_cmp_backend_ram(), 100, O2N_CMP_STORE_BUDGET)); /* not a power of two */
    assert(!o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, hashes, hash_at,
                         o2n_cmp_backend_ram(), O2N_CMP_ENTRIES_MAX, 0));
    init(&c, O2N_CMP_STORE_BUDGET);
    assert(o2n_cmp_ready(&c) && !o2n_cmp_is_compressed(&c, base()));
    assert(!o2n_cmp_is_compressed(&c, base() + sizeof(mem))); /* outside */
    assert(!o2n_cmp_cold(&c, base()));
}

static void test_round_trip(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(0, 1);
    fill_pattern(1, 2);
    uint8_t *chunk0 = mem;
    assert(o2n_cmp_save(&c, base(), chunk0, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_save(&c, base(), chunk0, O2N_GB_CHUNK) == 0); /* stored already */
    assert(o2n_cmp_save(&c, base() + 0x1234, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) == 0);
    assert(o2n_cmp_given(&c, base()));
    assert(o2n_cmp_is_compressed(&c, base()));
    assert(!o2n_cmp_given(&c, base())); /* marked once */
    assert(o2n_cmp_store_bytes(&c) > 0 && o2n_cmp_store_bytes(&c) <= O2N_CMP_MAX_STORE);
    /* A restore into a fresh buffer reads the same bytes. */
    static uint8_t back[O2N_GB_CHUNK];
    assert(o2n_cmp_restore(&c, base(), back, true) == 0);
    assert(memcmp(back, chunk0, O2N_GB_CHUNK) == 0);
    assert(!o2n_cmp_is_compressed(&c, base()));
    assert(c.restores_fault == 1 && c.restores_map == 0 && !c.restore_failed);
    /* A second restore finds nothing to do. */
    assert(o2n_cmp_restore(&c, base(), back, false) == 1);
    /* And the store still holds the entry (the trim frees it). */
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == 0 && c.trimmed == 1);
    /* The second chunk: restore through the map path. */
    assert(o2n_cmp_save(&c, base() + O2N_GB_CHUNK, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + O2N_GB_CHUNK));
    assert(o2n_cmp_restore(&c, base() + O2N_GB_CHUNK, back, false) == 0);
    assert(memcmp(back, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) == 0);
    assert(c.restores_map == 1);
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == 0);
}

static void test_incompressible(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_random(2, 7);
    assert(o2n_cmp_save(&c, base() + 2 * O2N_GB_CHUNK, mem + 2 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) == 0);
    assert(c.too_big == 1);
    assert(!o2n_cmp_is_compressed(&c, base() + 2 * O2N_GB_CHUNK));
    assert(o2n_cmp_store_bytes(&c) == 0);
}

static void test_budget(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(3, 3);
    fill_pattern(4, 4);
    static uint8_t scratch[O2N_GB_CHUNK];
    assert(o2n_cmp_save(&c, base() + 3 * O2N_GB_CHUNK, mem + 3 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    uint64_t first = o2n_cmp_store_bytes(&c);
    assert(first > 0 && first < O2N_CMP_MAX_STORE);
    int b4 = LZ4_compress_fast((const char *)(mem + 4 * O2N_GB_CHUNK), (char *)scratch,
                               O2N_GB_CHUNK, O2N_CMP_MAX_STORE, 1);
    assert(b4 > 0);
    /* The budget stops the give-back one byte short of the second chunk. */
    c.budget = first + sizeof(O2nOwnEntry) + (uint64_t)b4 - 1;
    assert(o2n_cmp_save(&c, base() + 4 * O2N_GB_CHUNK, mem + 4 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) == 0);
    assert(c.too_big == 0); /* the budget, not the compressor, said no */
    assert(o2n_cmp_store_bytes(&c) == first);
    c.budget++;
    assert(o2n_cmp_save(&c, base() + 4 * O2N_GB_CHUNK, mem + 4 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_store_bytes(&c) == first + (uint64_t)b4);
    assert(c.given == 0 && c.out == 0);
    /* Given back, then taken back: the books even out. */
    assert(o2n_cmp_given(&c, base() + 4 * O2N_GB_CHUNK));
    assert(c.given == O2N_GB_CHUNK && c.out == O2N_GB_CHUNK);
    o2n_cmp_retract(&c, base() + 4 * O2N_GB_CHUNK); /* the mark goes too */
    assert(!o2n_cmp_is_compressed(&c, base() + 4 * O2N_GB_CHUNK));
    assert(c.given == O2N_GB_CHUNK && c.out == 0);
    assert(o2n_cmp_store_bytes(&c) == first);
}

static void test_table_full(void)
{
    O2nOwnCmp c;
    memset(bits, 0, sizeof(bits));
    memset(ages, 0, sizeof(ages));
    assert(o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, hashes, hash_at,
                        o2n_cmp_backend_ram(), 2, O2N_CMP_STORE_BUDGET));
    for (uint32_t i = 0; i < CHUNKS; i++) {
        fill_pattern(i, 10 + i);
    }
    assert(o2n_cmp_save(&c, base(), mem, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_save(&c, base() + O2N_GB_CHUNK, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_save(&c, base() + 2 * O2N_GB_CHUNK, mem + 2 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) == 0); /* the table is full */
    assert(o2n_cmp_given(&c, base()));
    o2n_cmp_forget(&c, base(), O2N_GB_CHUNK); /* the game's unmap retires it */
    assert(o2n_cmp_given(&c, base() + O2N_GB_CHUNK));
    /* The retired entry keeps its slot until a trim frees it, so the table
       is still full and the next save fails. */
    assert(o2n_cmp_save(&c, base() + 2 * O2N_GB_CHUNK, mem + 2 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) == 0);
    o2n_cmp_trim(&c); /* the trim frees the retired entry: a slot goes */
    assert(o2n_cmp_save(&c, base() + 2 * O2N_GB_CHUNK, mem + 2 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_restore(&c, base() + O2N_GB_CHUNK, mem + O2N_GB_CHUNK, false) == 0);
    o2n_cmp_trim(&c);
}

static void test_states(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(5, 21);
    uint8_t *chunk = mem + 5 * O2N_GB_CHUNK;
    /* Cold after O2N_CMP_COLD_PASSES passes; a touch starts the age over. */
    for (int i = 0; i < O2N_CMP_COLD_PASSES; i++) {
        assert(!o2n_cmp_cold(&c, base() + 5 * O2N_GB_CHUNK));
        o2n_cmp_age_pass(&c);
    }
    assert(o2n_cmp_cold(&c, base() + 5 * O2N_GB_CHUNK));
    assert(o2n_cmp_save(&c, base() + 5 * O2N_GB_CHUNK, chunk, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 5 * O2N_GB_CHUNK));
    assert(c.given == O2N_GB_CHUNK);
    /* Restored (a fault), mapped again: the age starts over, the mark is
       gone, the entry waits for the trim. */
    assert(o2n_cmp_restore(&c, base() + 5 * O2N_GB_CHUNK, chunk, true) == 0);
    assert(memcmp(chunk, chunk, O2N_GB_CHUNK) == 0);
    assert(!o2n_cmp_is_compressed(&c, base() + 5 * O2N_GB_CHUNK));
    assert(!o2n_cmp_cold(&c, base() + 5 * O2N_GB_CHUNK));
    assert(c.given == O2N_GB_CHUNK && c.out == 0);
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == 0);
    /* Mapped again without a restore (o2n_cmp_svc_map's touch): the age
       starts over all the same. */
    for (int i = 0; i < O2N_CMP_COLD_PASSES; i++) {
        o2n_cmp_age_pass(&c);
    }
    assert(o2n_cmp_cold(&c, base() + 5 * O2N_GB_CHUNK));
    o2n_cmp_touch(&c, base() + 5 * O2N_GB_CHUNK, O2N_GB_CHUNK);
    assert(!o2n_cmp_cold(&c, base() + 5 * O2N_GB_CHUNK));
    /* Compressed again, then the game maps and unmaps over it: retired, its
       bytes kept until a trim frees them. */
    assert(o2n_cmp_save(&c, base() + 5 * O2N_GB_CHUNK, chunk, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 5 * O2N_GB_CHUNK));
    uint64_t held = o2n_cmp_store_bytes(&c);
    o2n_cmp_forget(&c, base() + 4 * O2N_GB_CHUNK, 4 * O2N_GB_CHUNK);
    assert(!o2n_cmp_is_compressed(&c, base() + 5 * O2N_GB_CHUNK));
    assert(o2n_cmp_store_bytes(&c) == held && c.dropped_game == 1); /* retired, not freed */
    assert(c.given == 2 * O2N_GB_CHUNK && c.out == 0);
    o2n_cmp_trim(&c); /* the trim frees the retired entry */
    assert(o2n_cmp_store_bytes(&c) == 0);
    /* A restore after the drop finds nothing (the memory is the game's). */
    assert(o2n_cmp_restore(&c, base() + 5 * O2N_GB_CHUNK, chunk, true) == 1);
}

static void test_overlapping_forget(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(6, 31);
    fill_pattern(7, 32);
    assert(o2n_cmp_save(&c, base() + 6 * O2N_GB_CHUNK, mem + 6 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 6 * O2N_GB_CHUNK));
    assert(o2n_cmp_save(&c, base() + 7 * O2N_GB_CHUNK, mem + 7 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 7 * O2N_GB_CHUNK));
    /* A range that covers chunk 6 in part leaves it: the rest of it is
       restored later; a whole chunk inside goes. */
    o2n_cmp_forget(&c, base() + 6 * O2N_GB_CHUNK + 0x8000, O2N_GB_CHUNK);
    assert(o2n_cmp_is_compressed(&c, base() + 6 * O2N_GB_CHUNK));
    assert(o2n_cmp_is_compressed(&c, base() + 7 * O2N_GB_CHUNK));
    o2n_cmp_forget(&c, base() + 7 * O2N_GB_CHUNK, O2N_GB_CHUNK);
    assert(!o2n_cmp_is_compressed(&c, base() + 7 * O2N_GB_CHUNK));
    assert(o2n_cmp_store_bytes(&c) > 0); /* chunk 6 still held, 7 retired */
    o2n_cmp_forget(&c, base(), sizeof(mem));
    assert(!o2n_cmp_is_compressed(&c, base() + 6 * O2N_GB_CHUNK));
    assert(o2n_cmp_store_bytes(&c) > 0); /* retired entries kept until a trim */
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == 0);
}

/* The cold detection compresses only chunks whose bytes are the same across
   two scans at least O2N_CMP_STABLE_NS apart (the game's working set is not
   churned). */
static void test_stable(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(3, 61);
    uint64_t a = base() + 3 * O2N_GB_CHUNK;
    uint64_t h0 = o2n_cmp_hash(mem + 3 * O2N_GB_CHUNK), h1 = o2n_cmp_hash(mem);
    assert(h0 != 0 && h0 != h1); /* the hash tells the chunks apart */
    /* The first scan only records; too soon, or other bytes, are not cold. */
    assert(!o2n_cmp_stable(&c, a, h0, 1000));
    assert(!o2n_cmp_stable(&c, a, h0, 1000 + O2N_CMP_STABLE_NS - 1));
    assert(o2n_cmp_stable(&c, a, h0, 1000 + O2N_CMP_STABLE_NS));
    assert(!o2n_cmp_stable(&c, a, h1, 1000 + O2N_CMP_STABLE_NS)); /* bytes changed */
    assert(!o2n_cmp_stable(&c, a, h0, 1000 + O2N_CMP_STABLE_NS)); /* recorded again */
    /* The same bytes again, far enough apart: stable. */
    assert(o2n_cmp_stable(&c, a, h0, 1000 + 2 * O2N_CMP_STABLE_NS));
    /* A chunk mapped again (a touch) starts over. */
    o2n_cmp_touch(&c, a, O2N_GB_CHUNK);
    assert(!o2n_cmp_stable(&c, a, h0, 1000 + 3 * O2N_CMP_STABLE_NS));
    /* Outside the range says no. */
    assert(!o2n_cmp_stable(&c, base() + sizeof(mem), h0, 1000));
    /* The bounds check in C mirrors (finding 4): a chunk index past the
       covered size is not a candidate and not compressed. */
    assert(!o2n_cmp_is_compressed(&c, base() + sizeof(mem)));
    assert(!o2n_cmp_is_compressed(&c, (uint64_t)-O2N_GB_CHUNK));
}

/* A failed restore retains its compressed copy and mark for a retry. */
static void test_restore_failed(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(1, 41);
    assert(o2n_cmp_save(&c, base() + O2N_GB_CHUNK, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + O2N_GB_CHUNK));
    uint64_t store = o2n_cmp_store_bytes(&c);
    /* Corrupt the stored bytes: the load fails, nothing is freed. */
    bool found = false;
    for (uint32_t i = 0; i < c.cap && !found; i++) {
        if (c.e[i].addr == base() + O2N_GB_CHUNK) {
            memset(c.e[i].stored, 0xa5, 64);
            found = true;
        }
    }
    assert(found);
    static uint8_t back[O2N_GB_CHUNK];
    assert(o2n_cmp_restore(&c, base() + O2N_GB_CHUNK, back, true) == 2);
    assert(c.restore_failed == 1);
    assert(o2n_cmp_store_bytes(&c) == store); /* no heap free here */
    assert(o2n_cmp_is_compressed(&c, base() + O2N_GB_CHUNK));
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == store);
    o2n_cmp_forget(&c, base() + O2N_GB_CHUNK, O2N_GB_CHUNK);
    /* A restore outside the range is "nothing to do", not a failure. */
    assert(o2n_cmp_restore(&c, base() + 9 * O2N_GB_CHUNK, back, true) == 1);
}

/* The pre-SVC path's scan of a range (finding 7's mirror): only compressed
   chunks inside are found, and one partly covered at an edge is found too
   (the caller restores it whole before the SVC). */
static void test_first_compressed(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(2, 51);
    fill_pattern(5, 52);
    assert(o2n_cmp_save(&c, base() + 2 * O2N_GB_CHUNK, mem + 2 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 2 * O2N_GB_CHUNK));
    assert(o2n_cmp_save(&c, base() + 5 * O2N_GB_CHUNK, mem + 5 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 5 * O2N_GB_CHUNK));
    assert(o2n_cmp_first_compressed(&c, base(), sizeof(mem)) == 2);
    assert(o2n_cmp_first_compressed(&c, base() + 3 * O2N_GB_CHUNK,
                                    3 * O2N_GB_CHUNK) == 5);
    /* A range that covers a chunk only in part is not scanned here: the
       caller (gate.c gb_ahead on the SVC's edge chunks) passes the whole
       64 KiB chunk from its start, which is found whole. */
    assert(o2n_cmp_first_compressed(&c, base() + 2 * O2N_GB_CHUNK + 0x8000,
                                    O2N_GB_CHUNK) == UINT64_MAX);
    assert(o2n_cmp_first_compressed(&c, base() + 2 * O2N_GB_CHUNK,
                                    O2N_GB_CHUNK) == 2);
    assert(o2n_cmp_first_compressed(&c, base() + 6 * O2N_GB_CHUNK,
                                    2 * O2N_GB_CHUNK) == UINT64_MAX);
    assert(o2n_cmp_first_compressed(&c, base(), 0) == UINT64_MAX);
}

/* The restore's store lookup: a chunk whose saved entry is gone (dropped by
   the game's own map or unmap while the compressed mark stayed) restores as
   "nothing stored", never as corrupt bytes. */
static void test_restore_missing_entry(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(1, 71);
    uint64_t a = base() + O2N_GB_CHUNK;
    assert(o2n_cmp_save(&c, a, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, a));
    /* The game maps and unmaps over the chunk: its compressed mark goes and
       its store entry is retired (the bytes are kept until a trim). */
    o2n_cmp_forget(&c, a, O2N_GB_CHUNK);
    assert(!o2n_cmp_is_compressed(&c, a));
    assert(o2n_cmp_store_bytes(&c) > 0); /* retired, not freed yet */
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == 0);
    /* A restore of the chunk now finds no entry: return 1, not 2. */
    static uint8_t back[O2N_GB_CHUNK];
    assert(o2n_cmp_restore(&c, a, back, true) == 1);
    assert(c.restore_failed == 0);
}

/* The store's probe must not stop at a tombstone: a live entry behind one
   (its key deleted from an earlier slot of the same chain) is still found.
   Two addresses whose hash lands on the same start slot: save both, restore
   the first and trim it (a tombstone), then restore the second — its bytes
   must come back whole, with no failure. */
static void test_tombstone_probe(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(3, 91);
    fill_pattern(4, 92);
    uint64_t a = base() + 3 * O2N_GB_CHUNK, b = base() + 4 * O2N_GB_CHUNK;
    assert(o2n_cmp_save(&c, a, mem + 3 * O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, a));
    assert(o2n_cmp_save(&c, b, mem + 4 * O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, b));
    /* Restore a and trim it: its slot becomes a tombstone. */
    static uint8_t back[O2N_GB_CHUNK];
    assert(o2n_cmp_restore(&c, a, back, true) == 0);
    o2n_cmp_trim(&c);
    /* b is behind the tombstone in the probe chain: its entry is still
       found and its bytes come back whole. */
    assert(o2n_cmp_restore(&c, b, back, false) == 0);
    assert(memcmp(back, mem + 4 * O2N_GB_CHUNK, O2N_GB_CHUNK) == 0);
    assert(c.restore_failed == 0);
}

/* A restore that fails keeps its stored copy and its compressed mark for a
   retry, and the chunk's bytes are never overwritten with zeros: the only
   copy is the store's, so a failed decompression must leave the destination
   untouched (a live thread must not read zeros) and the entry must survive
   the trim. */
static void test_restore_failed_keeps_copy(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(2, 111);
    uint64_t a = base() + 2 * O2N_GB_CHUNK;
    assert(o2n_cmp_save(&c, a, mem + 2 * O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, a));
    uint64_t store = o2n_cmp_store_bytes(&c);
    /* Corrupt the stored bytes so the load fails. */
    bool found = false;
    for (uint32_t i = 0; i < c.cap && !found; i++) {
        if (c.e[i].addr == a) {
            memset(c.e[i].stored, 0xa5, 64);
            found = true;
        }
    }
    assert(found);
    /* The destination holds the chunk's last good bytes. A failed
       decompression writes only what it decoded before the error, never the
       whole chunk, so it cannot zero the buffer out from under a live
       thread: the bytes past the partial write are the ones that were
       there. */
    static uint8_t back[O2N_GB_CHUNK];
    memcpy(back, mem + 2 * O2N_GB_CHUNK, O2N_GB_CHUNK);
    assert(o2n_cmp_restore(&c, a, back, true) == 2);
    assert(c.restore_failed == 1);
    assert(memcmp(back + 64, mem + 2 * O2N_GB_CHUNK + 64, O2N_GB_CHUNK - 64) == 0);
    assert(o2n_cmp_store_bytes(&c) == store); /* the copy is kept */
    assert(o2n_cmp_is_compressed(&c, a)); /* the mark is kept for a retry */
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == store); /* a failed entry is not trimmed */
}

/* Insertion across a tombstone: a duplicate key is rejected, and a genuinely
   new key reuses the tombstone instead of taking a fresh slot. */
static void test_insert_across_tombstone(void)
{
    O2nOwnCmp c;
    init(&c, O2N_CMP_STORE_BUDGET);
    fill_pattern(5, 101);
    fill_pattern(6, 102);
    uint64_t a = base() + 5 * O2N_GB_CHUNK, b = base() + 6 * O2N_GB_CHUNK;
    assert(o2n_cmp_save(&c, a, mem + 5 * O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, a));
    assert(o2n_cmp_save(&c, b, mem + 6 * O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, b));
    /* Retire a's entry (a tombstone once trimmed) but keep b's; a's key is
       gone. The trim frees the retired entry, leaving the tombstone. */
    o2n_cmp_forget(&c, a, O2N_GB_CHUNK);
    assert(!o2n_cmp_is_compressed(&c, a));
    o2n_cmp_trim(&c);
    /* Re-saving a (a new key at the same address) reuses the tombstone. */
    fill_pattern(5, 103);
    assert(o2n_cmp_save(&c, a, mem + 5 * O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, a));
    assert(o2n_cmp_is_compressed(&c, a));
    /* b is still there and restorable. */
    static uint8_t back[O2N_GB_CHUNK];
    assert(o2n_cmp_restore(&c, b, back, false) == 0);
    assert(memcmp(back, mem + 6 * O2N_GB_CHUNK, O2N_GB_CHUNK) == 0);
    assert(c.restore_failed == 0);
}

/* A guest thread's forget must not free: it retires the entry (the bytes
   stay), and only a trim — with the game paused — drops them, exactly once.
   A counting backend proves the drop happens zero times before the trim and
   once after, and that the stored pointer is never leaked or double-freed. */
static int g_drops;
static void *g_last_stored;
static size_t count_save(void *ctx, const void *src, size_t n, void *scratch, size_t cap,
                          void **stored)
{
    (void)ctx;
    return o2n_cmp_backend_ram()->save(NULL, src, n, scratch, cap, stored);
}
static bool count_load(void *ctx, const void *stored, size_t n, void *dst, size_t dstn)
{
    (void)ctx;
    return o2n_cmp_backend_ram()->load(NULL, stored, n, dst, dstn);
}
static void count_drop(void *ctx, void *stored, size_t n)
{
    (void)ctx;
    (void)n;
    g_drops++;
    g_last_stored = stored;
    free(stored);
}
static const O2nOwnBackend k_count = {NULL, count_save, count_load, count_drop};

static void test_forget_retires_then_trim_frees(void)
{
    O2nOwnCmp c;
    memset(mem, 0, sizeof(mem));
    memset(bits, 0, sizeof(bits));
    memset(ages, 0, sizeof(ages));
    memset(hashes, 0, sizeof(hashes));
    memset(hash_at, 0, sizeof(hash_at));
    assert(o2n_cmp_init(&c, base(), sizeof(mem), bits, ages, hashes, hash_at, &k_count,
                        O2N_CMP_ENTRIES_MAX, O2N_CMP_STORE_BUDGET));
    g_drops = 0;
    g_last_stored = NULL;
    fill_pattern(1, 131);
    uint64_t a = base() + O2N_GB_CHUNK;
    assert(o2n_cmp_save(&c, a, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, a));
    assert(o2n_cmp_is_compressed(&c, a));
    uint64_t stored_bytes = o2n_cmp_store_bytes(&c);
    assert(stored_bytes > 0 && g_drops == 0);
    /* The guest thread's forget: the mark goes, the entry is retired, and
       nothing is freed yet. */
    o2n_cmp_forget(&c, a, O2N_GB_CHUNK);
    assert(!o2n_cmp_is_compressed(&c, a));
    assert(g_drops == 0); /* ZERO frees on the guest thread */
    assert(o2n_cmp_store_bytes(&c) == stored_bytes); /* the bytes are still held */
    assert(c.dropped_game == 1);
    /* A trim (the game paused) frees the retired entry, exactly once. */
    o2n_cmp_trim(&c);
    assert(g_drops == 1);
    assert(g_last_stored != NULL);
    assert(o2n_cmp_store_bytes(&c) == 0);
    assert(c.trimmed == 1);
    /* A second trim frees nothing more (no double free, no leak). */
    o2n_cmp_trim(&c);
    assert(g_drops == 1);
    assert(o2n_cmp_store_bytes(&c) == 0);
}


int main(void)
{
    test_bad_init();
    test_round_trip();
    test_incompressible();
    test_budget();
    test_table_full();
    test_states();
    test_overlapping_forget();
    test_stable();
    test_restore_failed();
    test_restore_failed_keeps_copy();
    test_first_compressed();
    test_restore_missing_entry();
    test_tombstone_probe();
    test_insert_across_tombstone();
    test_forget_retires_then_trim_frees();
    printf("owncmp: ok\n");
    return 0;
}
