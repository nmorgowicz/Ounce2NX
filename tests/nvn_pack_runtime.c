/* Host check: cc -std=c11 -Iinclude tests/nvn_pack_runtime.c \
 *   src/runtime/nvn_pack_runtime.c src/common/log.c src/common/util.c
 *
 * The shader pack's read path (src/runtime/nvn_pack_runtime.c): the index
 * lookup, the entry read at its offset through both handles, and the
 * failures when the part is not open or the offset is past the file (the
 * pack read failures of a run whose card reads fail). Each run uses its own
 * fresh fixture folder, so a stale file from an earlier run cannot be read. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <direct.h>

#include "o2n/nvn_pack.h"
#include "nvn_pack_runtime.h"

#define KEY_A 0x1111111111111111ull
#define KEY_B 0x2222222222222222ull

/* header(16) + index(32) + a(16) + b(16): entry A at 48, entry B at 64. */
static void write_pack(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, O2N_PACK_NAME);
    FILE *f = fopen(path, "wb");
    assert(f);
    O2nPackHeader h = {.magic = {'O', '2', 'N', 'S', 'H', 'P', 'K', '1'}, .count = 2};
    assert(fwrite(&h, sizeof(h), 1, f) == 1);
    O2nPackIndex ix[2] = {{KEY_A, 80, 16}, {KEY_B, 96, 16}};
    assert(fwrite(ix, sizeof(ix), 2, f) == 2);
    uint8_t a[16], b[16];
    memset(a, 0xA1, sizeof(a));
    memset(b, 0xB2, sizeof(b));
    assert(fwrite(a, 1, sizeof(a), f) == sizeof(a));
    assert(fwrite(b, 1, sizeof(b), f) == sizeof(b));
    assert(ftell(f) == 112); /* header 16 + index 32 + a 16 + b 16 + pad 32 */
    fclose(f);
}

int main(void)
{
    char dir[64];
    snprintf(dir, sizeof(dir), ".tmp/packrt%ld", (long)time(NULL));
    assert(_mkdir(dir) == 0);
    write_pack(dir);

    o2n_pack_runtime_open(dir, 0x1a000);
    assert(o2n_pack_runtime_count() == 1);
    assert(o2n_pack_runtime_gfx_scratch() == 0x1a000);

    uint32_t part = 99;
    const O2nPackIndex *e = o2n_pack_runtime_find(KEY_A, &part);
    assert(e && part == 0 && e->size == 16 && e->off == 80);
    const O2nPackIndex *e2 = o2n_pack_runtime_find(KEY_B, &part);
    assert(e2 && part == 0 && e2->off == 96);
    assert(!o2n_pack_runtime_find(0x3333333333333333ull, &part));

    uint8_t buf[16], want[16];
    memset(want, 0xA1, sizeof(want));
    assert(o2n_pack_runtime_read(part, e->off, buf, sizeof(buf), false));
    assert(memcmp(buf, want, sizeof(want)) == 0);

    /* The prefetch handle reads the same bytes through its own FILE. */
    assert(o2n_pack_runtime_read(part, e->off, buf, sizeof(buf), true));
    assert(memcmp(buf, want, sizeof(want)) == 0);

    /* A part past the opened ones and an offset past the file fail (and
       are noted, not crashed); the good read still works after. */
    assert(!o2n_pack_runtime_read(1, e->off, buf, sizeof(buf), false));
    assert(!o2n_pack_runtime_read(part, 0x100000, buf, sizeof(buf), false));
    assert(o2n_pack_runtime_read(part, e->off, buf, sizeof(buf), false));
    assert(memcmp(buf, want, sizeof(want)) == 0);


    char rm[512];
    snprintf(rm, sizeof(rm), "%s/%s", dir, O2N_PACK_NAME);
    remove(rm);
    _rmdir(dir);
    puts("nvn_pack_runtime: ok");
    return 0;
}
