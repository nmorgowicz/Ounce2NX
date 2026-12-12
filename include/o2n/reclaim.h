#pragma once

/*
 * Memory reclaim: when the process runs short, all-zero pages of the game's
 * lazy heap are given back to the system (src/runtime/reclaim.c). A page the
 * game touches again is mapped afresh and reads zero, as before.
 *
 * A pass first finds runs of zero pages while the game runs, then pauses the
 * game's threads for a few milliseconds at a time and, for each run that no
 * SVC in flight names (o2n_gate_inflight) and that lies outside every NVN
 * memory pool, makes it read-only, checks it again and unmaps it
 * (o2n_commit_reclaim). Pages the kernel or a device holds (IPC, transfer
 * memory, device mappings) fail the kernel's checks and are kept.
 */

#include <stdbool.h>
#include <stdint.h>

#define O2N_CMP_EVENT_COUNT 64
enum { O2N_CMP_EVENT_COMPRESS = 1, O2N_CMP_EVENT_MAP, O2N_CMP_EVENT_FAULT,
       O2N_CMP_EVENT_RECOVERY };
typedef struct {
    uint64_t addr, size, tick, thread;
    uint32_t path, result;
} O2nCmpEvent;

/* A bounded, lock-free snapshot for exception diagnostics. */
uint64_t o2n_cmp_event_count(void);
bool o2n_cmp_event_get(uint64_t index, O2nCmpEvent *event);

/* Allocates the pass's bookkeeping and turns partial-chunk reclaims on.
   Launcher thread, after the lazy heap is set up. Returns false (and logs)
   if it cannot; reclaims are then off. */
bool o2n_reclaim_init(void);

/* With lazy memory: passes also give back all-zero 64 KiB chunks of the
   memory the game maps itself (o2n_gb_reclaim), after a boot self-test; a
   game that maps nothing itself is not touched by it. Launcher thread,
   after o2n_reclaim_init. */
void o2n_reclaim_own(void);

/* Compressed give-back of cold non-zero chunks of the game's own memory
   (o2n/owncmp.h): wanted = the game.ini's memory_compress, off by default
   and only with memory = lazy. It turns on with the own-memory reclaims (a pass then
   compresses what the zero give-back left, after it). Launcher thread,
   after o2n_reclaim_own. */
void o2n_reclaim_compress(bool wanted);

/* Maps the range and restores compressed chunks while the other game
   threads are paused. Returns the mapping or restore failure. */
uint32_t o2n_cmp_svc_map(uint64_t addr, uint64_t size);

/* Maps and restores a faulted chunk on the restore stack with the restore
   lock held. Returns 0 on success or 2 on failure. */
uint32_t o2n_cmp_restore_fault_locked(uint64_t addr);

/* Supervisor thread, every poll: a pass when the free memory is below the
   reclaim mark (and the last pass is not too recent). */
void o2n_reclaim_tick(void);

/* A pass now, for at least want bytes, from any runtime thread (the NVN
   service before it refuses GPU memory). failed: a map has failed or is
   refused without enough, so data finalized pools left that the game used
   again may go too (last). Returns
   the bytes given back. Rate limited; never on a game thread. */
uint64_t o2n_reclaim_now(uint64_t want, bool failed);

/* The game's own memory (MapPhysicalMemory) given back in all (any thread). */
uint64_t o2n_reclaim_own_bytes(void);

/* Times the game's threads were paused for a reclaim so far (any thread). */
uint64_t o2n_reclaim_pauses(void);
/* Nanoseconds the game's threads were held for reclaim batches so far. */
uint64_t o2n_reclaim_pause_ns(void);

/* The status line (supervisor). Also the least free memory seen at a tick
   since the last status line, when under the reclaim mark (always at the
   final one), and the least in the run. */
void o2n_reclaim_log_status(bool final);

/* Taken around anything that pauses the game's threads (the reclaim and
   the stall report), so one never resumes a thread the other paused. */
void o2n_pause_lock(void);
void o2n_pause_unlock(void);

/* The game mapped or unmapped [addr, addr + size) itself (gate.c phys_call,
   on a game thread): what it covers whole is no longer given back, and the
   compressed chunks inside have their store entries retired (o2n_cmp_forget
   marks them). The bytes are freed later, by a reclaim pass or the next
   trim, with the game paused: a guest thread has no newlib reent, so
   free() there would abort (LibnxError_BadReent). */
void o2n_reclaim_gb_forget(uint64_t addr, uint64_t size);
