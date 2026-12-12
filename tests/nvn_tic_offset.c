/* Host check: cc -std=gnu11 -Iinclude -I/opt/devkitpro/libnx/include tests/nvn_tic_offset.c
   src/common/nvn_fmt.c

   Views of a cube map's later faces: the descriptor moves by the face index
   times deko3d's layer stride, which the runtime takes from a layout in the
   format's generic twin (o2n_dk_layer_twin). The layout sizes below follow
   deko3d 0.5.0's dk_image.cpp (calcLevelOffset, alignLayerSize, the big
   page rounding of special memory kinds) for 2D-per-layer images with one
   layer per face: what the twin must leave unchanged is the stride, and
   what it must remove is the rounding. */
#include <assert.h>
#include <deko3d.h>
#include <stdbool.h>
#include <stdint.h>

#include "o2n/nvn_abi.h"
#include "o2n/nvn_fmt.h"

#define BIG_PAGE 0x10000u

static uint32_t tile_adjust(uint32_t shift, uint32_t unit, uint32_t dim)
{
    if (!shift) {
        return 0;
    }
    uint32_t x = unit << (shift - 1);
    if (x >= dim) {
        while (--shift) {
            x >>= 1;
            if (x < dim) {
                break;
            }
        }
    }
    return shift;
}

static uint32_t mip(uint32_t n, uint32_t level)
{
    n >>= level;
    return n ? n : 1;
}

/* One face's bytes: all its levels, then aligned as a layer of 6. */
static uint64_t model_stride(uint32_t dk, uint32_t w, uint32_t h, uint32_t levels, uint32_t tile_h)
{
    uint32_t bw, bh, bpb = o2n_dk_format_block(dk, &bw, &bh);
    assert(bpb);
    uint64_t size = 0;
    for (uint32_t i = 0; i < levels; i++) {
        uint32_t lw = (mip(w, i) + bw - 1) / bw, lh = (mip(h, i) + bh - 1) / bh;
        uint32_t th = tile_adjust(tile_h, 8, lh);
        uint64_t tiles_x = (lw * bpb + 63) / 64;
        uint64_t tiles_y = (((lh + 7) / 8) + (1u << th) - 1) >> th;
        size += tiles_x * tiles_y << (9 + th);
    }
    uint32_t rows = (h + bh - 1) / bh, th = tile_h;
    while (th && rows <= (8u << (th - 1))) {
        th--;
    }
    uint64_t g = size >> (9 + th);
    return g << (9 + th) == size ? size : (g + 1) << (9 + th);
}

static bool depth_kind(uint32_t dk)
{
    return dk == DkImageFormat_S8 || dk == DkImageFormat_Z16 || dk == DkImageFormat_Z24X8 ||
           dk == DkImageFormat_ZF32 || dk == DkImageFormat_Z24S8 ||
           dk == DkImageFormat_ZF32_X24S8;
}

/* The whole cube's size deko3d reports. */
static uint64_t model_size(uint32_t dk, uint32_t w, uint32_t h, uint32_t levels, uint32_t tile_h)
{
    uint64_t s = 6 * model_stride(dk, w, h, levels, tile_h);
    return depth_kind(dk) ? (s + BIG_PAGE - 1) & ~(uint64_t)(BIG_PAGE - 1) : s;
}

static uint64_t twin_stride(uint32_t dk, uint32_t w, uint32_t h, uint32_t levels, uint32_t tile_h)
{
    uint64_t s = model_size(o2n_dk_layer_twin(dk), w, h, levels, tile_h);
    assert(s % 6 == 0);
    return s / 6;
}

static uint64_t tic_address(const uint32_t t[8])
{
    return (uint64_t)(t[2] & 0xFFFFu) << 32 | t[1];
}

/* Each face's descriptor starts that many strides past face 0. */
static void check_faces(uint32_t target, uint64_t stride, bool moves)
{
    for (uint32_t face = 0; face < 6; face++) {
        uint32_t t[8] = {0, 0xF0000000u, 3u << 21 | 0x5u, 0, 0, 0, 0, 0};
        uint64_t off = o2n_nvn_face_offset(target, face, stride);
        assert(off == (moves ? face * stride : 0));
        assert(!off || o2n_nvn_tic_add_offset(t, off));
        assert(tic_address(t) == 0x5F0000000ull + off);
    }
}

int main(void)
{
    /* Every format's twin has its blocks and the generic kind. */
    for (uint32_t dk = 1; dk < DkImageFormat_Count; dk++) {
        uint32_t bw, bh, tw, th;
        uint32_t b = o2n_dk_format_block(dk, &bw, &bh);
        if (!b) {
            continue;
        }
        uint32_t twin = o2n_dk_layer_twin(dk);
        assert(o2n_dk_format_block(twin, &tw, &th) == b && tw == bw && th == bh);
        assert(!depth_kind(twin));
        assert(depth_kind(dk) || twin == dk);
    }

    /* A rounded depth cube (96x96 Z16, one level, 16-GOB blocks): the
       whole size, 6 x 24 KiB rounded to 192 KiB, divides by 6 into a wrong
       32 KiB; the twin gives the 24 KiB faces lie apart. */
    assert(model_stride(DkImageFormat_Z16, 96, 96, 1, 4) == 24576);
    assert(model_size(DkImageFormat_Z16, 96, 96, 1, 4) == 196608);
    assert(twin_stride(DkImageFormat_Z16, 96, 96, 1, 4) == 24576);
    check_faces(NVN_TARGET_CUBEMAP, twin_stride(DkImageFormat_Z16, 96, 96, 1, 4), true);
    assert(o2n_nvn_face_offset(NVN_TARGET_CUBEMAP, 1, 196608 / 6) != 24576);

    /* Other depth formats, rounded or not. */
    assert(twin_stride(DkImageFormat_ZF32_X24S8, 48, 48, 1, 3) ==
           model_stride(DkImageFormat_ZF32_X24S8, 48, 48, 1, 3));
    assert(twin_stride(DkImageFormat_Z24S8, 512, 512, 1, 4) == 0x100000);

    /* A mipmapped R11G11B10F probe (128x128, 5 levels): a face is its whole
       chain, so a view of level 2 of face 3 starts 3 faces on (the TIC's
       first level picks level 2 inside that face). */
    uint64_t probe = twin_stride(DkImageFormat_RG11B10_Float, 128, 128, 5, 4);
    assert(probe == model_stride(DkImageFormat_RG11B10_Float, 128, 128, 5, 4));
    assert(probe > 128 * 128 * 4);
    check_faces(NVN_TARGET_CUBEMAP, probe, true);

    /* A block-compressed cube (BC7, 64x64, 7 levels, 4x4 texel blocks). */
    uint64_t bc = twin_stride(DkImageFormat_RGBA_BC7_Unorm, 64, 64, 7, 1);
    assert(bc == model_stride(DkImageFormat_RGBA_BC7_Unorm, 64, 64, 7, 1));
    check_faces(NVN_TARGET_CUBEMAP, bc, true);

    /* deko3d moves views of array images itself: no second move. */
    check_faces(NVN_TARGET_CUBEMAP_ARRAY, probe, false);
    check_faces(NVN_TARGET_2D_ARRAY, probe, false);
    assert(o2n_nvn_face_offset(NVN_TARGET_CUBEMAP, 6, probe) == 0);
    assert(o2n_nvn_face_offset(NVN_TARGET_CUBEMAP, 3, 0) == 0);

    /* The address carries into the high word; other descriptors stay. */
    uint32_t t[8] = {0x11, 0xF0000000u, 3u << 21 | 0x1Fu << 16 | 0x5u, 0, 0x3F, 0x7F, 0, 0};
    uint32_t keep2 = t[2] & ~0xFFFFu;
    assert(o2n_nvn_tic_add_offset(t, 0x20084000u));
    assert(t[1] == 0x10084000u && (t[2] & 0xFFFFu) == 0x6u && (t[2] & ~0xFFFFu) == keep2);
    assert(t[0] == 0x11 && t[4] == 0x3F && t[5] == 0x7F);
    uint32_t p[8] = {0, 0x1000u, 2u << 21 | 0x5u, 0, 0, 0, 0, 0};
    assert(!o2n_nvn_tic_add_offset(p, 0x1000) && p[1] == 0x1000u && p[2] == (2u << 21 | 0x5u));
    uint32_t h[8] = {0, 0xFFFFF000u, 4u << 21 | 0xFFFFu, 0, 0, 0, 0, 0};
    assert(!o2n_nvn_tic_add_offset(h, 0x1000) && h[1] == 0xFFFFF000u);
    assert(o2n_nvn_tic_add_offset(h, 0xFFF) && h[1] == 0xFFFFFFFFu);
    return 0;
}
