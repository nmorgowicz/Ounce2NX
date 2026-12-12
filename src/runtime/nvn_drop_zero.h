#pragma once

/* The all-zero chunks of lazy memory wholly inside [addr, addr + size) that
   o2n_nvn_drop_zero gives back: each whole chunk that is mapped and reads
   all zero is dropped, and its bytes counted. The game's threads are paused
   around the call (o2n_nvn_drop_zero), so a chunk that reads zero is not
   written between the read and the unmap. Returns the bytes given back.
   Shared with the host test (tests/nvn_drop_zero.c), which supplies its own
   o2n_safe_all_zero and o2n_commit_svc_unmap. */

#include <stdint.h>

#include "o2n/commit.h"

uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t size);

static inline uint64_t o2n_nvn_drop_zero_scan(O2nCommit *c, uint64_t addr, uint64_t size)
{
    uint64_t chunk = 1ull << c->shift, got = 0;
    for (uint64_t a = (addr + chunk - 1) & ~(chunk - 1); a + chunk <= addr + size; a += chunk) {
        if (!o2n_commit_inside(c, a) || !o2n_commit_mapped(c, a) ||
            o2n_safe_all_zero((const void *)(uintptr_t)a, chunk) != 1) {
            continue;
        }
        if (o2n_commit_drop(c, a, o2n_commit_svc_unmap) == 0) {
            got += chunk;
        }
    }
    return got;
}
