#pragma once

/*
 * Small freestanding helpers.
 *
 * These are used by code that runs on game threads (the SVC gate, the IPC
 * trace, the crash handler), so they must not call newlib or touch libnx
 * thread state. Keep them allocation-free and general-register-only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define O2N_ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((uint64_t)(a) - 1))
#define O2N_ALIGN_DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))
#define O2N_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

void o2n_memcpy(void *dst, const void *src, size_t n);
void o2n_memset(void *dst, int value, size_t n);
int o2n_memcmp(const void *a, const void *b, size_t n);
size_t o2n_strlen(const char *s);
size_t o2n_strnlen(const char *s, size_t max);
int o2n_strcmp(const char *a, const char *b);
int o2n_strncmp(const char *a, const char *b, size_t n);
/* Copies at most dstsz-1 bytes and always terminates. Returns strlen(src). */
size_t o2n_strlcpy(char *dst, const char *src, size_t dstsz);
size_t o2n_strlcat(char *dst, const char *src, size_t dstsz);

/* Bounded formatter: %s %.*s %c %d %i %u %x %X %p %%, with l/ll/z, width,
 * zero padding and '-' alignment. Always terminates; returns the length it
 * would have written. */
int o2n_vsnprintf(char *dst, size_t dstsz, const char *fmt, __builtin_va_list ap);
int o2n_snprintf(char *dst, size_t dstsz, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* Joins a directory and a name with exactly one '/'. Returns false if the
 * result does not fit. */
bool o2n_path_join(char *dst, size_t dstsz, const char *dir, const char *name);

static inline uint32_t o2n_rd32(const void *p)
{
    const uint8_t *b = (const uint8_t *)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
}

static inline uint16_t o2n_rd16(const void *p)
{
    const uint8_t *b = (const uint8_t *)p;
    return (uint16_t)(b[0] | (b[1] << 8));
}

static inline void o2n_wr16(void *p, uint16_t v)
{
    uint8_t *b = (uint8_t *)p;
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
}

static inline void o2n_wr32(void *p, uint32_t v)
{
    uint8_t *b = (uint8_t *)p;
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static inline uint64_t o2n_rd64(const void *p)
{
    return (uint64_t)o2n_rd32(p) | ((uint64_t)o2n_rd32((const uint8_t *)p + 4) << 32);
}

static inline void o2n_wr64(void *p, uint64_t v)
{
    o2n_wr32(p, (uint32_t)v);
    o2n_wr32((uint8_t *)p + 4, (uint32_t)(v >> 32));
}
