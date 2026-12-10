#include <assert.h>
#include <stdint.h>

#include "nvn_progress_observation.h"

int main(void)
{
    NvnMarkerObservation o = {0};

    /* No replay-time poll leaves the observation unavailable. */
    nvn_marker_observation_update(&o, false, 10, 0xaaa, 1, 0, 0, 100);
    assert(!o.valid);

    /* Ordinary replay retains the newest successful marker's identity/time. */
    nvn_marker_observation_update(&o, true, 20, 0xbbb, 2, 3, 4, 200);
    assert(o.valid && o.record == 20 && o.key == 0xbbb && o.seq == 2);
    assert(o.op == 3 && o.aux == 4 && o.ticks == 200);

    /* Fault/report-time polling is not attributed to replay. */
    nvn_marker_observation_update(&o, false, 30, 0xccc, 3, 5, 6, 300);
    assert(o.record == 20 && o.key == 0xbbb && o.seq == 2 && o.ticks == 200);

    /* A late poll of an older marker cannot overwrite the newest replay result. */
    nvn_marker_observation_update(&o, true, 15, 0xddd, 1, 7, 8, 400);
    assert(o.record == 20 && o.key == 0xbbb && o.seq == 2 && o.ticks == 200);

    /* Queue-slot reuse clears the prior lifetime's observation. */
    nvn_marker_observation_reset(&o);
    assert(!o.valid);
    return 0;
}
