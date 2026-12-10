#include <assert.h>
#include <string.h>

#include "../src/runtime/nvn_sync_trace.h"

int main(void)
{
    O2nSyncTraceHistory h = {0};
    uint32_t gen = 0;

    /* Disabled capture is empty but still advances the slot's generation. */
    o2n_sync_trace_signal(&h, false, 5, &gen, 1, 2, 100, 1, O2N_SYNC_TR_NOT_SUBMITTED);
    assert(gen == 1 && o2n_sync_trace_count(&h) == 0);

    /* A never-fenced command wait remains distinct from its deferred acquire. */
    o2n_sync_trace_wait(&h, true, 5, 0, 0, 0, 0, 2, 20, 3,
                        O2N_SYNC_TR_NOT_SUBMITTED, O2N_SYNC_TR_WAIT);
    o2n_sync_trace_submitted(&h, true, 2, 3);
    const O2nSyncTraceEntry *original = o2n_sync_trace_at(&h, 0);
    assert(original && original->generation == 0 &&
           original->status == O2N_SYNC_TR_LIST_WAIT_DEFERRED);

    /* The later insertion snapshots the actual producer generation, not the
       original wait's never-fenced state. */
    o2n_sync_trace_signal(&h, true, 5, &gen, 1, 2, 105, 0, O2N_SYNC_TR_SIGNAL_FLUSHED);
    o2n_sync_trace_wait(&h, true, 5, gen, 1, 2, 105, 2, 20, 0,
                        O2N_SYNC_TR_QUEUE_APPENDED, O2N_SYNC_TR_DEFERRED);
    original = o2n_sync_trace_at(&h, 0);
    const O2nSyncTraceEntry *deferred = o2n_sync_trace_at(&h, 2);
    assert(original->generation == 0 && deferred && deferred->generation == 2 &&
           deferred->producer_queue == 1 && deferred->producer_rec == 105 &&
           deferred->type == O2N_SYNC_TR_DEFERRED);

    /* A normal wait captures its producer at replay; later re-fencing marks
       target identity uncertain without rewriting the captured producer. */
    o2n_sync_trace_signal(&h, true, 5, &gen, 1, 1, 110, 4,
                          O2N_SYNC_TR_NOT_SUBMITTED);
    o2n_sync_trace_submitted(&h, true, 1, 4);
    const O2nSyncTraceEntry *producer_signal = o2n_sync_trace_at(&h, 3);
    assert(producer_signal && producer_signal->status == O2N_SYNC_TR_SUBMITTED);
    o2n_sync_trace_wait(&h, true, 5, gen, 1, 1, 110, 2, 21, 4,
                        O2N_SYNC_TR_NOT_SUBMITTED, O2N_SYNC_TR_WAIT);
    o2n_sync_trace_submitted(&h, true, 2, 4);
    const O2nSyncTraceEntry *sent = o2n_sync_trace_at(&h, 4);
    assert(sent && sent->status == O2N_SYNC_TR_SUBMITTED && sent->generation == 3);
    /* Simulate finalize/initialize of this slot: generation is intentionally
       retained so a new lifetime cannot alias the old producer. */
    o2n_sync_trace_signal(&h, true, 5, &gen, 2, 2, 7, 0,
                          O2N_SYNC_TR_SIGNAL_FLUSHED);
    sent = o2n_sync_trace_at(&h, 4);
    assert(gen == 4 && sent->reused && sent->producer_queue == 1 && sent->producer_rec == 110);

    /* The fixed history evicts only the oldest entries and keeps ordering. */
    for (uint32_t i = 0; i < 80; i++) {
        o2n_sync_trace_wait(&h, true, 9, 0, 0, 0, 0, 3, i, 0,
                            O2N_SYNC_TR_API_WAIT_PENDING, O2N_SYNC_TR_WAIT);
    }
    assert(o2n_sync_trace_count(&h) == O2N_SYNC_TRACE_CAPACITY);
    const O2nSyncTraceEntry *first = o2n_sync_trace_at(&h, 0);
    const O2nSyncTraceEntry *last = o2n_sync_trace_at(&h, O2N_SYNC_TRACE_CAPACITY - 1);
    assert(first && first->id == 23 && first->rec == 16);
    assert(last && last->id == 86 && last->rec == 79);
    assert(!o2n_sync_trace_at(&h, O2N_SYNC_TRACE_CAPACITY));
    O2nSyncTraceHistory cpu = {0};
    uint32_t cpu_gen = 1;
    O2nSyncTraceEntry *cpu_wait =
        o2n_sync_trace_wait(&cpu, true, 3, cpu_gen, 4, 2, 310, 0, 0, 0,
                            O2N_SYNC_TR_CPU_ACTIVE, O2N_SYNC_TR_CPU_WAIT);
    assert(cpu_wait && cpu_wait->generation == 1 && cpu_wait->producer_queue == 4 &&
           cpu_wait->producer_rec == 310 && cpu_wait->status == O2N_SYNC_TR_CPU_ACTIVE);
    cpu_wait->status = O2N_SYNC_TR_CPU_SIGNALED;
    o2n_sync_trace_signal(&cpu, true, 3, &cpu_gen, 4, 2, 311, 0,
                          O2N_SYNC_TR_SIGNAL_FLUSHED);
    /* The failure-report gate is sync_trace, not graphics diagnostics. Freeze
       before reporting callbacks can wrap the live history. */
    O2nSyncTraceSnapshot failure = {0};
    assert(o2n_sync_trace_capture_failure(&h, true, false, &failure));
    assert(failure.count == O2N_SYNC_TRACE_CAPACITY);
    uint32_t frozen_first_id = o2n_sync_trace_snapshot_at(&failure, 0)->id;
    for (uint32_t i = 0; i < O2N_SYNC_TRACE_CAPACITY + 8; i++) {
        o2n_sync_trace_wait(&h, true, 10, 0, 0, 0, 0, 1, i, 0,
                            O2N_SYNC_TR_API_WAIT_PENDING, O2N_SYNC_TR_WAIT);
    }
    assert(o2n_sync_trace_snapshot_at(&failure, 0)->id == frozen_first_id);
    assert(o2n_sync_trace_snapshot_at(&failure, O2N_SYNC_TRACE_CAPACITY - 1)->id == 86);
    assert(!o2n_sync_trace_capture_failure(&h, false, false, &failure));
    assert(failure.count == 0);
    return 0;
}
