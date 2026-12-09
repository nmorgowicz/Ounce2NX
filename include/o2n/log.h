#pragma once

/*
 * Leveled logger backed by a lock-free ring buffer.
 *
 * Any thread may log, including game threads inside the SVC gate: the writer
 * reserves a slot with one atomic add and never blocks or allocates. A single
 * consumer (the launcher's main thread) drains the ring to a file. If writers
 * lap the consumer, the oldest lines are dropped and counted.
 */

#include <stddef.h>
#include <stdint.h>

typedef enum {
    O2N_LOG_OFF = -1, /* no line passes; the runtime writes no log files */
    O2N_LOG_ERROR = 0,
    O2N_LOG_INFO = 1,
    O2N_LOG_DEBUG = 2,
    O2N_LOG_TRACE = 3,
} O2nLogLevel;

#define O2N_LOG_LINE_MAX 240

void o2n_log_set_level(int level);
int o2n_log_get_level(void);

void o2n_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* A line longer than O2N_LOG_LINE_MAX (up to O2N_LOG_LONG_MAX), committed
   as several: each piece ends after the last ", " or "; " that fits (else
   at the limit), and the later ones start with the first one's tag (its
   text up to the first ": ", if short) and two spaces. Its buffer is on the
   stack: runtime threads only, not game threads. */
#define O2N_LOG_LONG_MAX 1024
void o2n_log_long(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void o2n_log_raw(const char *text, size_t len);

typedef void (*O2nLogSink)(void *ctx, const char *line, size_t len);

/* Single consumer. Returns the number of lines passed to the sink. */
size_t o2n_log_drain(O2nLogSink sink, void *ctx);

/* Copies up to n of the newest committed lines, oldest first, into out
   (n strings of cols bytes each, cut to cols - 1 and NUL-terminated),
   without consuming them: drained lines count too. A line being written at
   that moment is skipped. Any thread. Returns the number of lines. */
size_t o2n_log_recent(char *out, size_t cols, size_t n);
uint64_t o2n_log_dropped(void);

#define O2N_ERR(...) o2n_log(O2N_LOG_ERROR, __VA_ARGS__)
#define O2N_INFO(...) o2n_log(O2N_LOG_INFO, __VA_ARGS__)
#define O2N_INFO_LONG(...) o2n_log_long(O2N_LOG_INFO, __VA_ARGS__)
#define O2N_ERR_LONG(...) o2n_log_long(O2N_LOG_ERROR, __VA_ARGS__)
#define O2N_DEBUG(...) o2n_log(O2N_LOG_DEBUG, __VA_ARGS__)
#define O2N_TRACE(...) o2n_log(O2N_LOG_TRACE, __VA_ARGS__)
