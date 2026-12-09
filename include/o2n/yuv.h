#pragma once

/*
 * Picture helpers for the movie decoder (src/runtime/movie*.c): the frame
 * size in a VP8 / VP9 key frame header, 4:2:0 planar pictures (libvpx's
 * I420) to NV12, and NV12 to 8-bit RGBA.
 *
 * NV12 here is what nn::movie's CPU mode hands out: a luma plane of w × h
 * bytes at stride w, then h / 2 rows of interleaved U V at stride w
 * (w × h × 3 / 2 bytes in all).
 *
 * Portable. On AArch64 the conversions have NEON paths that
 * give the same bytes as the C code; o2n_yuv_selftest compares the two on
 * the console. No libc calls other than memcpy / memset: the decoder's game
 * thread side calls these.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Width and height from a key frame's uncompressed header; false if the
   packet is not a key frame or is cut short. */
bool o2n_vp9_frame_size(const uint8_t *p, size_t n, int *w, int *h);
bool o2n_vp8_frame_size(const uint8_t *p, size_t n, int *w, int *h);

/* Bytes of one NV12 picture of w × h. */
size_t o2n_nv12_size(int w, int h);

/* A pw × ph picture (planes at their strides) into an NV12 picture of
   w × h: cropped when larger, padded with black (Y 16, UV 128) when
   smaller. */
void o2n_i420_to_nv12(const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v,
                      int vs, int pw, int ph, uint8_t *dst, int w, int h);

typedef enum {
    O2N_YUV_BT601 = 0,
    O2N_YUV_BT709 = 1,
} O2nYuvMatrix;

/* The top-left ow × oh pixels (ow <= w, oh <= h) of an NV12 picture of
   w × h to packed 4-byte pixels: R G B A, or B G R A with bgr. Alpha 255.
   full: full-range YUV, else video range (Y 16..235). */
void o2n_nv12_to_rgba(const uint8_t *nv12, int w, int h, uint8_t *dst, int ow, int oh,
                      O2nYuvMatrix m, bool full, bool bgr);

/* The same, at dst's row stride in bytes (at least ow * 4). */
void o2n_nv12_to_rgba_strided(const uint8_t *nv12, int w, int h, uint8_t *dst, int stride, int ow,
                              int oh, O2nYuvMatrix m, bool full, bool bgr);

/* The portable code alone (the NEON paths' reference). */
void o2n_i420_to_nv12_c(const uint8_t *y, int ys, const uint8_t *u, int us, const uint8_t *v,
                        int vs, int pw, int ph, uint8_t *dst, int w, int h);
void o2n_nv12_to_rgba_c(const uint8_t *nv12, int w, int h, uint8_t *dst, int ow, int oh,
                        O2nYuvMatrix m, bool full, bool bgr);

/* Compares the fast paths with the portable code on a synthetic picture.
   Returns the index of the first differing byte + 1, or 0 when they agree.
   scratch: at least O2N_YUV_SELFTEST_BYTES. */
#define O2N_YUV_SELFTEST_BYTES (96u * 1024u)
size_t o2n_yuv_selftest(uint8_t *scratch);
