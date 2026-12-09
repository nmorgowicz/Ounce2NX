/* The work history's storage, queries and report (nvn_work.h). Service thread
   only. */
#include "nvn_work.h"

#include "o2n/log.h"
#include "o2n/util.h"

static NvnWorkEntry g_work[NVN_WORK_N];
static uint32_t g_work_n; /* entries written so far */

static const char *const k_dk_stage_name[DkStage_MaxGraphics + 1] = {
    "vertex", "tess control", "tess eval", "geometry", "pixel", "compute",
};

/* Entries held, and entry i of them, oldest first. */
static uint32_t work_held(void)
{
    return g_work_n < NVN_WORK_N ? g_work_n : NVN_WORK_N;
}

static const NvnWorkEntry *work_at(uint32_t have, uint32_t i)
{
    return &g_work[(g_work_n - have + i) & (NVN_WORK_N - 1)];
}

NvnWorkEntry *nvn_work_next(void)
{
    return &g_work[g_work_n++ & (NVN_WORK_N - 1)];
}

/* The shader keys of a work entry, as text: " compute shader K" or " vertex
   shader K ..." with the stages that had one. */
static bool work_key_text(const NvnWorkEntry *e, char *d, size_t dsz)
{
    bool cs = e->kind == NVN_WORK_DISPATCH || e->kind == NVN_WORK_PROGRAM_CS;
    size_t len = 0;
    d[0] = 0;
    if (cs) {
        o2n_snprintf(d, dsz, " compute shader %016lx", (unsigned long)e->key[0]);
        return true;
    }
    for (uint32_t st = 0; st < DkStage_MaxGraphics && len + 40 < dsz; st++) {
        if (!e->key[st]) {
            continue;
        }
        int n = o2n_snprintf(d + len, dsz - len, " %s shader %016lx", k_dk_stage_name[st],
                             (unsigned long)e->key[st]);
        if (n > 0) {
            len += (size_t)n;
        }
    }
    return d[0] != 0;
}

bool nvn_work_keys(uint32_t qi, uint64_t rec, char *d, size_t dsz)
{
    uint32_t have = work_held();
    for (uint32_t i = have; i-- > 0;) {
        const NvnWorkEntry *e = work_at(have, i);
        if (e->queue != qi || e->rec != rec) {
            continue;
        }
        if (e->kind == NVN_WORK_PROGRAM || e->kind == NVN_WORK_PROGRAM_CS) {
            return work_key_text(e, d, dsz);
        }
    }
    return false;
}

void nvn_work_dump(uint32_t qi, uint64_t lo, uint64_t hi)
{
    uint32_t have = work_held();
    uint32_t total = 0, shown = 0;
    for (uint32_t i = 0; i < have; i++) {
        const NvnWorkEntry *e = work_at(have, i);
        if (e->queue == qi && e->rec >= lo && e->rec <= hi) {
            total++;
        }
    }
    if (!total) {
        return;
    }
    O2N_ERR("NVN: queue %u: the %u program bind(s), draw(s) and dispatch(es) of records "
            "%lu-%lu, as replayed (the game's command memory need not still hold them):",
            qi + 1, total, (unsigned long)lo, (unsigned long)hi);
    for (uint32_t i = 0; i < have && shown < 160; i++) {
        const NvnWorkEntry *e = work_at(have, i);
        if (e->queue != qi || e->rec < lo || e->rec > hi) {
            continue;
        }
        char d[192];
        if (!work_key_text(e, d, sizeof(d))) {
            o2n_snprintf(d, sizeof(d), " (no keyed shader bound)");
        }
        O2N_ERR("NVN:   #%lu %s:%s", (unsigned long)e->rec,
                e->kind == NVN_WORK_DISPATCH ? "DISPATCH"
                : e->kind == NVN_WORK_DRAW     ? "DRAW"
                                               : "program bind",
                d);
        if (e->zero_banks) {
            char zb[96];
            size_t zl = 0;
            zb[0] = 0;
            for (uint32_t b = 0; b < 32 && zl + 5 < sizeof(zb); b++) {
                if (e->zero_banks & (1u << b)) {
                    zl += (size_t)o2n_snprintf(zb + zl, sizeof(zb) - zl, " %u", b);
                }
            }
            O2N_ERR("NVN:     uniform bank(s)%s read the zero page at this work", zb);
        }
        for (uint32_t u = 0; u < e->nubo; u++) {
            if (e->ubo[u].readable) {
                char ws[128];
                cap_words(ws, sizeof(ws), e->ubo[u].w, 8);
                O2N_ERR("NVN:     bank %u (%s): first 8 words %s", e->ubo[u].bank,
                        k_dk_stage_name[e->ubo[u].stage], ws);
            } else {
                O2N_ERR("NVN:     bank %u (%s): bound, its memory has no CPU address",
                        e->ubo[u].bank, k_dk_stage_name[e->ubo[u].stage]);
            }
        }
        shown++;
    }
    if (total > shown) {
        O2N_ERR("NVN:   ... %u more", total - shown);
    }
}
