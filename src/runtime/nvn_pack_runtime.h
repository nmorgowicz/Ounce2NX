#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "o2n/nvn_pack.h"
uint32_t o2n_pack_runtime_gfx_scratch(void);

void o2n_pack_runtime_open(const char *game_dir, uint32_t legacy_scratch);
uint32_t o2n_pack_runtime_count(void);
const O2nPackIndex *o2n_pack_runtime_find(uint64_t key, uint32_t *part);
bool o2n_pack_runtime_read(uint32_t part, uint32_t off, void *buf, uint32_t size, bool prefetch);
bool o2n_pack_runtime_is_fix(uint32_t part);
