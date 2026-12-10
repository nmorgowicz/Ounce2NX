#ifndef O2N_NVN_SYNC_TRACE_H
#define O2N_NVN_SYNC_TRACE_H

#include <stdbool.h>
#include <stdint.h>

enum { O2N_SYNC_TR_SIGNAL = 1, O2N_SYNC_TR_WAIT, O2N_SYNC_TR_DEFERRED, O2N_SYNC_TR_CPU_WAIT };
enum {
    O2N_SYNC_TR_NOT_SUBMITTED = 0,
    O2N_SYNC_TR_SUBMITTED = 1,
    O2N_SYNC_TR_QUEUE_APPENDED = 2,
    O2N_SYNC_TR_LIST_WAIT_DEFERRED = 3,
    O2N_SYNC_TR_API_WAIT_PENDING = 4,
    O2N_SYNC_TR_CPU_ACTIVE = 5,
    O2N_SYNC_TR_CPU_SIGNALED = 6,
    O2N_SYNC_TR_CPU_TIMEOUT = 7,
    O2N_SYNC_TR_CPU_FAILED = 8,
    O2N_SYNC_TR_SIGNAL_FLUSHED = 9
};

enum { O2N_SYNC_TRACE_CAPACITY = 64 };

typedef struct {
    uint32_t id, generation, submit;
    uint16_t sync;
    uint8_t type, queue, producer_queue, producer_kind, status, reused;
    uint64_t rec, producer_rec;
} O2nSyncTraceEntry;

typedef struct {
    O2nSyncTraceEntry entry[O2N_SYNC_TRACE_CAPACITY];
    uint32_t next_id;
} O2nSyncTraceHistory;

typedef struct {
    O2nSyncTraceEntry entry[O2N_SYNC_TRACE_CAPACITY];
    uint32_t count;
} O2nSyncTraceSnapshot;

/* Failure reporting is controlled by sync_trace, independently of rendering
   diagnostics. Snapshot before failure callbacks can overwrite the ring. */
bool o2n_sync_trace_capture_failure(const O2nSyncTraceHistory *history, bool enabled,
                                   bool diagnostics, O2nSyncTraceSnapshot *snapshot);


void o2n_sync_trace_signal(O2nSyncTraceHistory *history, bool enabled, uint32_t sync,
                           uint32_t *generation, uint32_t queue, uint32_t kind, uint64_t rec,
                           uint32_t submit, uint32_t status);
/* Fence generations are advanced even with tracing disabled. Keep the
   caller's generation across sync-slot lifetimes; slot reuse must not alias. */
O2nSyncTraceEntry *o2n_sync_trace_wait(O2nSyncTraceHistory *history, bool enabled, uint32_t sync,
                                      uint32_t generation, uint32_t producer_queue,
                                      uint32_t producer_kind, uint64_t producer_rec,
                                      uint32_t queue, uint64_t rec, uint32_t submit,
                                      uint32_t status, uint32_t type);
void o2n_sync_trace_submitted(O2nSyncTraceHistory *history, bool enabled, uint32_t queue,
                              uint32_t submit);
uint32_t o2n_sync_trace_count(const O2nSyncTraceHistory *history);
const O2nSyncTraceEntry *o2n_sync_trace_at(const O2nSyncTraceHistory *history, uint32_t index);
const O2nSyncTraceEntry *o2n_sync_trace_snapshot_at(const O2nSyncTraceSnapshot *snapshot,
                                                    uint32_t index);
#endif
