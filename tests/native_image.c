/* Host check: cc -std=c11 -Iinclude tests/native_image.c src/common/native_image.c */
#include <assert.h>
#include <stddef.h>
#include <threads.h>
#include "o2n/native_image.h"

void o2n_spin_yield(void) { thrd_yield(); }

int main(void)
{
    static _Alignas(4096) unsigned char pixels[8192];
    O2nNiImage pool = {.kind = O2N_NI_RGBA8, .count = 2, .width = 32,
        .height = 32, .stride = 128, .image_size = 4096, .mem = pixels};
    uint32_t base = o2n_ni_alloc(pool.count), index;
    O2nNiImage image;
    assert(o2n_ni_register(base, &pool, &pool));
    assert(!o2n_ni_register(base + 1, &pool, &image));
    assert(o2n_ni_lookup(base + 1, &index, &image));
    assert(index == 1 && image.mem == pixels + 4096 && image.stride == 128);
    o2n_ni_unregister(base, &image);
    assert(o2n_ni_lookup(base, NULL, &image) && image.mem == pixels);
    o2n_ni_unregister(base, &pool);
    assert(!o2n_ni_lookup(base + 1, NULL, &image));
    pool.image_size--;
    assert(!o2n_ni_register(base, &pool, &pool));
    pool.image_size = UINT64_MAX;
    assert(!o2n_ni_register(base, &pool, &pool));
    pool.kind = O2N_NI_NV12;
    pool.width = 31;
    pool.stride = 32;
    pool.chroma_stride = 31;
    pool.image_size = 4096;
    assert(!o2n_ni_register(base, &pool, &pool));
    pool.chroma_stride = 32;
    assert(o2n_ni_register(base, &pool, &pool));
    assert(o2n_ni_alloc(1) >= base + pool.count);
    return 0;
}
