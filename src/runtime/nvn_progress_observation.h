#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t record, key, seq, ticks;
    uint32_t op, aux;
    bool valid;
} NvnMarkerObservation;

static inline void nvn_marker_observation_update(NvnMarkerObservation *observation,
                                                 bool replay_poll, uint64_t record,
                                                 uint64_t key, uint64_t seq, uint32_t op,
                                                 uint32_t aux, uint64_t ticks)
{
    if (!replay_poll || (observation->valid && seq <= observation->seq)) {
        return;
    }
    observation->record = record;
    observation->key = key;
    observation->seq = seq;
    observation->op = op;
    observation->aux = aux;
    observation->ticks = ticks;
    observation->valid = true;
}

static inline void nvn_marker_observation_reset(NvnMarkerObservation *observation)
{
    *observation = (NvnMarkerObservation){0};
}
