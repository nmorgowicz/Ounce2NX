/* GPU memory map/unmap and cache maintenance counters. Reported at every
   stall report (nvn_dk.c's stall_env_log): what the runtime did to the
   GPU's address space and the CPU's cache lines in the seconds before the
   stall, as deltas since the previous report. Plain atomics; usable from
   the portable giveback code and the gate's SVC paths. */
#ifndef O2N_MAPSTAT_H
#define O2N_MAPSTAT_H

typedef struct O2nMapStat {
    uint64_t mb_made;          /* deko3d memory blocks created (each an nvmap and a GPU map) */
    uint64_t mb_made_bytes;
    uint64_t mb_gone;          /* deko3d memory blocks destroyed */
    uint64_t mb_gone_bytes;
    uint64_t gb_mapped_runs;   /* give-back chunk runs mapped again */
    uint64_t gb_mapped_bytes;
    uint64_t gb_dropped_runs;  /* give-back chunk runs unmapped */
    uint64_t gb_dropped_bytes;
    uint64_t lazy_mapped_runs; /* lazy-memory runs mapped for a GPU block */
    uint64_t lazy_mapped_bytes;
    uint64_t flush_calls;      /* the runtime's own cache flushes over ranges */
    uint64_t flush_bytes;
    uint64_t svc_flush_calls;  /* the game's Flush/Store/InvalidateProcessDataCache */
    uint64_t svc_flush_bytes;
} O2nMapStat;

extern O2nMapStat g_o2n_mapstat;

static inline void o2n_mapstat_add(uint64_t *field, uint64_t n)
{
    __atomic_add_fetch(field, n, __ATOMIC_RELAXED);
}

#endif
