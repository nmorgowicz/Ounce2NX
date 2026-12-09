#include "o2n/yuv.h"

#include <string.h>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define YUV_NEON 1
#else
#define YUV_NEON 0
#endif

/* --- key frame headers ------------------------------------------------------ */

typedef struct {
    const uint8_t *p;
    size_t n, bit;
    bool bad;
} Bits;

static uint32_t rb(Bits *b, int k)
{
    uint32_t v = 0;
    for (int i = 0; i < k; i++, b->bit++) {
        if ((b->bit >> 3) >= b->n) {
            b->bad = true;
            return 0;
        }
        v = v << 1 | ((b->p[b->bit >> 3] >> (7 - (b->bit & 7))) & 1u);
    }
    return v;
}

/* VP9 spec 6.2: frame_marker, profile, show_existing_frame, frame_type,
   show_frame, error_resilient_mode, sync code, color_config, frame_size. */
bool o2n_vp9_frame_size(const uint8_t *p, size_t n, int *w, int *h)
{
    Bits b = {p, n, 0, false};
    if (!p || rb(&b, 2) != 2) {
        return false;
    }
    uint32_t lo = rb(&b, 1), hi = rb(&b, 1), prof = hi << 1 | lo;
    if (prof == 3) {
        rb(&b, 1); /* reserved zero */
    }
    if (rb(&b, 1)) {
        return false; /* show_existing_frame */
    }
    if (rb(&b, 1) != 0) {
        return false; /* not a key frame */
    }
    rb(&b, 2); /* show_frame, error_resilient_mode */
    if (rb(&b, 24) != 0x498342) {
        return false;
    }
    if (prof >= 2) {
        rb(&b, 1); /* ten_or_twelve_bit */
    }
    if (rb(&b, 3) != 7) { /* color_space != CS_RGB */
        rb(&b, 1);        /* color_range */
        if (prof == 1 || prof == 3) {
            rb(&b, 3); /* subsampling_x, subsampling_y, reserved */
        }
    } else if (prof == 1 || prof == 3) {
        rb(&b, 1);
    }
    uint32_t fw = rb(&b, 16) + 1, fh = rb(&b, 16) + 1;
    if (b.bad) {
        return false;
    }
    *w = (int)fw;
    *h = (int)fh;
    return true;
}

/* RFC 6386 9.1: a key frame's 3-byte tag, the start code, then 14-bit
   width and height. */
bool o2n_vp8_frame_size(const uint8_t *p, size_t n, int *w, int *h)
{
    if (!p || n < 10 || (p[0] & 1) || p[3] != 0x9d || p[4] != 0x01 || p[5] != 0x2a) {
        return false;
    }
    int x = (p[6] | p[7] << 8) & 0x3fff, y = (p[8] | p[9] << 8) & 0x3fff;
    if (!x || !y) {
        return false;
    }
    *w = x;
    *h = y;
    return true;
}

size_t o2n_nv12_size(int w, int h)
{
    return w > 0 && h > 0 ? (size_t)w * (size_t)h * 3 / 2 : 0;
}

/* --- I420 to NV12 --------------------------------------------------------------- */

static void nv12_pad(uint8_t *dst, int w, int h, int cw, int ch)
{
    if (cw < w || ch < h) {
        memset(dst, 16, (size_t)w * (size_t)h);
        memset(dst + (size_t)w * (size_t)h, 128, (size_t)w * (size_t)(h / 2));
    }
}

static void i420_to_nv12(const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v,
                         int vs, int pw, int ph, uint8_t *dst, int w, int h, bool fast)
{
    int cw = pw < w ? pw : w, ch = ph < h ? ph : h;
    nv12_pad(dst, w, h, cw, ch);
    for (int r = 0; r < ch; r++) {
        memcpy(dst + (size_t)r * (size_t)w, y + (size_t)r * (size_t)ys, (size_t)cw);
    }
    int cw2 = (cw + 1) / 2, ch2 = (ch + 1) / 2;
    for (int r = 0; r < ch2 && r < h / 2; r++) {
        const uint8_t *pu = u + (size_t)r * (size_t)us, *pv = v + (size_t)r * (size_t)vs;
        uint8_t *o = dst + (size_t)w * (size_t)h + (size_t)r * (size_t)w;
        int x = 0;
#if YUV_NEON
        if (fast) {
            /* Never past this chroma row. */
            for (; x + 16 <= cw2 && 2 * x + 32 <= w; x += 16) {
                uint8x16x2_t t = {{vld1q_u8(pu + x), vld1q_u8(pv + x)}};
                vst2q_u8(o + 2 * x, t);
            }
        }
#else
        (void)fast;
#endif
        for (; x < cw2 && 2 * x + 1 < w; x++) {
            o[2 * x] = pu[x];
            o[2 * x + 1] = pv[x];
        }
    }
}

void o2n_i420_to_nv12(const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v,
                      int vs, int pw, int ph, uint8_t *dst, int w, int h)
{
    i420_to_nv12(y, ys, u, us, v, vs, pw, ph, dst, w, h, true);
}

void o2n_i420_to_nv12_c(const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v,
                        int vs, int pw, int ph, uint8_t *dst, int w, int h)
{
    i420_to_nv12(y, ys, u, us, v, vs, pw, ph, dst, w, h, false);
}

/* --- NV12 to RGBA ------------------------------------------------------------------ */

/* Q13 fixed point: luma scale, then V→R, U→G, V→G, U→B. Video range scales
   luma by 255/219 and chroma by 255/224. */
static const int16_t k_mat[2][2][5] = {
    {{9539, 13075, 3209, 6660, 16525}, {8192, 11485, 2819, 5850, 14516}}, /* BT.601 */
    {{9539, 14686, 1747, 4366, 17305}, {8192, 12901, 1535, 3835, 15201}}, /* BT.709 */
};

static inline uint8_t clamp8(int32_t v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static void nv12_to_rgba(const uint8_t *nv12, int w, int h, uint8_t *dst, int stride, int ow,
                         int oh, O2nYuvMatrix m, bool full, bool bgr, bool fast)
{
    if (w < 2 || h < 2 || ow <= 0 || oh <= 0) {
        return;
    }
    ow = ow < w ? ow : w;
    oh = oh < h ? oh : h;
    const int16_t *k = k_mat[m == O2N_YUV_BT709][full ? 1 : 0];
    const int32_t ky = k[0], rv = k[1], gu = k[2], gv = k[3], bu = k[4];
    const int y0 = full ? 0 : 16;
    const int ri = bgr ? 2 : 0, bi = bgr ? 0 : 2;
    const uint8_t *uvp = nv12 + (size_t)w * (size_t)h;
    for (int r = 0; r < oh; r++) {
        int cr = r >> 1 < h / 2 ? r >> 1 : h / 2 - 1;
        const uint8_t *py = nv12 + (size_t)r * (size_t)w;
        const uint8_t *puv = uvp + (size_t)cr * (size_t)w;
        uint8_t *o = dst + (size_t)r * (size_t)stride;
        int x = 0;
#if YUV_NEON
        if (fast) {
            const uint8x8_t vy0 = vdup_n_u8((uint8_t)y0), v128 = vdup_n_u8(128);
            const uint8x16_t va = vdupq_n_u8(255);
            /* 16 pixels and 8 chroma pairs a step, never past the row. */
            for (; x + 16 <= ow && x + 16 <= w; x += 16) {
                uint8x16_t yy = vld1q_u8(py + x);
                uint8x8x2_t uv = vld2_u8(puv + x);
                uint8x8x2_t uu = vzip_u8(uv.val[0], uv.val[0]);
                uint8x8x2_t vv = vzip_u8(uv.val[1], uv.val[1]);
                int16x8_t ys[2] = {vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(yy), vy0)),
                                   vreinterpretq_s16_u16(vsubl_u8(vget_high_u8(yy), vy0))};
                int16x8_t us[2] = {vreinterpretq_s16_u16(vsubl_u8(uu.val[0], v128)),
                                   vreinterpretq_s16_u16(vsubl_u8(uu.val[1], v128))};
                int16x8_t vs[2] = {vreinterpretq_s16_u16(vsubl_u8(vv.val[0], v128)),
                                   vreinterpretq_s16_u16(vsubl_u8(vv.val[1], v128))};
                uint8x8_t cr8[2], cg8[2], cb8[2];
                for (int hh = 0; hh < 2; hh++) {
                    int16x4_t yl = vget_low_s16(ys[hh]), yh = vget_high_s16(ys[hh]);
                    int16x4_t ul = vget_low_s16(us[hh]), uh = vget_high_s16(us[hh]);
                    int16x4_t vl = vget_low_s16(vs[hh]), vh = vget_high_s16(vs[hh]);
                    int32x4_t ll = vmull_n_s16(yl, (int16_t)ky), lh = vmull_n_s16(yh, (int16_t)ky);
                    int32x4_t rl = vmlal_n_s16(ll, vl, (int16_t)rv);
                    int32x4_t rh = vmlal_n_s16(lh, vh, (int16_t)rv);
                    int32x4_t gl = vmlsl_n_s16(vmlsl_n_s16(ll, ul, (int16_t)gu), vl, (int16_t)gv);
                    int32x4_t gh = vmlsl_n_s16(vmlsl_n_s16(lh, uh, (int16_t)gu), vh, (int16_t)gv);
                    int32x4_t bl = vmlal_n_s16(ll, ul, (int16_t)bu);
                    int32x4_t bh = vmlal_n_s16(lh, uh, (int16_t)bu);
                    cr8[hh] = vqmovn_u16(vcombine_u16(vqrshrun_n_s32(rl, 13), vqrshrun_n_s32(rh, 13)));
                    cg8[hh] = vqmovn_u16(vcombine_u16(vqrshrun_n_s32(gl, 13), vqrshrun_n_s32(gh, 13)));
                    cb8[hh] = vqmovn_u16(vcombine_u16(vqrshrun_n_s32(bl, 13), vqrshrun_n_s32(bh, 13)));
                }
                uint8x16x4_t px;
                px.val[ri] = vcombine_u8(cr8[0], cr8[1]);
                px.val[1] = vcombine_u8(cg8[0], cg8[1]);
                px.val[bi] = vcombine_u8(cb8[0], cb8[1]);
                px.val[3] = va;
                vst4q_u8(o + 4 * x, px);
            }
        }
#else
        (void)fast;
#endif
        for (; x < ow; x++) {
            int cx = (x >> 1) * 2;
            if (cx + 1 >= w) {
                cx = w - 2;
            }
            int32_t l = (py[x] - y0) * ky, u = puv[cx] - 128, v = puv[cx + 1] - 128;
            o[4 * x + ri] = clamp8((l + rv * v + 4096) >> 13);
            o[4 * x + 1] = clamp8((l - gu * u - gv * v + 4096) >> 13);
            o[4 * x + bi] = clamp8((l + bu * u + 4096) >> 13);
            o[4 * x + 3] = 255;
        }
    }
}

void o2n_nv12_to_rgba(const uint8_t *nv12, int w, int h, uint8_t *dst, int ow, int oh,
                      O2nYuvMatrix m, bool full, bool bgr)
{
    nv12_to_rgba(nv12, w, h, dst, ow * 4, ow, oh, m, full, bgr, true);
}

void o2n_nv12_to_rgba_strided(const uint8_t *nv12, int w, int h, uint8_t *dst, int stride, int ow,
                              int oh, O2nYuvMatrix m, bool full, bool bgr)
{
    nv12_to_rgba(nv12, w, h, dst, stride, ow, oh, m, full, bgr, true);
}

void o2n_nv12_to_rgba_c(const uint8_t *nv12, int w, int h, uint8_t *dst, int ow, int oh,
                        O2nYuvMatrix m, bool full, bool bgr)
{
    nv12_to_rgba(nv12, w, h, dst, ow * 4, ow, oh, m, full, bgr, false);
}

/* --- self-test ------------------------------------------------------------------------ */

static size_t first_diff(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return i + 1;
        }
    }
    return 0;
}

size_t o2n_yuv_selftest(uint8_t *s)
{
    /* A 70 × 38 picture (not a multiple of 16: the tails run too) with
       every byte value in each plane. */
    enum { W = 70, H = 38 };
    uint8_t *y = s, *u = y + W * H, *v = u + (W / 2) * (H / 2);
    uint8_t *n1 = v + (W / 2) * (H / 2), *n2 = n1 + W * H * 3 / 2;
    uint8_t *r1 = n2 + W * H * 3 / 2, *r2 = r1 + W * H * 4;
    for (int i = 0; i < W * H; i++) {
        y[i] = (uint8_t)(i * 7 + (i >> 5));
    }
    for (int i = 0; i < (W / 2) * (H / 2); i++) {
        u[i] = (uint8_t)(i * 13 + 5);
        v[i] = (uint8_t)(255 - i * 11);
    }
    o2n_i420_to_nv12(y, W, u, W / 2, v, W / 2, W, H, n1, W, H);
    o2n_i420_to_nv12_c(y, W, u, W / 2, v, W / 2, W, H, n2, W, H);
    size_t d = first_diff(n1, n2, (size_t)W * H * 3 / 2);
    if (d) {
        return d;
    }
    for (int m = 0; m < 2; m++) {
        for (int f = 0; f < 4; f++) {
            o2n_nv12_to_rgba(n1, W, H, r1, W, H, (O2nYuvMatrix)m, f & 1, f & 2);
            o2n_nv12_to_rgba_c(n1, W, H, r2, W, H, (O2nYuvMatrix)m, f & 1, f & 2);
            d = first_diff(r1, r2, (size_t)W * H * 4);
            if (d) {
                return d;
            }
        }
    }
    return 0;
}
