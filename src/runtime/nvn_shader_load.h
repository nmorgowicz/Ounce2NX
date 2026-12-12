#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nvn_priv.h"

/* The shader load path (nvn_shader_load.c). Service thread only, but for the
   prefetch thread's reads. */

/* Opens the shader pack (once; make_device), sizing the first queue's
   scratch (g_queue_scratch) from its parts' headers. */
void pack_open(void);

/* The shader with this key, loaded from the pack (or kept from before);
   NULL when the pack lacks it or it cannot load. Its entry's bytes are
   freed inside (shader_buf_free); callers only free the record. */
NvnShader *load_shader(uint64_t key);

/* Keeps a loaded shader in the table for later loads; sh_table_reset
   forgets them all (device reset). */
void sh_keep(NvnShader *s);
void sh_table_reset(void);

/* Asks the prefetch thread to read a registered shader's pack entry. */
void pf_request(uint64_t key);

/* A program's stage i that the pack lacks or its entry could not be read:
   its code dumped (the first DUMP_MAX keys of a run). */
void dump_write(const NvnProgHost *p, uint32_t i);

/* Notes the image handle a shader's image slot k read (shader-images.txt),
   at most IMG_NOTES_MAX of them. */
#define IMG_NOTES_MAX 4096u
extern uint32_t g_img_notes;
void note_image(NvnShader *s, uint32_t k, uint64_t handle);

/* Writes out the keys of the shaders the pack lacked. */
void flush_missing(void);

/* Load counts and times since the start (the frame pacing summary). */
extern uint64_t g_ld_ticks, g_ld_read_ticks, g_ld_n, g_ld_reused, g_blk_ticks;
extern uint32_t g_shaders_loaded;
extern uint32_t g_sh_table_n;

/* Logs the prefetch thread's and the first loads' counts since the start. */
void shader_prefetch_log(void);

/* nvn_dk.c: room for size bytes of shader code in a code block; the
   deko3d errors raised so far. */
bool code_alloc(uint32_t size, DkMemBlock *mb, uint32_t *off);
extern uint32_t g_dk_errors;