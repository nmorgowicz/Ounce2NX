/* Replay-time capture of the work history (nvn_work.h): reads a queue's replay
   state into the next entry. Service thread only. */
#include "nvn_work.h"
#include "o2n/nvn_pack.h"

#include <string.h>

/* The bound uniform buffers of the shaders this work runs: the first two
   game banks that are bound, in stage order (fragment first for a draw, the
   compute stage for a dispatch). Banks taken from the zero page are left out
   (zero_banks names them; they read zeroes). */
static void work_ubo_note(NvnQueueHost *q, NvnWorkEntry *e)
{
    NvnReplayState *rs = &q->rs;
    uint32_t order[DkStage_MaxGraphics];
    uint32_t n = 0;
    if (e->kind == NVN_WORK_DISPATCH) {
        order[n++] = DkStage_Compute;
    } else {
        order[n++] = DkStage_Fragment;
        order[n++] = DkStage_Vertex;
        order[n++] = DkStage_Geometry;
        order[n++] = DkStage_TessEval;
        order[n++] = DkStage_TessCtrl;
    }
    for (uint32_t oi = 0; oi < n && e->nubo < NVN_WORK_UBO_N; oi++) {
        uint32_t st = order[oi];
        NvnShader *sh = NULL;
        if (st == DkStage_Compute) {
            NvnProgHost *p = nvn_prog_host(rs->cprog);
            for (uint32_t i = 0; p && i < p->n && !sh; i++) {
                if (p->sh[i]->dk_stage == DkStage_Compute) {
                    sh = p->sh[i];
                }
            }
        } else {
            sh = stage_shader(rs, st);
        }
        if (!sh) {
            continue;
        }
        uint32_t ns = 0;
        for (; ns < NVN_STAGES && k_dk_stage[ns] != sh->dk_stage; ns++) {
        }
        if (ns >= NVN_STAGES) {
            continue;
        }
        for (uint32_t k = 0; k < sh->ncbuf && e->nubo < NVN_WORK_UBO_N; k++) {
            uint32_t bank = sh->cbuf[k].slot;
            if (bank < O2N_PACK_CBUF_GAME || bank >= O2N_PACK_CBUF_GAME + 16) {
                continue;
            }
            uint32_t slot = bank - O2N_PACK_CBUF_GAME;
            uint64_t sz = rs->ubo[ns][slot][1];
            if (!rs->ubo[ns][slot][0] || !sz) {
                continue; /* unbound: the zero page, named by zero_banks */
            }
            size_t bytes = sz < 32 ? (size_t)sz : 32;
            const uint8_t *p = cap_cpu(rs->ubo[ns][slot][0], bytes);
            uint32_t ui = e->nubo++;
            e->ubo[ui].bank = (uint8_t)bank;
            e->ubo[ui].stage = (uint8_t)st;
            e->ubo[ui].readable = p != NULL;
            memset(e->ubo[ui].w, 0, sizeof(e->ubo[ui].w));
            if (p) {
                memcpy(e->ubo[ui].w, p, bytes);
            }
        }
    }
}

void nvn_work_note(NvnQueueHost *q, uint32_t kind, uint64_t ckey)
{
    NvnWorkEntry *e = nvn_work_next();
    bool cs = kind == NVN_WORK_DISPATCH || kind == NVN_WORK_PROGRAM_CS;
    e->rec = q->records;
    e->queue = (uint32_t)(q - g_nvn.queues);
    e->kind = kind;
    e->zero_banks = 0;
    e->nubo = 0;
    for (uint32_t i = 0; i < DkStage_MaxGraphics; i++) {
        e->key[i] = cs ? 0 : q->rs.gkey[i];
    }
    if (cs) {
        e->key[0] = ckey;
    }
    if (kind == NVN_WORK_DRAW || kind == NVN_WORK_DISPATCH) {
        e->zero_banks = q->rs.zero_banks[kind == NVN_WORK_DISPATCH ? 1 : 0];
        work_ubo_note(q, e);
    }
}
