#pragma once

/*
 * Native images: GPU-visible pictures the runtime makes, named by the
 * nn::gs::NativeImageHandle values the game's SDK code passes around.
 *
 * The handle type is a 32-bit value (the SDK's InvalidNativeImageHandle is
 * 0), and handles in a block are consecutive: nn::gs::sdk::
 * CalculateNativeImageHandle(base, i) is base + i (read from the SDK at
 * 0x476e60). An NVNnativeImageBuilder keeps {device, handle, permission,
 * format} at +0/+8/+12/+16, and nvnNativeImageInitialize turns a builder
 * into a 0x1a0-byte NVNnativeImage.
 *
 * The decoder (vdec.c) hands out the base of one such block per image pool
 * (nn::codec::GetDecoderImagePoolNativeImageHandle reads it back; the SDK
 * answers the pool's base handle whatever image index is asked). The game
 * caches one NVN native image and texture per handle, so an image's memory
 * and geometry stay fixed for the pool's life and the decoder writes each
 * decoded picture into it in place.
 *
 * Images are pitch-linear: the CPU writes them and the GPU samples them.
 * RGBA8 has one packed plane; NV12 has a luma plane and a half-height
 * interleaved chroma plane straight after it.
 *
 * Portable and usable from game threads (no libc).
 */

#include <stdbool.h>
#include <stdint.h>

/* The handle space the runtime allocates from. 0x4F000000 upwards is
   reserved for native images; a block is never reused while the process
   lives, so a handle a client cached cannot come to name a new image. */
#define O2N_NI_FIRST 0x4F000000u
#define O2N_NI_LAST 0x4FFFFFFFu
#define O2N_NI_SPAN (O2N_NI_LAST - O2N_NI_FIRST + 1u)

enum {
    O2N_NI_RGBA8 = 1, /* packed R G B A, one plane */
    O2N_NI_NV12 = 2,  /* Y plane, then interleaved U V at half height */
};

typedef struct {
    uint32_t kind; /* O2N_NI_* */
    uint32_t count;
    uint32_t width, height;
    /* Bytes from the start of a row to the start of the next: the packed
       row for RGBA8, the luma row for NV12. */
    uint32_t stride;
    uint32_t chroma_stride; /* NV12: the interleaved chroma row; 0 otherwise */
    const void *mem;        /* the first image */
    uint64_t image_size;    /* bytes from one image to the next (page-sized) */
} O2nNiImage;

/* A block of count consecutive handles, or 0 when the space is spent.
   Never reused. */
uint32_t o2n_ni_alloc(uint32_t count);

/* Make base..base+count-1 name the images described by im (im->count must
   equal count). False, and nothing registered, when the range overlaps a
   registered one or the description does not hold its own memory. owner
   names the range for unregister (a pool's type, or NULL for either). */
bool o2n_ni_register(uint32_t base, const O2nNiImage *im, void *owner);

/* Forget a range (owner NULL forgets it whoever registered it). */
void o2n_ni_unregister(uint32_t base, void *owner);

/* The image a handle names: index in its block, and its description with
   mem moved to that image. False for a handle no range covers. */
bool o2n_ni_lookup(uint32_t handle, uint32_t *index, O2nNiImage *out);
