#include "nvn_sync_trace.h"

static O2nSyncTraceEntry *trace_add(O2nSyncTraceHistory *h, bool enabled, uint32_t sync,
                                    uint32_t type, uint32_t queue, uint64_t rec,
                                    uint32_t submit, uint32_t status)
{
    if (!enabled) {
        return 0;
    }
    uint32_t id = ++h->next_id;
    O2nSyncTraceEntry *e = &h->entry[id % O2N_SYNC_TRACE_CAPACITY];
    *e = (O2nSyncTraceEntry){.id = id,
                             .sync = (uint16_t)sync,
                             .type = (uint8_t)type,
                             .queue = (uint8_t)queue,
                             .rec = rec,
                             .submit = submit,
                             .status = (uint8_t)status};
    return e;
}

void o2n_sync_trace_signal(O2nSyncTraceHistory *h, bool enabled, uint32_t sync,
                           uint32_t *generation, uint32_t queue, uint32_t kind, uint64_t rec,
                           uint32_t submit, uint32_t status)
{
    uint32_t previous = *generation;
    if (++*generation == 0) {
        ++*generation;
    }
    if (enabled && previous) {
        for (uint32_t i = 0; i < O2N_SYNC_TRACE_CAPACITY; i++) {
            O2nSyncTraceEntry *e = &h->entry[i];
            if (e->id && e->sync == sync &&
                (e->type == O2N_SYNC_TR_WAIT || e->type == O2N_SYNC_TR_DEFERRED ||
                 e->type == O2N_SYNC_TR_CPU_WAIT) && e->generation == previous) {
                e->reused = 1;
            }
        }
    }
    O2nSyncTraceEntry *e = trace_add(h, enabled, sync, O2N_SYNC_TR_SIGNAL, queue, rec, submit,
                                     status);
    if (e) {
        e->generation = *generation;
        e->producer_queue = (uint8_t)queue;
        e->producer_kind = (uint8_t)kind;
        e->producer_rec = rec;
    }
}

O2nSyncTraceEntry *o2n_sync_trace_wait(O2nSyncTraceHistory *h, bool enabled, uint32_t sync,
                                      uint32_t generation, uint32_t producer_queue,
                                      uint32_t producer_kind, uint64_t producer_rec,
                                      uint32_t queue, uint64_t rec, uint32_t submit,
                                      uint32_t status, uint32_t type)
{
    O2nSyncTraceEntry *e = trace_add(h, enabled, sync, type, queue, rec, submit, status);
    if (e && generation) {
        e->generation = generation;
        e->producer_queue = (uint8_t)producer_queue;
        e->producer_kind = (uint8_t)producer_kind;
        e->producer_rec = producer_rec;
    }
    return e;
}

void o2n_sync_trace_submitted(O2nSyncTraceHistory *h, bool enabled, uint32_t queue,
                              uint32_t submit)
{
    if (!enabled) {
        return;
    }
    for (uint32_t i = 0; i < O2N_SYNC_TRACE_CAPACITY; i++) {
        O2nSyncTraceEntry *e = &h->entry[i];
        if (e->id && e->queue == queue && e->submit == submit &&
            e->status == O2N_SYNC_TR_NOT_SUBMITTED) {
            e->status = e->type == O2N_SYNC_TR_WAIT && !e->generation
                            ? O2N_SYNC_TR_LIST_WAIT_DEFERRED
                            : O2N_SYNC_TR_SUBMITTED;
        }
    }
}

uint32_t o2n_sync_trace_count(const O2nSyncTraceHistory *h)
{
    return h->next_id < O2N_SYNC_TRACE_CAPACITY ? h->next_id : O2N_SYNC_TRACE_CAPACITY;
}

const O2nSyncTraceEntry *o2n_sync_trace_at(const O2nSyncTraceHistory *h, uint32_t index)
{
    uint32_t count = o2n_sync_trace_count(h);
    if (index >= count) {
        return 0;
    }
    uint32_t first = h->next_id - count + 1;
    const O2nSyncTraceEntry *e = &h->entry[(first + index) % O2N_SYNC_TRACE_CAPACITY];
    return e->id == first + index ? e : 0;
}

bool o2n_sync_trace_capture_failure(const O2nSyncTraceHistory *h, bool enabled,
                                    bool diagnostics, O2nSyncTraceSnapshot *snapshot)
{
    (void)diagnostics;
    snapshot->count = 0;
    if (!enabled) {
        return false;
    }
    uint32_t count = o2n_sync_trace_count(h);
    for (uint32_t i = 0; i < count; i++) {
        const O2nSyncTraceEntry *e = o2n_sync_trace_at(h, i);
        if (e) {
            snapshot->entry[snapshot->count++] = *e;
        }
    }
    return true;
}

const O2nSyncTraceEntry *o2n_sync_trace_snapshot_at(const O2nSyncTraceSnapshot *snapshot,
                                                    uint32_t index)
{
    return index < snapshot->count ? &snapshot->entry[index] : 0;
}
