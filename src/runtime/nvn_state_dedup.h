/* The per-command-buffer dynamic-state dedup of the NVN deko3d replay
 * (nvn_dk.c): replay_rec issues a dkCmdBuf* call for every state record; the
 * game re-sends the same state most records (a pass's viewports, scissors,
 * blend, colour, channel mask, depth/stencil, polygon, poly offset, stencil
 * and vertex bindings, ~9600 records a frame in one title). Each queue holds
 * the last value sent for each kind; an identical record is left out.
 * Invalidated at every point that resets or makes unknown the command
 * buffer's state: a new list or segment, a list split, a bind of targets, a
 * clear that rebinds state, the start of a queue submit, and any path that
 * emits state outside replay_rec (the scene stretch, the debug attachment,
 * the texture clear, the big-scratch dispatch, the mult draw). g_ds_skipped
 * counts the records left out, reported next to the bind cache's line.
 *
 * The helpers are here (not copied into the test) so nvn_dk.c and
 * tests/nvn_state_dedup.c share one definition.
 *
 * Compile the header into exactly one translation unit that defines:
 *   O2N_DS_STATE  the CmdState array (static CmdState O2N_DS_STATE[NVN_MAX_QUEUES])
 *   O2N_DS_VATTRIB_FIX(word)  the vertex attribute word fixup (nvn_dk.c's
 *                              o2n_nvn_vattrib_fix)
 * plus the record payload types (RecFloats, RecInts, RecBuffer, RecWords,
 * RecPool), the op numbers (OP_*) and the deko3d state types (DkViewport,
 * DkScissor, DkBufExtents, DkBlendState, DkColorState, DkColorWriteState,
 * DkDepthStencilState, DkRasterizerState, DK_MAX_VERTEX_ATTRIBS,
 * NVN_MAX_QUEUES).
 */
#ifndef O2N_NVN_STATE_DEDUP_H
#define O2N_NVN_STATE_DEDUP_H

typedef struct {
    uint8_t valid;                 /* 0: nothing cached; the next record sends */
    uint32_t first, n;             /* the range last sent (viewports, scissors) */
    DkViewport vp[16];             /* viewports [first, first + n) */
    DkScissor sc[16];              /* scissors [first, first + n) */
    DkBufExtents vbuf[16];         /* vertex buffer per slot */
    uint8_t vbuf_slot[16];         /* a vertex buffer was sent for this slot */
    uint32_t vattr_n;              /* vertex attrib words sent (0 none) */
    uint32_t vattr_w[DK_MAX_VERTEX_ATTRIBS];
    uint32_t vstr_n;               /* vertex stream words sent (0 none) */
    uint32_t vstr_w[16];
    DkBlendState blend[8];         /* blend state per colour target */
    uint8_t blend_slot[8];         /* a blend state was sent for this target */
    DkColorState color;            /* the colour state sent */
    DkColorWriteState chmask;      /* the channel mask sent */
    DkDepthStencilState ds;        /* the depth/stencil state sent */
    DkRasterizerState rast;        /* the rasterizer state sent (polygon) */
    float poly[3];                 /* the poly offset (depth bias) sent */
    uint8_t stencil_mask[2], stencil_ref[2], stencil_vmask[2]; /* sent per face */
    uint8_t stencil_seen[2];       /* a stencil value was sent for this face */
    uint64_t tex_pool[2], samp_pool[2]; /* descriptor sets sent (addr, count) */
} CmdState;

static CmdState O2N_DS_STATE[NVN_MAX_QUEUES];

/* Pure: whether the state of `op` (payload pl, size bytes) matches what the
   command buffer last sent for it. `have` holds the last value sent; a kind
   never sent (its valid bit clear) never matches. Used at replay and by the
   host test. */
static bool ds_same(uint32_t op, const void *pl, uint32_t size, const CmdState *have)
{
    if (!have->valid) {
        return false;
    }
    switch (op) {
    case OP_VIEWPORTS: {
        const RecFloats *r = pl;
        if (r->first != have->first || r->n != have->n || r->n > 16 ||
            r->first + r->n > 16 || size < sizeof(*r) + 16u * r->n) {
            return false;
        }
        for (uint32_t i = 0; i < r->n; i++) {
            const DkViewport *v = &have->vp[r->first + i];
            float x = r->v[4 * i], y = r->v[4 * i + 1], w = r->v[4 * i + 2],
                  h = r->v[4 * i + 3];
            if (v->x != x || v->y != y || v->width != w || v->height != h) {
                return false;
            }
        }
        return true;
    }
    case OP_SCISSORS: {
        const RecInts *r = pl;
        if (r->first != have->first || r->n != have->n || r->n > 16 ||
            size < sizeof(*r) + 16u * r->n) {
            return false;
        }
        for (uint32_t i = 0; i < r->n; i++) {
            int32_t x = r->v[4 * i], y = r->v[4 * i + 1], w = r->v[4 * i + 2],
                    h = r->v[4 * i + 3];
            const DkScissor *s = &have->sc[r->first + i];
            if (s->x != (x < 0 ? 0u : (uint32_t)x) || s->y != (y < 0 ? 0u : (uint32_t)y) ||
                s->width != (w < 0 ? 0u : (uint32_t)w) ||
                s->height != (h < 0 ? 0u : (uint32_t)h)) {
                return false;
            }
        }
        return true;
    }
    case OP_VBUF: {
        const RecBuffer *r = pl;
        return r->slot < 16 && have->vbuf_slot[r->slot] && have->vbuf[r->slot].addr == r->addr &&
               have->vbuf[r->slot].size == (uint32_t)r->size;
    }
    case OP_VATTRIB: {
        const RecWords *r = pl;
        uint32_t n = r->n < DK_MAX_VERTEX_ATTRIBS ? r->n : DK_MAX_VERTEX_ATTRIBS;
        if (n != have->vattr_n || size < sizeof(*r) + 4u * n) {
            return false;
        }
        for (uint32_t i = 0; i < n; i++) {
            if (O2N_DS_VATTRIB_FIX(r->words[i]) != have->vattr_w[i]) {
                return false;
            }
        }
        return true;
    }
    case OP_VSTREAM: {
        const RecWords *r = pl;
        uint32_t n = r->n > 16 ? 16 : r->n;
        if (n != have->vstr_n || size < sizeof(*r) + 4u * r->n) {
            return false;
        }
        for (uint32_t i = 0; i < n; i++) {
            if (r->words[i] != have->vstr_w[i]) {
                return false;
            }
        }
        return true;
    }
    case OP_BLEND: {
        const RecWords *r = pl;
        uint32_t id = r->words[0] & 7;
        DkBlendState b;
        memcpy(&b, &r->words[1], 4);
        return id < 8 && have->blend_slot[id] && memcmp(&have->blend[id], &b, sizeof(b)) == 0;
    }
    case OP_COLOR: {
        const RecWords *r = pl;
        DkColorState c = {0};
        memcpy(&c, r->words, 4);
        return memcmp(&have->color, &c, sizeof(c)) == 0;
    }
    case OP_CHMASK: {
        const RecWords *r = pl;
        DkColorWriteState w = {r->words[0]};
        return memcmp(&have->chmask, &w, sizeof(w)) == 0;
    }
    case OP_DEPTH_STENCIL: {
        const RecWords *r = pl;
        DkDepthStencilState d = {0};
        memcpy(&d, r->words, 8);
        return memcmp(&have->ds, &d, sizeof(d)) == 0;
    }
    case OP_POLYGON: {
        const RecWords *r = pl;
        DkRasterizerState s = {0};
        memcpy(&s, r->words, 4);
        return memcmp(&have->rast, &s, sizeof(s)) == 0;
    }
    case OP_POLY_OFFSET: {
        const RecWords *r = pl;
        float f[3];
        memcpy(f, r->words, 12);
        return memcmp(have->poly, f, sizeof(f)) == 0;
    }
    case OP_STENCIL: {
        const RecWords *r = pl;
        uint32_t what = r->words[0], face = r->words[1];
        uint8_t v = (uint8_t)r->words[2];
        for (int i = 0; i < 2; i++) {
            if (!(face & (1u << i))) {
                continue;
            }
            if (!have->stencil_seen[i] ||
                (what == 0 ? have->stencil_mask[i] : what == 1 ? have->stencil_ref[i]
                                                               : have->stencil_vmask[i]) != v) {
                return false;
            }
        }
        return true;
    }
    case OP_TEX_POOL: {
        const RecPool *r = pl;
        return r->addr && have->tex_pool[0] == r->addr && have->tex_pool[1] == r->n;
    }
    case OP_SAMP_POOL: {
        const RecPool *r = pl;
        return r->addr && have->samp_pool[0] == r->addr && have->samp_pool[1] == r->n;
    }
    default:
        return false;
    }
}

/* Records what replay_rec sent for `op` (payload pl, size bytes) so the next
   identical record is left out. */
static void ds_store(CmdState *have, uint32_t op, const void *pl, uint32_t size)
{
    (void)size; /* the payload's length is checked by ds_same before a skip */
    have->valid = 1;
    switch (op) {
    case OP_VIEWPORTS: {
        const RecFloats *r = pl;
        have->first = r->first;
        have->n = r->n;
        for (uint32_t i = 0; i < r->n && r->first + i < 16; i++) {
            DkViewport *v = &have->vp[r->first + i];
            v->x = r->v[4 * i];
            v->y = r->v[4 * i + 1];
            v->width = r->v[4 * i + 2];
            v->height = r->v[4 * i + 3];
        }
        break;
    }
    case OP_SCISSORS: {
        const RecInts *r = pl;
        have->first = r->first;
        have->n = r->n;
        for (uint32_t i = 0; i < r->n && i < 16; i++) {
            int32_t x = r->v[4 * i], y = r->v[4 * i + 1], w = r->v[4 * i + 2],
                    h = r->v[4 * i + 3];
            have->sc[r->first + i] =
                (DkScissor){x < 0 ? 0 : (uint32_t)x, y < 0 ? 0 : (uint32_t)y,
                            w < 0 ? 0 : (uint32_t)w, h < 0 ? 0 : (uint32_t)h};
        }
        break;
    }
    case OP_VBUF: {
        const RecBuffer *r = pl;
        if (r->slot < 16) {
            have->vbuf[r->slot] = (DkBufExtents){r->addr, (uint32_t)r->size};
            have->vbuf_slot[r->slot] = 1;
        }
        break;
    }
    case OP_VATTRIB: {
        const RecWords *r = pl;
        uint32_t n = r->n < DK_MAX_VERTEX_ATTRIBS ? r->n : DK_MAX_VERTEX_ATTRIBS;
        have->vattr_n = n;
        for (uint32_t i = 0; i < n; i++) {
            have->vattr_w[i] = O2N_DS_VATTRIB_FIX(r->words[i]);
        }
        break;
    }
    case OP_VSTREAM: {
        const RecWords *r = pl;
        uint32_t n = r->n > 16 ? 16 : r->n;
        have->vstr_n = n;
        for (uint32_t i = 0; i < n; i++) {
            have->vstr_w[i] = r->words[i];
        }
        break;
    }
    case OP_BLEND: {
        const RecWords *r = pl;
        uint32_t id = r->words[0] & 7;
        if (id < 8) {
            memcpy(&have->blend[id], &r->words[1], 4);
            have->blend_slot[id] = 1;
        }
        break;
    }
    case OP_COLOR: {
        const RecWords *r = pl;
        memcpy(&have->color, r->words, 4);
        break;
    }
    case OP_CHMASK: {
        const RecWords *r = pl;
        have->chmask = (DkColorWriteState){r->words[0]};
        break;
    }
    case OP_DEPTH_STENCIL: {
        const RecWords *r = pl;
        memcpy(&have->ds, r->words, 8);
        break;
    }
    case OP_POLYGON: {
        const RecWords *r = pl;
        memcpy(&have->rast, r->words, 4);
        break;
    }
    case OP_POLY_OFFSET: {
        const RecWords *r = pl;
        memcpy(have->poly, r->words, 12);
        break;
    }
    case OP_STENCIL: {
        const RecWords *r = pl;
        uint32_t what = r->words[0], face = r->words[1];
        uint8_t v = (uint8_t)r->words[2];
        for (int i = 0; i < 2; i++) {
            if (face & (1u << i)) {
                if (what == 0) {
                    have->stencil_mask[i] = v;
                } else if (what == 1) {
                    have->stencil_ref[i] = v;
                } else {
                    have->stencil_vmask[i] = v;
                }
                have->stencil_seen[i] = 1;
            }
        }
        break;
    }
    case OP_TEX_POOL: {
        const RecPool *r = pl;
        if (r->addr) {
            have->tex_pool[0] = r->addr;
            have->tex_pool[1] = r->n;
        }
        break;
    }
    case OP_SAMP_POOL: {
        const RecPool *r = pl;
        if (r->addr) {
            have->samp_pool[0] = r->addr;
            have->samp_pool[1] = r->n;
        }
        break;
    }
    default:
        break;
    }
}

/* Whether the dedup may skip `op` on this queue: the command buffer's state
   is known (valid) and this record repeats the last value sent for it. */
static bool ds_skip(uint32_t qi, uint32_t op, const void *pl, uint32_t size)
{
    return qi < NVN_MAX_QUEUES && ds_same(op, pl, size, &O2N_DS_STATE[qi]);
}

/* Drops the cached state of queue qi: its command buffer's state is reset or
   unknown, so the next state record sends. */
static void ds_invalidate(uint32_t qi)
{
    if (qi < NVN_MAX_QUEUES) {
        O2N_DS_STATE[qi].valid = 0;
    }
}

#endif /* O2N_NVN_STATE_DEDUP_H */
