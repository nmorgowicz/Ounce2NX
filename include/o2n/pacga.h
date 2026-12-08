#pragma once
#include <stdint.h>

/* A virtual generic PAC key, set once before the game's threads start.
 * All threads and dynamically loaded modules share it. Changing it while
 * contexts signed with it are alive would invalidate those contexts. */
void o2n_pacga_set_key(uint64_t low, uint64_t high);
uint64_t o2n_pacga(uint64_t data, uint64_t modifier);

/* Implementation-defined generic PAC: SipHash-2-4 over the two little-endian
 * input words, truncated to the upper 32 bits, with lower 32 bits zero.
 * This is not the Switch 2 hardware key or a reproduction of its signatures. */
uint64_t o2n_pacga_with_key(uint64_t data, uint64_t modifier, uint64_t low, uint64_t high);
