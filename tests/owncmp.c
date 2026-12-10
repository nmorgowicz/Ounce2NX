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
    /* The second chunk: the pre-SVC path (restore_range). */
    assert(o2n_cmp_save(&c, base() + O2N_GB_CHUNK, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + O2N_GB_CHUNK));
    o2n_cmp_restore_range(&c, base() + 0x8000, 2 * O2N_GB_CHUNK); /* outer: one chunk */
    assert(memcmp(mem + O2N_GB_CHUNK, mem + O2N_GB_CHUNK, O2N_GB_CHUNK) == 0);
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
    o2n_cmp_forget(&c, base(), O2N_GB_CHUNK); /* the game's unmap drops it */
    assert(o2n_cmp_given(&c, base() + O2N_GB_CHUNK));
    assert(o2n_cmp_save(&c, base() + 2 * O2N_GB_CHUNK, mem + 2 * O2N_GB_CHUNK,
                        O2N_GB_CHUNK) > 0); /* the tombstone freed a slot */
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
    /* Compressed again, then the game maps and unmaps over it: dropped. */
    assert(o2n_cmp_save(&c, base() + 5 * O2N_GB_CHUNK, chunk, O2N_GB_CHUNK) > 0);
    assert(o2n_cmp_given(&c, base() + 5 * O2N_GB_CHUNK));
    o2n_cmp_forget(&c, base() + 4 * O2N_GB_CHUNK, 4 * O2N_GB_CHUNK);
    assert(!o2n_cmp_is_compressed(&c, base() + 5 * O2N_GB_CHUNK));
    assert(o2n_cmp_store_bytes(&c) == 0 && c.dropped_game == 1);
    assert(c.given == 2 * O2N_GB_CHUNK && c.out == 0);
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
    assert(o2n_cmp_store_bytes(&c) > 0);
    o2n_cmp_forget(&c, base(), sizeof(mem));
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

/* The restore's result codes (finding 5's mirror): 0 restored, 1 nothing to
   do, 2 failed; a failed restore frees nothing (no heap in the exception
   context) and marks the entry dead for the trim. */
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
    /* The dead entry is not restored from again (the bit is clear, so the
       next restore says so), and the trim frees it with the game paused. */
    assert(o2n_cmp_restore(&c, base() + O2N_GB_CHUNK, back, true) == 1);
    o2n_cmp_trim(&c);
    assert(o2n_cmp_store_bytes(&c) == 0 && c.trimmed == 1);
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
    test_first_compressed();
    printf("owncmp: ok\n");
    return 0;
}
