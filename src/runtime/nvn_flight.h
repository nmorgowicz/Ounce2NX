#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nvn_priv.h"

/* Record text and the flight recorder (nvn_flight.c). Service thread only.
 *
 * Record text: one replayed record's op name and main values, as the frame
 * capture, the draw dump and the stall reports log them.
 *
 * The flight recorder: the last FR_N records replayed on each of the first
 * FR_QUEUES queues, formatted only when dumped: when a queue's GPU channel is
 * first seen failed (the work that failed is in the submit before), at the
 * first stall report and by the highlight capture. Only when the log takes
 * info lines (RX_FR): the dumps are info lines. 16 bytes a record (4 a cache
 * line): where the record lies in the game's command memory, its op, size and
 * first payload word. A dump reads the payload there, if that memory still
 * holds the same record. The 64-byte entries before, with a copy of the first
 * 52 payload bytes, made each record 8 to 9% slower in one title's match and
 * 2% in another title's play (without the walk's prefetch). fr_put is inline
 * here so the replay loop keeps it inlined. */
#define FR_QUEUES 4u
#define FR_N 32768u /* a power of two; the GPU can be ten lists (17600 records) behind */
#define FR_FAULT_MAX 24000u /* records dumped from the first one the GPU had not finished */
#define FR_DUMP_MAX 1600u
#define FR_ADDR_MASK ((1ull << 48) - 1)
typedef struct {
    uint64_t at_op; /* the payload's address, the op in the top 16 bits */
    uint16_t size;  /* the payload's size (at most O2N_NVN_REC_MAX - 8) */
    uint16_t index; /* the record's index, low 16 bits */
    uint32_t w0;    /* the first payload word (0 for no payload) */
} FrEntry;
_Static_assert(sizeof(FrEntry) == 16, "flight recorder entry");
_Static_assert(O2N_NVN_REC_MAX - 8 <= 0xFFFF, "flight recorder payload size");
extern FrEntry g_fr[FR_QUEUES][FR_N];

static inline void fr_put(const NvnQueueHost *q, uint32_t op, const void *pl, uint32_t size)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    if (qi >= FR_QUEUES) {
        return;
    }
    FrEntry *e = &g_fr[qi][q->records & (FR_N - 1)];
    e->at_op = ((uint64_t)(uintptr_t)pl & FR_ADDR_MASK) | (uint64_t)op << 48;
    e->size = (uint16_t)size;
    e->index = (uint16_t)q->records;
    e->w0 = size ? *(const uint32_t *)pl : 0;
}

/* Record i of queue qi: its op, payload size and up to cap payload bytes
   into buf (*kept of them). 0: not kept (the ring has gone past it or never
   held it), 1: kept, 2: op and size only, the game has reused that command
   memory since (the record there differs or is gone). */
int fr_get(uint32_t qi, uint64_t i, uint32_t *op, uint32_t *size, uint8_t *buf, uint32_t cap,
           uint32_t *kept);

/* Logs the recorded records lo..hi of queue qi (those still in the ring),
   at most max of them (the tail); writes: without the records that only set
   state. */
void fr_dump_range(uint32_t qi, uint64_t lo, uint64_t hi, const char *why, uint32_t max,
                   bool writes);

/* Records lo..hi of queue qi, at most FR_DUMP_MAX. */
void fr_dump(uint32_t qi, uint64_t lo, uint64_t hi, const char *why);

/* A GPU fault: the last 4096 records up to hi, without the state-only ones. */
void fr_dump_writes(uint32_t qi, uint64_t hi, const char *why);

/* The op names, by OP_ value (NULL: none). */
extern const char *const k_op_name[OP_COUNT];

/* One record's main values, as text into d. */
void cap_format(char *d, size_t dsz, uint32_t op, const void *pl, uint32_t size);
