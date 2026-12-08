#include "o2n/pacga.h"

/* Integer registers only: called from rewritten instructions on game threads.
 * No libc, TLS, allocation or mutable state after the key is installed. */
static uint64_t key_low;
static uint64_t key_high;

static uint64_t rotl(uint64_t x, unsigned n)
{
    return (x << n) | (x >> (64 - n));
}

#define ROUND() do { \
    v0 += v1; v1 = rotl(v1, 13); v1 ^= v0; v0 = rotl(v0, 32); \
    v2 += v3; v3 = rotl(v3, 16); v3 ^= v2; \
    v0 += v3; v3 = rotl(v3, 21); v3 ^= v0; \
    v2 += v1; v1 = rotl(v1, 17); v1 ^= v2; v2 = rotl(v2, 32); \
} while (0)

uint64_t o2n_pacga_with_key(uint64_t data, uint64_t modifier, uint64_t low, uint64_t high)
{
    uint64_t v0 = 0x736f6d6570736575ULL ^ low;
    uint64_t v1 = 0x646f72616e646f6dULL ^ high;
    uint64_t v2 = 0x6c7967656e657261ULL ^ low;
    uint64_t v3 = 0x7465646279746573ULL ^ high;
    v3 ^= data;
    ROUND(); ROUND();
    v0 ^= data;
    v3 ^= modifier;
    ROUND(); ROUND();
    v0 ^= modifier;
    /* A fixed 16-byte message has no tail, only the length byte. */
    const uint64_t tail = 16ULL << 56;
    v3 ^= tail;
    ROUND(); ROUND();
    v0 ^= tail;
    v2 ^= 0xff;
    ROUND(); ROUND(); ROUND(); ROUND();
    return (v0 ^ v1 ^ v2 ^ v3) & 0xffffffff00000000ULL;
}

void o2n_pacga_set_key(uint64_t low, uint64_t high)
{
    key_low = low;
    key_high = high;
}

uint64_t o2n_pacga(uint64_t data, uint64_t modifier)
{
    return o2n_pacga_with_key(data, modifier, key_low, key_high);
}
