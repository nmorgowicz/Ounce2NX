#include "o2n/config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/log.h"
#include "o2n/nvn_pack.h"
#include "nvn_pack_runtime.h"

/* Legacy packs omit their graphics scratch requirement. */

typedef struct {
    FILE *f;
    FILE *prefetch_f;
    O2nPackIndex *index;
    uint32_t count;
    char *path;
} PackPart;

static PackPart g_parts[O2N_PACK_PARTS + 1];
static uint32_t g_nparts;
static bool g_fix_open, g_opened;

static uint32_t g_gfx_scratch, g_legacy_scratch;
static bool part_open(const char *path, bool required, PackPart *part)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (required) O2N_ERR("NVN: no shader pack at %s; nothing will be drawn", path);
        return false;
    }
    O2nPackHeader h;
    if (fread(&h, sizeof(h), 1, f) != 1 || memcmp(h.magic, O2N_PACK_MAGIC, 8) ||
        !h.count || h.count > O2N_PACK_MAX) {
        O2N_ERR("NVN: %s is not a shader pack", path);
        fclose(f);
        return false;
    }
    O2nPackIndex *index = malloc((size_t)h.count * sizeof(*index));
    if (!index || fread(index, sizeof(*index), h.count, f) != h.count) {
        O2N_ERR("NVN: shader pack index of %s (%u entries) unreadable", path, h.count);
        free(index);
        fclose(f);
        return false;
    }
    part->f = f;
    part->index = index;
    part->count = h.count;
    part->path = strdup(path);
    uint32_t scratch = (h.gfx_scratch & O2N_PACK_SCRATCH_SET)
                           ? h.gfx_scratch & ~O2N_PACK_SCRATCH_SET
                           : g_legacy_scratch;
    if (scratch > g_gfx_scratch) g_gfx_scratch = scratch;
    if (h.gfx_scratch & O2N_PACK_SCRATCH_SET) {
        O2N_INFO("NVN: shader pack %s: %u shaders, graphics scratch at most 0x%x per warp", path,
                 h.count, scratch);
    } else {
        O2N_INFO("NVN: shader pack %s: %u shaders (an older pack: graphics scratch taken as "
                 "0x%x per warp)", path, h.count, scratch);
    }
    return true;
}

void o2n_pack_runtime_open(const char *game_dir, uint32_t legacy_scratch)
{
    g_legacy_scratch = legacy_scratch;
    if (g_opened) return;
    g_opened = true;
    char path[O2N_PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/%s", game_dir, O2N_PACK_FIX_NAME) < (int)sizeof(path) &&
        part_open(path, false, &g_parts[g_nparts])) {
        g_nparts++;
        g_fix_open = true;
    }
    for (uint32_t n = 0; n < O2N_PACK_PARTS; n++) {
        char name[32];
        if (!n) snprintf(name, sizeof(name), "%s", O2N_PACK_NAME);
        else snprintf(name, sizeof(name), O2N_PACK_PART_FMT, n);
        if (snprintf(path, sizeof(path), "%s/%s", game_dir, name) >= (int)sizeof(path)) {
            O2N_ERR("NVN: shader pack path too long");
            break;
        }
        if (!part_open(path, n == 0, &g_parts[g_nparts])) break;
        g_nparts++;
    }
}

uint32_t o2n_pack_runtime_count(void) { return g_nparts; }
uint32_t o2n_pack_runtime_gfx_scratch(void) { return g_gfx_scratch; }

const O2nPackIndex *o2n_pack_runtime_find(uint64_t key, uint32_t *part)
{
    for (uint32_t n = 0; n < g_nparts; n++) {
        PackPart *p = &g_parts[n];
        uint32_t lo = 0, hi = p->count;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (p->index[mid].key < key) lo = mid + 1;
            else hi = mid;
        }
        if (lo < p->count && p->index[lo].key == key) {
            *part = n;
            return &p->index[lo];
        }
    }
    return NULL;
}

bool o2n_pack_runtime_read(uint32_t part, uint32_t off, void *buf, uint32_t size, bool prefetch)
{
    if (part >= g_nparts) return false;
    PackPart *p = &g_parts[part];
    FILE **f = prefetch ? &p->prefetch_f : &p->f;
    if (!*f && prefetch && p->path) *f = fopen(p->path, "rb");
    return *f && fseek(*f, (long)off, SEEK_SET) == 0 && fread(buf, 1, size, *f) == size;
}

bool o2n_pack_runtime_is_fix(uint32_t part) { return g_fix_open && part == 0; }
