#include "o2n/nvn_cmd.h"

#include "o2n/util.h"

#define ADDR_MASK O2N_NVN_CTL_ADDR_MASK
#define LEN_MASK O2N_NVN_CTL_LEN_MASK

static uint64_t piece_entry(const uint8_t *addr, uint64_t len)
{
    return O2N_NVN_CTL_PIECE << 62 | (len >> 3) << 44 | ((uint64_t)(uintptr_t)addr >> 3);
}

static uint64_t link_entry(const uint8_t *addr)
{
    return O2N_NVN_CTL_LINK << 62 | ((uint64_t)(uintptr_t)addr >> 3);
}

void o2n_nvn_cmd_init(O2nNvnCmd *c, void *dev)
{
    uint64_t game10 = c->game10;
    uint8_t *p = (uint8_t *)c;
    for (size_t i = 0; i < sizeof(*c); i++) {
        p[i] = 0;
    }
    c->game10 = game10;
    c->magic = O2N_NVN_CMD_MAGIC;
    c->dev = dev;
}

void o2n_nvn_cmd_set_callback(O2nNvnCmd *c, O2nNvnMemCb cb)
{
    c->cb = cb;
}

void o2n_nvn_cmd_set_callback_data(O2nNvnCmd *c, void *data)
{
    c->cb_data = data;
}

static bool ctl_room(const O2nNvnCmd *c, size_t n)
{
    return c->ctl && (size_t)(c->ctl_end - c->ctl) >= n;
}

static void call_cb(O2nNvnCmd *c, int event, size_t min)
{
    if (!c->cb) {
        return;
    }
    c->cb_depth++;
    c->cb((void *)c, event, min, c->cb_data);
    c->cb_depth--;
}

/* Writes one entry and keeps 8 bytes after it for the link or end that
   follows. Asks the game for control memory when there is no room. */
static bool ctl_put(O2nNvnCmd *c, uint64_t e)
{
    if (!ctl_room(c, 16)) {
        call_cb(c, O2N_NVN_OUT_OF_CONTROL_MEMORY, 16);
        if (!ctl_room(c, 16)) {
            return false;
        }
    }
    if (!c->handle) {
        c->handle = (uint64_t *)c->ctl;
    }
    *(uint64_t *)c->ctl = e;
    c->ctl += 8;
    c->ctl_used += 8;
    return true;
}

static void close_piece(O2nNvnCmd *c, bool defer)
{
    if (!c->piece) {
        return;
    }
    uint64_t len = (uint64_t)(c->cur - c->piece);
    uint64_t e = piece_entry(c->piece, len);
    c->piece = NULL;
    if (len == 0) {
        return;
    }
    if (defer) {
        c->pending = e;
    } else if (!ctl_put(c, e)) {
        c->drops++;
    }
}

static void flush_pending(O2nNvnCmd *c)
{
    if (c->pending) {
        uint64_t e = c->pending;
        c->pending = 0;
        if (!ctl_put(c, e)) {
            c->drops++;
        }
    }
}

void o2n_nvn_cmd_add_command(O2nNvnCmd *c, void *mem, size_t size)
{
    /* Inside a game call: the control entry of the piece this ends is
       written at the next record, not here, so that the game's
       control-memory callback never runs inside this call. */
    if (c->recording) {
        close_piece(c, true);
    }
    uint8_t *m = (uint8_t *)mem;
    uintptr_t a = ((uintptr_t)m + 7) & ~(uintptr_t)7;
    size_t skip = (size_t)(a - (uintptr_t)m);
    c->cur = (uint8_t *)a;
    c->end = (uint8_t *)a + (size > skip ? (size - skip) & ~(size_t)7 : 0);
    c->cmd_size = size;
    c->cmd_used = 0;
}

void o2n_nvn_cmd_add_control(O2nNvnCmd *c, void *mem, size_t size)
{
    uint8_t *m = (uint8_t *)mem;
    uintptr_t a = ((uintptr_t)m + 7) & ~(uintptr_t)7;
    size_t skip = (size_t)(a - (uintptr_t)m);
    size_t n = size > skip ? (size - skip) & ~(size_t)7 : 0;
    /* A list already in the old block goes on in the new one. */
    if (c->recording && c->handle && ctl_room(c, 8) && n >= 8) {
        *(uint64_t *)c->ctl = link_entry((uint8_t *)a);
        c->ctl += 8;
    }
    c->ctl = (uint8_t *)a;
    c->ctl_end = (uint8_t *)a + n;
    c->ctl_size = size;
    c->ctl_used = 0;
}

void o2n_nvn_cmd_begin(O2nNvnCmd *c)
{
    c->recording = 1;
    c->handle = NULL;
    c->piece = NULL;
    c->pending = 0;
}

uint64_t o2n_nvn_cmd_end(O2nNvnCmd *c)
{
    if (!c->recording) {
        return 0;
    }
    flush_pending(c);
    close_piece(c, false);
    c->recording = 0;
    if (!ctl_room(c, 8)) {
        call_cb(c, O2N_NVN_OUT_OF_CONTROL_MEMORY, 8);
        if (!ctl_room(c, 8)) {
            c->handle = NULL;
            return 0;
        }
    }
    if (!c->handle) {
        c->handle = (uint64_t *)c->ctl;
    }
    *(uint64_t *)c->ctl = 0;
    c->ctl += 8;
    c->ctl_used += 8;
    uint64_t h = (uint64_t)(uintptr_t)c->handle;
    c->handle = NULL;
    return h;
}

void *o2n_nvn_cmd_put(O2nNvnCmd *c, uint32_t op, uint32_t payload)
{
    if (!c->recording) {
        c->drops++;
        return NULL;
    }
    size_t n = ((size_t)payload + 8 + 7) & ~(size_t)7;
    if (n > O2N_NVN_REC_MAX) {
        c->drops++;
        return NULL;
    }
    flush_pending(c);
    if ((size_t)(c->end - c->cur) < n || !c->cur) {
        close_piece(c, false);
        call_cb(c, O2N_NVN_OUT_OF_COMMAND_MEMORY, n);
        flush_pending(c);
        if (!c->cur || (size_t)(c->end - c->cur) < n) {
            c->drops++;
            return NULL;
        }
    }
    if (c->piece && (uint64_t)(c->cur - c->piece) + n > O2N_NVN_PIECE_MAX) {
        close_piece(c, false);
    }
    if (!c->piece) {
        c->piece = c->cur;
    }
    uint32_t *h = (uint32_t *)c->cur;
    h[0] = op;
    h[1] = (uint32_t)n;
    c->cur += n;
    c->cmd_used += n;
    return h + 2;
}

int o2n_nvn_cmd_push(O2nNvnCmd *c, uint32_t op, uint32_t domain, uint64_t block,
                     uint64_t off, uint64_t size, const void *data)
{
    if (domain > 1) {
        return O2N_NVN_PUSH_BAD_DOMAIN;
    }
    uint64_t blocks = domain == 0 ? O2N_NVN_PUSH_BLOCKS_GFX : O2N_NVN_PUSH_BLOCKS_COMPUTE;
    if (block >= blocks) {
        return O2N_NVN_PUSH_BAD_BLOCK;
    }
    /* off + size cannot wrap: off must be inside the block first. deko3d
       pushes constant words, so both ends are 4-byte aligned. */
    if (!data || off > O2N_NVN_PUSH_SIZE || size > O2N_NVN_PUSH_SIZE - off ||
        (off & 3) || (size & 3)) {
        return O2N_NVN_PUSH_BAD_RANGE;
    }
    RecPush *r = o2n_nvn_cmd_put(c, op, (uint32_t)(sizeof(RecPush) + size));
    if (!r) {
        return O2N_NVN_PUSH_DROPPED;
    }
    r->domain = domain;
    r->block = (uint32_t)block;
    r->off = (uint32_t)off;
    r->size = (uint32_t)size;
    o2n_memcpy(r->data, data, (size_t)size);
    return O2N_NVN_PUSH_OK;
}

bool o2n_nvn_cmd_call(O2nNvnCmd *c, uint64_t handle)
{
    if (!c->recording || !handle || (handle & 7)) {
        return false;
    }
    flush_pending(c);
    close_piece(c, false);
    const uint64_t *e = (const uint64_t *)(uintptr_t)handle;
    for (uint32_t steps = 0; e && ((uintptr_t)e & 7) == 0; steps++) {
        if (steps > O2N_NVN_WALK_MAX_ENTRIES) {
            return false;
        }
        uint64_t v = *e;
        if (v == 0) {
            return true;
        }
        uint64_t kind = v >> 62;
        if (kind == O2N_NVN_CTL_LINK) {
            e = (const uint64_t *)(uintptr_t)((v & ADDR_MASK) << 3);
            continue;
        }
        if (kind != O2N_NVN_CTL_PIECE) {
            return false;
        }
        if (!ctl_put(c, v)) {
            c->drops++;
            return false;
        }
        e++;
    }
    return false;
}

typedef struct {
    O2nNvnCmd *c;
    bool ok;
} CopyCtx;

static void copy_rec(void *ctx, uint32_t op, const void *payload, uint32_t size)
{
    CopyCtx *k = ctx;
    void *p = o2n_nvn_cmd_put(k->c, op, size);
    if (!p) {
        k->ok = false;
        return;
    }
    o2n_memcpy(p, payload, size);
}

bool o2n_nvn_cmd_copy(O2nNvnCmd *c, uint64_t handle)
{
    if (!c->recording || !handle || (handle & 7)) {
        return false;
    }
    CopyCtx k = {c, true};
    O2nNvnWalk w;
    o2n_nvn_cmd_walk(handle, copy_rec, &k, &w);
    return k.ok && !w.bad;
}

size_t o2n_nvn_cmd_command_free(const O2nNvnCmd *c)
{
    return c->cur && c->end > c->cur ? (size_t)(c->end - c->cur) : 0;
}

size_t o2n_nvn_cmd_control_free(const O2nNvnCmd *c)
{
    return c->ctl && c->ctl_end > c->ctl ? (size_t)(c->ctl_end - c->ctl) : 0;
}

void o2n_nvn_cmd_walk(uint64_t handle, O2nNvnRecFn fn, void *ctx, O2nNvnWalk *out)
{
    o2n_nvn_cmd_walk_inline(handle, fn, ctx, out);
}
