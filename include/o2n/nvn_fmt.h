#pragma once

/*
 * NVN formats in deko3d terms: as an image format, and as a vertex
 * attribute format. Portable; runs on game threads.
 */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t image;   /* DkImageFormat, 0 (None) if deko3d has no image format for it */
    uint8_t vsize;   /* DkVtxAttribSize, 0 if it is no vertex format */
    uint8_t vtype;   /* DkVtxAttribType */
    uint8_t flags;   /* O2N_FMT_* */
} O2nNvnFormat;

#define O2N_FMT_BGRA 0x1u    /* vertex: components in BGRA order */
#define O2N_FMT_DEPTH 0x2u   /* depth and/or stencil */
#define O2N_FMT_INT 0x4u     /* integer (clears take integer values) */
#define O2N_FMT_UINT 0x8u

/* NULL for a value past the table. */
const O2nNvnFormat *o2n_nvn_format(uint32_t nvn);

/* Bytes per block of a DkImageFormat, and the block's size in texels (*bw x
   *bh: 1 x 1 for uncompressed formats). 0 for None and unknown values. */
uint32_t o2n_dk_format_block(uint32_t dk, uint32_t *bw, uint32_t *bh);

/* deko3d's dimensions[2] for an NVN texture of target (NVN_TARGET_*) and
   depth. NVN counts a cube map array's depth in layer-faces, as OpenGL does
   (6 per cube; the reference HLE saw 510 for 85 cubes); deko3d counts cubes
   and multiplies by 6 itself (dk_image.cpp). *partial is set when such a depth
   is not whole cubes (rounded up). Any other depth below 1 is 1. */
uint32_t o2n_nvn_dk_depth(uint32_t target, int32_t depth, bool *partial);

/* A vertex attribute state word (deko3d's DkVtxAttribState) the GPU takes:
   one without a size or type (an attribute with no format, or a state the
   game built in zeroed memory) becomes what deko3d binds for an unused
   attribute, a constant of one 32-bit float. The GPU's 3D class rejects a
   size or type of 0 even for a constant attribute, and the channel then
   stops (hardware: method 0x1160, SET_VERTEX_ATTRIBUTE_A, value 0x40). */
uint32_t o2n_nvn_vattrib_fix(uint32_t word);
/* Whether o2n_nvn_vattrib_fix changes word. */
bool o2n_nvn_vattrib_bad(uint32_t word);

/* An image descriptor (deko3d's 8-word TIC) for a view whose format has
   another block size than its image's, as a BC7 texture seen as RGBA32_Uint
   by a compute shader that writes compressed blocks (both 16 bytes a block):
   deko3d writes the image's size in the image's own texels
   (maxwell/tic_generate.cpp), which describes such a view as 4x as wide and
   high as the blocks it has. What the GPU then addresses is unverified, and
   whether a game registers such views is not known. Sets the size the view's
   texels cover (the image's blocks times the view's block size) and returns
   true; false and no change when the block sizes agree, the bytes per block
   differ, either format is unknown, or the descriptor is not block linear. */
bool o2n_nvn_tic_view_dims(uint32_t tic[8], uint32_t image_dk, uint32_t view_dk);

/* Moves a block-linear image descriptor's address bytes further (deko3d's
   8-word TIC: word 1 address bits 0-31, word 2 bits 0-15 address bits
   32-47, word 2 bits 21-23 the header version). The Maxwell texture header
   has no base layer (NVIDIA's clb097tex.h marks the bits deko3d writes the
   view's first layer into as reserved), so a view that starts at a later
   layer must start at that layer's address; deko3d moves it only for
   images of an array type (maxwell/tic_generate.cpp), not for a cube map,
   whose views of one face then all read and write face 0. False and no
   change when the descriptor is not block linear or the address would pass
   48 bits. */
bool o2n_nvn_tic_add_offset(uint32_t tic[8], uint64_t bytes);

/* A deko3d format of the generic memory kind with the same bytes and texels
   per block as dk: dk itself unless it is a depth or stencil format, whose
   page kind of its own makes deko3d round the image's size up to a big page
   (maxwell/image_formats.cpp pickImageMemoryKind, dk_image.cpp). A layout
   made in it has the same layer stride, and a size of exactly its layers. */
uint32_t o2n_dk_layer_twin(uint32_t dk);

/* Bytes a descriptor of a view starting at layer first_layer of a texture
   with NVN target target must move (o2n_nvn_tic_add_offset), its layers
   layer_stride apart: deko3d moves array images' views itself, so only an
   NVN cube map's (a deko3d image of the cube map type) need it; 0 for face
   0, other targets, faces past the sixth or no stride. */
uint64_t o2n_nvn_face_offset(uint32_t target, uint32_t first_layer, uint64_t layer_stride);

/* The device's answer for NVNdeviceInfo item; false if the runtime has none. */
bool o2n_nvn_device_info(uint32_t item, int32_t *out);
#define O2N_NVN_INFO_LAST 0x7C
/* Whether item was answered before (o2n_nvn_device_info_mark logged it). */
bool o2n_nvn_device_info_seen(uint32_t item);
/* Marks item as answered and logged once. */
void o2n_nvn_device_info_mark(uint32_t item);
/* The API version the runtime reports (items 0 and 1). */
#define O2N_NVN_API_MAJOR 231
#define O2N_NVN_API_MINOR_DEFAULT 30
void o2n_nvn_set_api_minor(int32_t minor);
