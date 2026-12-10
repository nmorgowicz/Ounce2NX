#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nvn_priv.h"

/* GPU stalls and failed channels (nvn_stall.c). Service thread only.
 *
 * A stall is reported once per GPU progress point and a channel failure
 * once: the state below is reset per queue slot when a queue is made
 * (nvn_dk.c queue_init) and set by the ring wait in nvn_dk.c too. */
extern bool g_gpu_stuck_reported[NVN_MAX_QUEUES];
extern bool g_chan_fail_reported[NVN_MAX_QUEUES];
extern int64_t g_gpu_stuck_prog[NVN_MAX_QUEUES];
/* The newest list the GPU had passed at the last check, and when it last
   changed (gpu_progress_check). */
extern uint64_t g_gpu_move_tick[NVN_MAX_QUEUES];
extern int64_t g_gpu_move_seq[NVN_MAX_QUEUES];

/* Whether dq's GPU channel has signalled its error event, without clearing
   it (deko3d reads it only when a kickoff fails). */
bool gpu_channel_signalled(DkQueue dq);

/* Asks dq's channel watchdog for a longer timeout than the driver's
   default; slot names the queue in the log. */
void channel_watchdog_set(DkQueue dq, uint32_t slot);

/* Reads and decodes why the GPU channel of deko3d queue dq failed; who
   names the queue in the log. */
void gpu_channel_log(const char *who, DkQueue dq);

/* What GPU address addr belongs to (a texture, an image mapping, a pool
   block, or what was there before), as text into out. */
void gpu_addr_describe(uint64_t addr, char *out, size_t outsz);

/* Freeze and persist the opt-in sync history on the first failure, before
   fault reporting can replay work and overwrite the bounded history. */
void nvn_sync_trace_failure_report(void);

/* Every queue whose channel is in its error state, once each: its channel's
   details, the last record replayed, and a stall report of all queues. */
void gpu_error_report(void);

/* Before each submit of q (its records from rec_lo): whether the channel
   has signalled an error; the first submit that sees it brackets the work
   that failed. */
void gpu_error_poll(NvnQueueHost *q, uint64_t rec_lo);

/* A queue stuck or failed: its outstanding work, once per GPU progress
   point. True when it wrote the report. */
bool gpu_stuck_report(uint32_t qi, const char *why);

/* gpu_stuck_report for every queue that may hold work the GPU is not
   finishing. */
void gpu_stuck_report_all(const char *why);

/* One line per other queue with sent work the GPU has not passed. */
void gpu_peer_summary(uint32_t skip_qi, const char *why);

/* The game waits for a sync: reports a queue whose lists have not moved for
   a second (four times a second at most). */
void gpu_progress_check(void);
