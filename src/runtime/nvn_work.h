#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nvn_priv.h"

/* The work history a stall is in: the last NVN_WORK_N draws, dispatches and
 * program binds of every queue, with the shader keys bound at each stage, and
 * the uniform bank words they read, as written at replay. nvn_work_capture.c
 * fills it from the replay state; nvn_work.c keeps it and answers queries and
 * reports from it. Service thread only.
 *
 * A stuck list's records lie in the game's command memory, which it reuses
 * within a frame or two: the flight recorder then shows only the op of each
 * record (its payload is gone). These entries name what the GPU was actually
 * running, which is what places a hang in a shader. 4096 entries cover more
 * than the command ring holds ahead of the GPU. */
#define NVN_WORK_N 4096u
enum { NVN_WORK_DRAW = 1, NVN_WORK_DISPATCH, NVN_WORK_PROGRAM, NVN_WORK_PROGRAM_CS };

/* Up to two bound uniform buffers a draw/dispatch's shaders read, with the
   first eight words of each as bound: a count loop's bound (a small integer
   in a float slot reads as a bit pattern) or a bindless pool handle. Two in
   all, fragment first: a draw whose pixel shader already declares two game
   banks leaves the vertex stage's banks to the zero-page mask (the vertex
   count loops are switch-guarded, so their words are not needed there). */
#define NVN_WORK_UBO_N 2u
typedef struct {
    uint64_t rec;                      /* the queue's record index of the work */
    uint64_t key[DkStage_MaxGraphics]; /* graphics stages; a dispatch: key[0] */
    uint32_t queue;
    uint32_t kind;
    uint32_t zero_banks; /* banks 0..31 this work read from the zero page */
    uint32_t nubo;
    struct {
        uint8_t bank, stage, readable, pad;
        uint32_t w[8];
    } ubo[NVN_WORK_UBO_N];
} NvnWorkEntry;

/* Capture (nvn_work_capture.c): records the work q runs now. kind is
   NVN_WORK_DRAW, NVN_WORK_DISPATCH (ckey: the compute shader's key),
   NVN_WORK_PROGRAM or NVN_WORK_PROGRAM_CS (ckey: the compute key). */
void nvn_work_note(NvnQueueHost *q, uint32_t kind, uint64_t ckey);

/* Storage and queries (nvn_work.c). */

/* The slot the next entry is written to. The caller fills every field. */
NvnWorkEntry *nvn_work_next(void);

/* The keys record rec of queue qi had at replay: its program bind's, if the
   ring still holds it. False when it was not kept (the ring has gone past
   it). Never the program slot's current keys, which may be another program's
   by now. */
bool nvn_work_keys(uint32_t qi, uint64_t rec, char *d, size_t dsz);

/* Logs the work entries of queue qi in records lo..hi, oldest first. */
void nvn_work_dump(uint32_t qi, uint64_t lo, uint64_t hi);
