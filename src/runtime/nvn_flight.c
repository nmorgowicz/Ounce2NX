/* Record text and the flight recorder (nvn_flight.h). Service thread only. */
#include "nvn_flight.h"
#include "nvn_work.h"

#include <string.h>

#include "o2n/gate.h"
#include "o2n/log.h"
#include "o2n/util.h"

/* --- record text ------------------------------------------------------------ */
const char *const k_op_name[OP_COUNT] = {
    [OP_RENDER_TARGETS] = "render targets", [OP_VIEWPORTS] = "viewports",
    [OP_DEPTH_RANGES] = "depth ranges",     [OP_SCISSORS] = "scissors",
    [OP_CLEAR_COLOR] = "clear colour",      [OP_CLEAR_DS] = "clear depth/stencil",
    [OP_PROGRAM] = "program",               [OP_UBO] = "uniform buffer",
    [OP_SSBO] = "storage buffer",           [OP_TEXTURE] = "texture",
    [OP_IMAGE] = "image",                   [OP_VBUF] = "vertex buffer",
    [OP_VATTRIB] = "vertex attributes",     [OP_VSTREAM] = "vertex streams",
    [OP_BLEND] = "blend",                   [OP_COLOR] = "colour state",
    [OP_CHMASK] = "channel mask",           [OP_DEPTH_STENCIL] = "depth/stencil state",
    [OP_POLYGON] = "polygon state",         [OP_MULTISAMPLE] = "multisample",
    [OP_TEX_POOL] = "texture pool",         [OP_SAMP_POOL] = "sampler pool",
    [OP_DRAW] = "DRAW",                     [OP_DRAW_IDX] = "DRAW indexed",
    [OP_DRAW_INDIRECT] = "DRAW indirect",   [OP_DRAW_IDX_INDIRECT] = "DRAW indexed indirect",
    [OP_DISPATCH] = "DISPATCH",             [OP_BARRIER] = "barrier",
    [OP_FENCE] = "fence",                   [OP_WAIT] = "wait",
    [OP_COPY_BUF] = "copy buffer",          [OP_COPY_B2T] = "copy buffer to texture",
    [OP_COPY_T2T] = "copy texture",         [OP_PRIM_RESTART] = "primitive restart",
    [OP_PATCH_SIZE] = "patch size",         [OP_POLY_OFFSET] = "polygon offset",
    [OP_STENCIL] = "stencil",               [OP_RAST_DISCARD] = "rasterizer discard",
    [OP_COUNTER] = "counter",               [OP_UNSUPPORTED] = "unsupported",
    [OP_COPY_T2B] = "copy texture to buffer",
    [OP_DEPTH_BOUNDS] = "depth bounds",     [OP_TILED_CACHE] = "tiled cache",
    [OP_STATE] = "state",                   [OP_CLEAR_TEX] = "clear texture",
    [OP_DISPATCH_INDIRECT] = "DISPATCH indirect",
    [OP_UPDATE_UBO] = "uniform buffer update",
    [OP_PUSH_CONSTANTS] = "push constants",
    [OP_REPORT_VALUE] = "report value",     [OP_RESOLVE] = "multisample resolve",
    [OP_EVENT] = "event",                   [OP_CLEAR_BUF] = "clear buffer",
    [OP_MULTI_DRAW_COUNT] = "DRAW indirect count",
    [OP_SEP_TEXTURE] = "separate texture",  [OP_SEP_SAMPLER] = "separate sampler",
};

/* The CPU address of a GPU address: a pool's whole block, or one of its
   partial blocks (windows). Service thread only (it walks the range lists
   the service thread builds). */
const uint8_t *cap_cpu(uint64_t gpu, uint64_t size)
{
    const uint8_t *p = o2n_nvn_gpu_to_cpu(gpu, size);
    if (p) {
        return p;
    }
    for (uint32_t i = 0, ptop = nvn_pools_top(); i < ptop; i++) {
        const NvnPoolHost *h = &g_nvn.pools[i];
        if (!h->used) {
            continue;
        }
        for (const NvnRange *r = h->ranges; r; r = r->next) {
            if (gpu >= r->gpu && gpu - r->gpu + size <= r->hi - r->lo) {
                return h->cpu + r->lo + (gpu - r->gpu);
            }
        }
    }
    return 0;
}

/* "w0 w1 ..." of up to n words. */
void cap_words(char *out, size_t cap, const uint32_t *w, uint32_t n)
{
    size_t len = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < n && len + 10 < cap; i++) {
        len += (size_t)o2n_snprintf(out + len, cap - len, "%s%x", i ? " " : "", w[i]);
    }
}

/* A copy's or clear's texture side, short: slot, size, format, image
   address + storage size, view level/layer, then the region. */
static size_t cap_side(char *d, size_t dsz, const RecTarget *t, const NvnCopyRegion *r)
{
    const NvnTexHost *h = nvn_tex_host(t->tex);
    char as[16] = "";
    if (t->view.set & NVN_VIEW_FORMAT) {
        o2n_snprintf(as, sizeof(as), " as %x", t->view.format);
    }
    size_t len = (size_t)o2n_snprintf(
        d, dsz, "%u %ux%u f%x%s @0x%lx+%lx L%u/%u [%d,%d,%d %dx%dx%d]", t->tex, h ? h->width : 0,
        h ? h->height : 0, h ? h->format : 0, as, (unsigned long)tex_img_gpu(h),
        h ? (unsigned long)h->ibytes : 0ul,
        (t->view.set & NVN_VIEW_LEVELS) ? t->view.base_level : 0u,
        (t->view.set & NVN_VIEW_LAYERS) ? t->view.min_layer : 0u, r->x, r->y, r->z, r->width,
        r->height, r->depth);
    return len < dsz ? len : (dsz ? dsz - 1 : 0);
}

void cap_format(char *d, size_t dsz, uint32_t op, const void *pl, uint32_t size)
{
    d[0] = 0;
    switch (op) {
    case OP_CLEAR_TEX: {
        const RecClearTex *r = pl;
        if (size < sizeof(*r)) {
            goto words;
        }
        size_t len = cap_side(d, dsz, &r->dst, &r->r);
        o2n_snprintf(d + len, dsz - len, " mask 0x%x", r->mask);
        break;
    }
    case OP_COPY_T2T: {
        const RecCopyT2T *r = pl;
        if (size < sizeof(*r)) {
            goto words;
        }
        size_t len = cap_side(d, dsz, &r->src, &r->sr);
        len += (size_t)o2n_snprintf(d + len, dsz - len, " -> ");
        len = len < dsz ? len : dsz - 1;
        len += cap_side(d + len, dsz - len, &r->dst, &r->dr);
        len = len < dsz ? len : dsz - 1;
        o2n_snprintf(d + len, dsz - len, " fl %x m%u", r->flags, r->mark);
        break;
    }
    case OP_COPY_B2T: {
        const RecCopyB2T *r = pl;
        if (size < sizeof(*r)) {
            goto words;
        }
        size_t len = (size_t)o2n_snprintf(d, dsz, "0x%lx -> ", (unsigned long)r->src);
        len = len < dsz ? len : dsz - 1;
        cap_side(d + len, dsz - len, &r->dst, &r->r);
        break;
    }
    case OP_COPY_T2B: {
        const RecCopyT2B *r = pl;
        if (size < sizeof(*r)) {
            goto words;
        }
        size_t len = cap_side(d, dsz, &r->src, &r->r);
        o2n_snprintf(d + len, dsz - len, " -> 0x%lx", (unsigned long)r->dst);
        break;
    }
    case OP_RESOLVE: {
        const RecResolve *r = pl;
        if (size < sizeof(*r)) {
            goto words;
        }
        const NvnCopyRegion z = {0, 0, 0, 0, 0, 0};
        size_t len = cap_side(d, dsz, &r->src, &z);
        len += (size_t)o2n_snprintf(d + len, dsz - len, " -> ");
        len = len < dsz ? len : dsz - 1;
        cap_side(d + len, dsz - len, &r->dst, &z);
        break;
    }
    case OP_RENDER_TARGETS: {
        const RecRenderTargets *r = pl;
        size_t len = (size_t)o2n_snprintf(d, dsz, "%u colour:", r->ncolor);
        for (uint32_t i = 0; i < r->ncolor && i < 8 && len + 72 < dsz; i++) {
            const NvnTexHost *t = nvn_tex_host(r->color[i].tex);
            if (!r->color[i].tex) {
                len += (size_t)o2n_snprintf(d + len, dsz - len, " -");
                continue;
            }
            /* With its image's GPU address and size (a GPU fault names an
               address; most images lie in image mappings of the runtime's
               own, not at their storage's pitch address), and the view's
               level and layer. */
            const NvnView *vw = &r->color[i].view;
            char as[16] = "";
            if (vw->set & NVN_VIEW_FORMAT) {
                o2n_snprintf(as, sizeof(as), " as 0x%x", vw->format);
            }
            len += (size_t)o2n_snprintf(d + len, dsz - len,
                                        " tex %u (%ux%u fmt 0x%x%s at 0x%lx+0x%lx L%u/%u)",
                                        r->color[i].tex, t ? t->width : 0, t ? t->height : 0,
                                        t ? t->format : 0, as, (unsigned long)tex_img_gpu(t),
                                        t ? (unsigned long)t->ibytes : 0ul,
                                        (vw->set & NVN_VIEW_LEVELS) ? vw->base_level : 0u,
                                        (vw->set & NVN_VIEW_LAYERS) ? vw->min_layer : 0u);
        }
        if (len >= dsz) { /* o2n_snprintf gives the length it would have written */
            len = dsz - 1;
        }
        const NvnTexHost *dt = nvn_tex_host(r->depth.tex);
        const NvnView *dw = &r->depth.view;
        o2n_snprintf(d + len, dsz - len, "; depth tex %u (fmt 0x%x at 0x%lx+0x%lx L%u/%u)",
                     r->depth.tex, dt ? dt->format : 0, (unsigned long)tex_img_gpu(dt),
                     dt ? (unsigned long)dt->ibytes : 0ul,
                     (dw->set & NVN_VIEW_LEVELS) ? dw->base_level : 0u,
                     (dw->set & NVN_VIEW_LAYERS) ? dw->min_layer : 0u);
        break;
    }
    case OP_VIEWPORTS:
    case OP_DEPTH_RANGES: {
        const RecFloats *r = pl;
        uint32_t k = op == OP_VIEWPORTS ? 4 : 2;
        if (r->n) {
            o2n_snprintf(d, dsz, "first %u, %u; [0] %d %d %d %d", r->first, r->n,
                         (int)r->v[0], (int)r->v[1], k > 2 ? (int)r->v[2] : 0,
                         k > 2 ? (int)r->v[3] : 0);
        }
        break;
    }
    case OP_SCISSORS: {
        const RecInts *r = pl;
        if (r->n) {
            o2n_snprintf(d, dsz, "first %u, %u; [0] %d %d %d %d", r->first, r->n, r->v[0],
                         r->v[1], r->v[2], r->v[3]);
        }
        break;
    }
    case OP_CLEAR_COLOR: {
        const RecClearColor *r = pl;
        o2n_snprintf(d, dsz, "target %u mask 0x%x rgba bits %08x %08x %08x %08x", r->index,
                     r->mask, r->rgba[0], r->rgba[1], r->rgba[2], r->rgba[3]);
        break;
    }
    case OP_CLEAR_DS: {
        const RecClearDs *r = pl;
        o2n_snprintf(d, dsz, "depth %d/1000 mask %u, stencil %u mask 0x%x",
                     (int)(r->depth * 1000.0f), r->depth_mask, r->stencil, r->stencil_mask);
        break;
    }
    case OP_PROGRAM: {
        const RecProgram *r = pl;
        const NvnProgHost *p = nvn_prog_host(r->prog);
        size_t len = (size_t)o2n_snprintf(d, dsz, "slot %u stages 0x%x state %u:", r->prog,
                                          r->stages, p ? p->state : 0);
        for (uint32_t s = 0; p && s < NVN_STAGES && len + 24 < dsz; s++) {
            if (p->keyed[s]) {
                len += (size_t)o2n_snprintf(d + len, dsz - len, " s%u %016lx%s", s,
                                            (unsigned long)p->key[s], p->sh[s] ? "" : " (none)");
            }
        }
        break;
    }
    case OP_UBO:
    case OP_SSBO:
    case OP_VBUF: {
        const RecBuffer *r = pl;
        size_t len = (size_t)o2n_snprintf(d, dsz, "stage %u slot %u addr 0x%lx size 0x%lx",
                                          r->stage, r->slot, (unsigned long)r->addr,
                                          (unsigned long)r->size);
        if (op == OP_UBO && r->size >= 32) {
            const uint32_t *w = (const uint32_t *)cap_cpu(r->addr, 32);
            if (w) {
                char ws[96];
                cap_words(ws, sizeof(ws), w, 8);
                o2n_snprintf(d + len, dsz - len, "; words %s", ws);
            } else {
                o2n_snprintf(d + len, dsz - len, "; not in any pool block");
            }
        }
        break;
    }
    case OP_SEP_SAMPLER: {
        const RecHandle *r = pl;
        o2n_snprintf(d, dsz, "stage %u slot %u handle 0x%lx (sampler %u)", r->stage, r->slot,
                     (unsigned long)r->handle, (unsigned)(r->handle >> 20) & 0xFFFu);
        break;
    }
    case OP_TEXTURE:
    case OP_SEP_TEXTURE:
    case OP_IMAGE: {
        const RecHandle *r = pl;
        size_t len = (size_t)o2n_snprintf(d, dsz, "stage %u slot %u handle 0x%lx", r->stage,
                                          r->slot, (unsigned long)r->handle);
        /* The texture behind it, as last registered at that id. */
        uint32_t id = (uint32_t)(r->handle & 0xFFFFFu);
        const NvnRegEntry *e = op == OP_IMAGE ? nvn_reg_find_image(id) : nvn_reg_find(false, id);
        const NvnTexHost *t = e ? nvn_tex_host(e->slot) : NULL;
        if (t && len + 90 < dsz) {
            o2n_snprintf(d + len, dsz - len,
                         " -> tex %u (%ux%u fmt 0x%x at 0x%lx, view set 0x%x fmt 0x%x level %u "
                         "layer %u)",
                         e->slot, t->width, t->height, t->format,
                         (unsigned long)t->gpu, e->view.set, e->view.format, e->view.base_level,
                         e->view.min_layer);
        }
        break;
    }
    case OP_TEX_POOL:
    case OP_SAMP_POOL: {
        const RecPool *r = pl;
        o2n_snprintf(d, dsz, "addr 0x%lx, %u entries", (unsigned long)r->addr, r->n);
        break;
    }
    case OP_DRAW: {
        const RecDraw *r = pl;
        o2n_snprintf(d, dsz, "prim %u first %u count %u instances %u", r->prim, r->first,
                     r->count, r->instances);
        break;
    }
    case OP_DRAW_IDX: {
        const RecDrawIdx *r = pl;
        o2n_snprintf(d, dsz, "prim %u type %u count %u instances %u base vertex %d ib 0x%lx",
                     r->prim, r->type, r->count, r->instances, r->base_vertex,
                     (unsigned long)r->ib);
        break;
    }
    default:
    words: {
        /* RecWords payloads and the rest: the first words as they are. */
        uint32_t n = size / 4 < 8 ? size / 4 : 8;
        cap_words(d, dsz, (const uint32_t *)pl, n);
        break;
    }
    }
}

/* --- flight recorder (diagnostic) -------------------------------------------- */

FrEntry g_fr[FR_QUEUES][FR_N];

/* Record i of queue qi: its op, payload size and up to cap payload bytes
   into buf (*kept of them). 0: not kept (the ring has gone past it or never
   held it), 1: kept, 2: op and size only, the game has reused that command
   memory since (the record there differs or is gone). */
int fr_get(uint32_t qi, uint64_t i, uint32_t *op, uint32_t *size, uint8_t *buf, uint32_t cap,
           uint32_t *kept)
{
    const FrEntry *f = &g_fr[qi][i & (FR_N - 1)];
    if (!f->at_op || f->index != (uint16_t)i) {
        return 0;
    }
    *op = (uint32_t)(f->at_op >> 48);
    *size = f->size;
    *kept = 0;
    uint64_t at = f->at_op & FR_ADDR_MASK;
    uint32_t n = f->size < cap ? f->size : cap;
    uint32_t hdr[2], w0 = 0;
    if (at < 8 || !o2n_gate_readable(at - 8, 8 + (uint64_t)n)) {
        return 2;
    }
    memcpy(hdr, (const void *)(uintptr_t)(at - 8), sizeof(hdr));
    if (f->size) {
        memcpy(&w0, (const void *)(uintptr_t)at, sizeof(w0));
    }
    if (hdr[0] != *op || hdr[1] != f->size + 8u || w0 != f->w0) {
        return 2;
    }
    memcpy(buf, (const void *)(uintptr_t)at, n);
    *kept = n;
    return 1;
}

void fr_dump(uint32_t qi, uint64_t lo, uint64_t hi, const char *why)
{
    fr_dump_range(qi, lo, hi, why, FR_DUMP_MAX, false);
}

/* State a record only sets for later draws: left out where only what
   writes memory (and what it writes with) matters. */
static bool fr_state_only(uint32_t op)
{
    switch (op) {
    case OP_DEPTH_RANGES:
    case OP_SCISSORS:
    case OP_UBO:
    case OP_VBUF:
    case OP_VATTRIB:
    case OP_VSTREAM:
    case OP_BLEND:
    case OP_COLOR:
    case OP_CHMASK:
    case OP_DEPTH_STENCIL:
    case OP_POLYGON:
    case OP_MULTISAMPLE:
    case OP_PRIM_RESTART:
    case OP_PATCH_SIZE:
    case OP_POLY_OFFSET:
    case OP_STENCIL:
    case OP_DEPTH_BOUNDS:
    case OP_STATE:
    case OP_SAMP_POOL:
    case OP_SEP_SAMPLER:
    case OP_PUSH_CONSTANTS:
        return true;
    default:
        return false;
    }
}

/* A GPU fault: the GPU may be several submits behind, so the last 4096
   records the recorder holds up to hi, without the state-only ones. */
void fr_dump_writes(uint32_t qi, uint64_t hi, const char *why)
{
    fr_dump_range(qi, 1, hi, why, 4096u, true);
}

void fr_dump_range(uint32_t qi, uint64_t lo, uint64_t hi, const char *why, uint32_t max,
                   bool writes)
{
    if (qi >= FR_QUEUES || hi < lo) {
        return;
    }
    const NvnQueueHost *q = &g_nvn.queues[qi];
    if (hi > q->records) {
        hi = q->records;
    }
    uint64_t oldest = q->records >= FR_N ? q->records - FR_N + 1 : 1;
    if (lo < oldest) {
        lo = oldest;
    }
    if (hi - lo + 1 > max) {
        lo = hi - max + 1;
    }
    O2N_INFO("NVN flight recorder: queue %u records %lu-%lu (%s)%s", qi + 1, (unsigned long)lo,
             (unsigned long)hi, why, writes ? "; records that only set state left out" : "");
    for (uint64_t i = lo; i <= hi; i++) {
        uint8_t buf[512];
        memset(buf, 0, sizeof(buf));
        uint32_t op, size, kept;
        int k = fr_get(qi, i, &op, &size, buf, sizeof(buf), &kept);
        if (!k || (writes && fr_state_only(op))) {
            continue;
        }
        const char *name = op < OP_COUNT && k_op_name[op] ? k_op_name[op] : "?";
        if (op == OP_PROGRAM) {
            /* Not the program slot's keys now (it may hold another program
               since): the keys this record had at replay, if they are still
               in the work ring. */
            char d[192];
            bool have = nvn_work_keys(qi, i, d, sizeof(d));
            if (k == 1 && kept >= sizeof(RecProgram)) {
                const RecProgram *pr = (const RecProgram *)buf;
                O2N_INFO("NVN fr q%u #%lu program: slot %u stages 0x%x%s%s",
                         qi + 1, (unsigned long)i, pr->prog, pr->stages, have ? ";" : "", d);
            } else {
                O2N_INFO("NVN fr q%u #%lu program: %u payload bytes (the game has reused that "
                         "command memory since)%s%s",
                         qi + 1, (unsigned long)i, size, have ? ";" : "", d);
            }
            continue;
        }
        if (k == 2) {
            O2N_INFO("NVN fr q%u #%lu %s: %u payload bytes (the game has reused that command "
                     "memory since)",
                     qi + 1, (unsigned long)i, name, size);
            continue;
        }
        char d[200];
        cap_format(d, sizeof(d), op, buf, kept);
        O2N_INFO("NVN fr q%u #%lu %s%s: %s", qi + 1, (unsigned long)i, name,
                 size > kept ? " (truncated)" : "", d);
    }
}
