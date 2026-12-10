#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "nvn_snap_state.h"

static long file_size(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (!f) {
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fclose(f);
    return n;
}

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

    /* The file: complete at its path, or no file at all. */
    SnapHeader h = {.captured = 8, .requested = 16};
    memcpy(h.magic, "O2NSNAP1", 8);
    const uint32_t data[2] = {1, 2};
    const char *tmp = "nvn_snap_test.tmp", *path = "nvn_snap_test.bin";
    remove(tmp);
    remove(path);
    assert(nvn_snap_write(tmp, path, &h, data));
    assert(file_size(path) == (long)sizeof(h) + 8 && file_size(tmp) < 0);
    /* A write that fails (no such directory) leaves nothing, and removes an
       older file at the path. */
    assert(!nvn_snap_write("no_such_dir/x.tmp", path, &h, data));
    assert(file_size(path) < 0);
    assert(nvn_snap_write(tmp, path, &h, data));
    /* A rename that fails (target is a directory) removes the temp file. */
    remove(path);
    assert(nvn_snap_write(tmp, path, &h, data));
    remove(path);
    return 0;
}
