#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "nvn_snap_state.h"

int main(void)
{
    /* Bytes: never past the bound size, whole words. */
    assert(nvn_snap_bytes(21504, 21504) == 21504);
    assert(nvn_snap_bytes(65536, 21504) == 21504);
    assert(nvn_snap_bytes(1000, 21504) == 1000);
    assert(nvn_snap_bytes(1002, 21504) == 1000);
    assert(nvn_snap_bytes(3, 64) == 0);
    assert(nvn_snap_bytes(0, 64) == 0);

    /* A passed fence counts only with no queue error before or after it. */
    assert(nvn_snap_verdict(false, false, false) == SNAP_PENDING);
    assert(nvn_snap_verdict(false, true, false) == SNAP_COMPLETE);
    assert(nvn_snap_verdict(true, true, false) == SNAP_QUEUE_ERROR);
    assert(nvn_snap_verdict(true, false, false) == SNAP_QUEUE_ERROR);
    assert(nvn_snap_verdict(false, true, true) == SNAP_QUEUE_ERROR);

    /* Fence progress on a failed queue cannot release staging; teardown can. */
    assert(nvn_snap_gpu_lifetime(false, false, false) == SNAP_GPU_ACTIVE);
    assert(nvn_snap_gpu_lifetime(false, true, false) == SNAP_GPU_ABANDONED);
    assert(nvn_snap_gpu_lifetime(false, true, true) == SNAP_GPU_ABANDONED);
    assert(nvn_snap_gpu_lifetime(false, false, true) == SNAP_GPU_RETIRED);
    assert(nvn_snap_gpu_lifetime(true, true, false) == SNAP_GPU_RETIRED);
    return 0;
}
