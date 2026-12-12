/* Host check: cc -std=c11 -Iinclude tests/nvn_drop_zero.c src/common/commit.c */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "o2n/commit.h"

#define CHUNK 4096u
#define NCH 16u
static _Alignas(CHUNK) uint8_t mem[NCH * CHUNK];
static uint64_t bitmap[(NCH + 63) / 64];
static bool fail_drop, fail_read;
static uint32_t drops;

static uint32_t fake_map(uint64_t addr, uint64_t size)
{
    assert(addr >= (uint64_t)(uintptr_t)mem);
    assert(addr + size <= (uint64_t)(uintptr_t)mem + sizeof(mem));
    return 0;
}

uint32_t o2n_commit_svc_unmap(uint64_t addr, uint64_t size)
{
    (void)addr;
    assert(size == CHUNK);
    drops++;
    return fail_drop ? 1 : 0;
}

int o2n_safe_all_zero(const void *p, size_t n)
{
    if (fail_read) {
        return -1;
    }
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) {
        if (b[i]) {
            return 0;
        }
    }
    return 1;
}

#include "../src/runtime/nvn_drop_zero.h"

int main(void)
{
    O2nCommit c;
    memset(&c, 0, sizeof(c));
    assert(o2n_commit_init(&c, (uint64_t)(uintptr_t)mem, sizeof(mem), 12, bitmap, fake_map));
    __atomic_store_n(&c.limit, sizeof(mem), __ATOMIC_RELEASE);
    uint64_t base = (uint64_t)(uintptr_t)mem;
    assert(o2n_commit_range(&c, base, sizeof(mem)) == 0);

    /* Only whole chunks inside the requested range are eligible. */
    assert(o2n_nvn_drop_zero_scan(&c, base + 1, 3 * CHUNK - 2) == CHUNK);
    assert(o2n_commit_mapped(&c, base));
    assert(!o2n_commit_mapped(&c, base + CHUNK));
    assert(o2n_commit_mapped(&c, base + 2 * CHUNK));
    assert(o2n_nvn_drop_zero_scan(&c, base, 0) == 0);
    assert(o2n_nvn_drop_zero_scan(&c, base + sizeof(mem), CHUNK) == 0);

    mem[3 * CHUNK] = 1;
    assert(o2n_nvn_drop_zero_scan(&c, base + 2 * CHUNK, 3 * CHUNK) == 2 * CHUNK);
    assert(o2n_commit_mapped(&c, base + 3 * CHUNK));
    uint32_t before = drops;
    assert(o2n_nvn_drop_zero_scan(&c, base + 2 * CHUNK, CHUNK) == 0);
    assert(drops == before);

    /* A failed read or unmap cannot change mapped-page accounting. */
    fail_read = true;
    assert(o2n_nvn_drop_zero_scan(&c, base + 5 * CHUNK, CHUNK) == 0);
    assert(o2n_commit_mapped(&c, base + 5 * CHUNK));
    fail_read = false;
    fail_drop = true;
    assert(o2n_nvn_drop_zero_scan(&c, base + 5 * CHUNK, CHUNK) == 0);
    assert(o2n_commit_mapped(&c, base + 5 * CHUNK));
    fail_drop = false;
    assert(o2n_nvn_drop_zero_scan(&c, base + 5 * CHUNK, CHUNK) == CHUNK);
    assert(!o2n_commit_mapped(&c, base + 5 * CHUNK));
    return 0;
}
