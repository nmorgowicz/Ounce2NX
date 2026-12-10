#pragma once

/*
 * Compressed give-back of the game's own memory (o2n/giveback.h): cold
 * non-zero 64 KiB chunks outside the NVN pools, compressed while the game is
 * paused, unmapped, and restored (decompressed) where that memory is mapped
 * again: on a CPU fault (src/runtime/commit_asm.s), before an SVC takes a
 * buffer of it (src/runtime/gate.c) and before a pool or a GPU mapping is
 * made over it (src/runtime/nvn_dk.c). One bit per chunk records what is
 * compressed now, one byte per chunk counts the passes since it was last
 * mapped again. Portable; the kernel calls stay with the callers.
 *
 * The store holds what the compressor wrote. Its backend is a table of
 * calls (save, load, drop), so a backend on another medium (an SD card
 * swap) can replace the in-RAM one; its own memory is accounted against the
 * gain (o2n_cmp_store_bytes), and the give-back stops when it reaches the
 * budget. The restore path runs in the exception entry: no locks, no heap,
 * no logging there (the faulting thread may hold any of the runtime's
 * locks), so an entry it restored stays until o2n_cmp_trim frees it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/giveback.h"

/* A chunk is cold after this many passes in which it was not mapped again
   (a pass runs at most every 2 s, so 8 passes are about 16 s). */
#define O2N_CMP_COLD_PASSES 8
/* A cold chunk is compressed only when two scans of its bytes, at least this
   many nanoseconds apart, read the same hash (the game's working set is not
   churned; a pass runs at most every 2 s). */
#define O2N_CMP_STABLE_NS 8000000000ull
/* The restore's stack (the kernel's exception stack is 0x140 bytes, far too
   small for the decompress chain). */
#define O2N_CMP_STACK (32u << 10)
/* A chunk goes back only if it stores to at most this many bytes. */
#define O2N_CMP_MAX_STORE (O2N_GB_CHUNK / 2)
/* The store's own bytes stop the give-back at this much (the runtime's
   heap: O2N_LAUNCHER_HEAP, of which the rest of the runtime takes a share). */
#define O2N_CMP_STORE_BUDGET (48ull << 20)
/* Store entries at most (the budget's worst case is one entry per 32 KiB
   stored, and the table is small enough to keep whole). */
#define O2N_CMP_ENTRIES_MAX 16384u

/* One store backend: the medium the compressed chunks live on. save
   compresses the n bytes at src into at most cap bytes of scratch and keeps
   them (a malloc'd block now, a place on the card later); it returns the
   bytes it stored, 0 if the data does not fit the cap or it failed, and
   *stored then says nothing. load restores what save stored (n bytes) into
   the dstn bytes at dst. drop forgets what save stored. All calls run on
   runtime threads but load, which also runs in the exception entry: load
   takes no lock and allocates nothing. */
typedef struct {
    void *ctx;
    size_t (*save)(void *ctx, const void *src, size_t n, void *scratch, size_t cap,
                   void **stored);
    bool (*load)(void *ctx, const void *stored, size_t n, void *dst, size_t dstn);
    void (*drop)(void *ctx, void *stored, size_t n);
} O2nOwnBackend;

/* The in-RAM backend: LZ4 into malloc'd blocks (the runtime's heap). */
const O2nOwnBackend *o2n_cmp_backend_ram(void);

typedef struct {
    uint64_t addr;   /* the chunk's address; 0 an empty slot, 1 a tombstone */
    void *stored;    /* what the backend holds for it */
    uint32_t bytes;  /* what save returned */
    uint32_t state;  /* O2N_CMP_SAVED, then O2N_CMP_RESTORED */
} O2nOwnEntry;

#define O2N_CMP_SAVED 1     /* stored, still given back */
#define O2N_CMP_RESTORED 2  /* restored once, the entry waits for a trim */
#define O2N_CMP_DEAD 3      /* a restore failed; the entry waits for a trim
                               too (the faulting thread cannot free: it may
                               hold the heap's lock) */

typedef struct {
    /* The exception entry (src/runtime/commit_asm.s) reads these offsets. */
    uint32_t ready; /* 1 after o2n_cmp_init */
    uint32_t pad;
    uint64_t *bits; /* one bit per chunk: compressed now, or NULL */
    uint64_t base;  /* chunk aligned */
    uint64_t size;  /* bytes covered, chunk aligned */
    /* Ages: passes since the chunk was last mapped again (saturating). */
    uint8_t *ages;
    /* The store. */
    O2nOwnBackend backend;
    O2nOwnEntry *e;
    uint32_t cap, live, used; /* slots, live entries, slots taken (with tombstones) */
    uint64_t budget;      /* the store's own bytes stop the give-back here */
    uint64_t store_bytes; /* bytes the backend holds now */
    /* Counters (atomics; the restore path counts too). */
    uint64_t given;          /* bytes given back compressed in all */
    uint64_t out;            /* bytes compressed and given back now */
    uint64_t too_big;        /* chunks that did not fit O2N_CMP_MAX_STORE */
    uint64_t restores_fault; /* restores from the exception entry */
    uint64_t restores_map;   /* restores before SVCs and pool mappings */
    uint64_t restore_failed; /* restores whose decompression failed */
    uint64_t dropped_game;   /* entries the game's own maps or unmaps dropped */
    uint64_t trimmed;        /* entries o2n_cmp_trim freed */
    uint64_t compress_ns, restore_ns;
    /* The restore's window and stack (o2n_reclaim_compress sets them; the
       exception entry reads keptsp and wstack). window 0: no window (the
       host tests restore straight into the chunk). */
    uint64_t window;      /* 64 KiB of free stack-region address space */
    uint64_t wstack;      /* the top of O2N_CMP_STACK bytes of the runtime's
                             heap, for the restore's C frames */
    uint64_t keptsp;      /* the exception entry's frame, over the call */
    uint32_t window_busy; /* the window (and with it the stack) is in use */
    uint32_t window_pad;
    /* The bytes' hash of the last scan of each chunk, and when it was read
       (o2n_cmp_stable; the reclaim pass is the only writer). */
    uint64_t *hashes;
    uint64_t *hash_at;
    /* Restores before SVCs whose alias failed (written in place instead),
       and those that failed outright. */
    uint32_t window_fails, restore_fails;
} O2nOwnCmp;

extern O2nOwnCmp g_o2n_owncmp;

_Static_assert(offsetof(O2nOwnCmp, ready) == 0x00 && offsetof(O2nOwnCmp, bits) == 0x08 &&
                   offsetof(O2nOwnCmp, base) == 0x10 && offsetof(O2nOwnCmp, size) == 0x18,
               "commit_asm.s");
_Static_assert(offsetof(O2nOwnCmp, wstack) == 0xc8 && offsetof(O2nOwnCmp, keptsp) == 0xd0 &&
                   offsetof(O2nOwnCmp, window_busy) == 0xd8,
               "commit_asm.s");

/* Sets c up over [base, base + size) (both chunk aligned, size not 0); bits
   holds o2n_gb_words(size) zeroed words, ages size >> O2N_GB_SHIFT zeroed
   bytes, hashes and hash_at size >> O2N_GB_SHIFT zeroed words each, the
   table cap entries, and the store's own bytes stop the give-back at
   budget. False if not. */
bool o2n_cmp_init(O2nOwnCmp *c, uint64_t base, uint64_t size, uint64_t *bits, uint8_t *ages,
                  uint64_t *hashes, uint64_t *hash_at, const O2nOwnBackend *backend,
                  uint32_t cap, uint64_t budget);

/* True after o2n_cmp_init (atomics only: any thread). */
static inline bool o2n_cmp_ready(const O2nOwnCmp *c)
{
    return __atomic_load_n(&c->ready, __ATOMIC_ACQUIRE) != 0;
}

/* True if the chunk at addr is compressed (given back) now. */
bool o2n_cmp_is_compressed(const O2nOwnCmp *c, uint64_t addr);

/* True if the chunk at addr was not mapped again for O2N_CMP_COLD_PASSES
   passes or more. */
bool o2n_cmp_cold(const O2nOwnCmp *c, uint64_t addr);

/* One pass went by: every chunk that is not mapped again in it gets older. */
void o2n_cmp_age_pass(O2nOwnCmp *c);

/* The FNV-1a hash of the O2N_GB_CHUNK bytes at p (chunk aligned). The
   compressed give-back compresses a cold chunk only when two scans of it at
   least O2N_CMP_STABLE_NS apart read the same hash (o2n_cmp_stable). */
uint64_t o2n_cmp_hash(const void *p);

/* Records a scan of the chunk at addr that read hash at now (ns, one
   writer: the reclaim pass), and says whether an earlier scan at least
   O2N_CMP_STABLE_NS ago read the same hash. False if addr is not covered. */
bool o2n_cmp_stable(O2nOwnCmp *c, uint64_t addr, uint64_t hash, uint64_t now);

/* [addr, addr + size) was mapped again (a restore, or the map of chunks a
   zero give-back held): their age starts over. Atomics only. */
void o2n_cmp_touch(O2nOwnCmp *c, uint64_t addr, uint64_t size);

/* Compresses the whole 64 KiB chunk the n bytes at src hold (read while the
   game is paused) and stores it, if it fits O2N_CMP_MAX_STORE, the budget
   and the table. Returns the bytes stored, 0 if not. */
uint32_t o2n_cmp_save(O2nOwnCmp *c, uint64_t addr, const void *src, size_t n);

/* The chunk at addr was unmapped after o2n_cmp_save stored it: marks it
   compressed (o2n_cmp_is_compressed turns true). True if this call set the
   mark (false: marked already, the caller then holds the chunk twice). */
bool o2n_cmp_given(O2nOwnCmp *c, uint64_t addr);

/* The chunk at addr could not be unmapped after o2n_cmp_save stored it:
   drops the store entry. */
void o2n_cmp_retract(O2nOwnCmp *c, uint64_t addr);

/* Restores the compressed chunk at addr into the O2N_GB_CHUNK bytes at dst
   (mapped again first, by the caller). Returns 0, 1 if it is not compressed,
   2 if the restore failed (the chunk's data is then lost; the entry is
   marked O2N_CMP_DEAD, so the crash the caller goes to says the truth and
   nothing restores from it again). No heap, no locks: the exception entry
   calls it. */
uint32_t o2n_cmp_restore(O2nOwnCmp *c, uint64_t addr, void *dst, bool fault);

/* Restores every compressed chunk that [addr, addr + size) touches (the
   pre-SVC and pool mapping paths). Atomics only. */
void o2n_cmp_restore_range(O2nOwnCmp *c, uint64_t addr, uint64_t size);

/* The chunk index of the first compressed chunk at or after addr in
   [addr, addr + size), or UINT64_MAX if there is none. Atomics only. */
uint64_t o2n_cmp_first_compressed(const O2nOwnCmp *c, uint64_t addr, uint64_t size);

/* The game mapped or unmapped [addr, addr + size) itself (o2n_gb_forget):
   the whole chunks inside are no longer compressed, and their entries go. */
void o2n_cmp_forget(O2nOwnCmp *c, uint64_t addr, uint64_t size);

/* Frees the entries restored or failed since the last trim (the exception
   entry's path cannot: the faulting thread may hold the heap's lock). The
   game must be paused. */
void o2n_cmp_trim(O2nOwnCmp *c);

/* Bytes the backend holds now (the store's own memory, accounted against
   the gain). Atomics only. */
uint64_t o2n_cmp_store_bytes(const O2nOwnCmp *c);
