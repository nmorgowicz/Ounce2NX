/* The draw dump (nvn_drawdump.h). Service thread only. */
#include "nvn_drawdump.h"
#include "nvn_flight.h"
#include "nvn_progress.h"

#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "o2n/boot.h"
#include "o2n/config.h"
#include "o2n/gate.h"
#include "o2n/gfx.h"
#include "o2n/log.h"
#include "o2n/nvn_fmt.h"
#include "o2n/nvn_pack.h"
#include "o2n/util.h"

/* --- draw dump (diagnostic) ------------------------------------------------------------
 *
 * Started by the game folder's O2N_DRAWDUMP_NAME, or the shared
 * O2N_DRAWDUMP_FILE of older titles ("after M frames N"), whatever
 * the diagnostics setting: from the game's present M on, for N presents,
 * every record replayed on any queue goes to logs/draw-dump.bin as its text
 * line (cap_format, with texture sizes and formats). Each draw also gets its
 * index data, the vertices it reads from every bound vertex buffer (its index
 * range) and the vertex and fragment stages' bound uniform buffers; each
 * texture bind gets its sampler descriptor. For a glitch that shows for a
 * frame or two in hundreds and needs the numbers the draws had then: the
 * frame capture logs one fixed frame and only the first words of a buffer.
 * The file is written in pieces of DD_BUF bytes from the service thread
 * (each write stalls the game) and stops at DD_FILE_MAX. The card file is
 * deleted when the dump starts, so a later start keeps this dump.
 *
 * File: "O2NDRAW1", then entries {u32 tag, u32 bytes that follow (a multiple
 * of 4)}: tag 1 a record {u32 queue, u32 op, u64 present, u64 record, text},
 * tag 2 memory {u32 kind, u32 stage or slot, u64 GPU address, u32 bytes, u32
 * stride, i32 first vertex, u32 queue, the bytes}, tag 3 a present {u64 n}.
 * Kinds: 1 index data, 2 vertices, 3 uniform buffer, 4 sampler descriptor,
 * 5 an inline uniform buffer update (its bytes, at the buffer address plus the
 * offset), 6 storage buffer, 7 indirect draw arguments. Kind | 0x100: the same bytes as the last entry with this address
 * and byte count; no bytes follow.
 *
 * "on kept frames N" starts it at the game's first draw into a texture it
 * finalized before (o2n/texkeep.h; one title's unlock screens), "on shader
 * K frames N" at the first draw with shader key K (16 hex digits) in its
 * vertex or fragment stage, "on size WxH frames N" at the first write into
 * a texture of that size (a pass that draws into it, a clear, a copy into it
 * or an image bind), "on sticks frames N" when both sticks of a connected
 * controller are pressed in (read at each present from the game's HID shared
 * memory, g_o2n_hid_shmem: the user starts it on the picture they see); N
 * presents then. Each of these four may end in " after M": the event counts
 * only from present M on. At its end the textures its draws read (fragment
 * stage) or drew into, the DD_TEX_MAX used last, are read back after the
 * game's queues went idle, the one used last first (a frame reads about 260
 * in one title, and its UI, drawn last, is what a viewer saw), their first
 * level (at most DD_TEX_BYTES, rows from the top): tag 4 {u32 slot, width, rows read,
 * height, NVN format, block width, block height, bytes per block, first
 * width, first height (made smaller in place: o2n_nvn_abi full_w), flags
 * (1 finalized, 2 gone or changed since, 4 read failed, 8 left out: the
 * dump's DD_TEX_TOTAL bytes were used up), u32 0, u64 GPU
 * address}, then the rows, packed. A texture drawn once and read for many
 * frames (a capture) holds then what its readers saw. */
#define DD_BUF (2u << 20)
#define DD_FILE_MAX (512ull << 20)
#define DD_VB_MAX (256u << 10) /* vertex bytes of one buffer for one draw */
#define DD_UBO_MAX (64u << 10)
#define DD_IDX_MAX (64u << 10)

enum { DD_TAG_REC = 1, DD_TAG_MEM = 2, DD_TAG_PRESENT = 3, DD_TAG_TEX = 4 };
#define DD_TEX_MAX 512u
#define DD_TEX_BYTES (8u << 20)
#define DD_TEX_TOTAL (48ull << 20) /* all of a dump's texels: the card write stalls the game */
#define DD_TEX_SMALL (1u << 20)    /* read back before the bigger ones */
enum {
    DD_MEM_INDEX = 1,
    DD_MEM_VERTEX = 2,
    DD_MEM_UBO = 3,
    DD_MEM_SAMPLER = 4,
    DD_MEM_UBO_UPDATE = 5,
    DD_MEM_SSBO = 6,
    DD_MEM_INDIRECT = 7,
    DD_MEM_TEXTURE = 8, /* the texture descriptor a handle names, as the GPU reads it */
    DD_MEM_SAME = 0x100,
};
#define DD_SEEN 4096u /* power of two */

typedef struct {
    uint32_t kind, slot;
    uint64_t addr;
    uint32_t size, stride;
    int32_t first;
    uint32_t queue;
} DdMem;

typedef struct {
    uint32_t slot, w, h, fmt;
    uint64_t gpu;
    uint64_t last; /* g_dd.tex_seq at its last use */
} DdTex;

/* While a triggered dump waits: the last DD_RING writes and program binds
   (render targets, clears, copies, compute, resolves), so the dump also
   shows what came just before its trigger (a picture written into a
   texture before the first draw that reads it). */
#define DD_RING 2048u
#define DD_STICKS_FRAMES 2u /* the draw_dump_sticks setting's dump */
#define DD_RING_TEXT 152u
typedef struct {
    uint32_t queue, op;
    uint64_t present, record;
    char text[DD_RING_TEXT];
} DdRing;

static struct {
    uint8_t state; /* 0 not looked for, 1 armed, 2 dumping, 3 off */
    uint8_t trig;  /* 0 at present `from`, 1 the first draw into a kept texture, 2 shader,
                      3 the first write into a texture of size w x h, 4 both sticks in */
    uint32_t w, h; /* trig 3 */
    uint64_t not_before; /* triggers 1-4: no start before this present ("after M") */
    uint8_t pad_told; /* trig 4: 1 told that the controller states read, 2 that they do not */
    bool failed;
    uint64_t from, to, bytes, recs, draws;
    uint64_t key, frames;
    uint32_t ntex;
    uint64_t tex_seq;
    DdTex tex[DD_TEX_MAX];
    FILE *f;
    uint8_t *buf;
    uint32_t used;
    uint64_t vb[NVN_MAX_QUEUES][16][2]; /* per queue and slot: address, size */
    uint32_t stride[NVN_MAX_QUEUES][16], divisor[NVN_MAX_QUEUES][16];
    uint64_t *seen; /* DD_SEEN x {address, byte count, hash} of written memory */
    DdRing *ring;   /* DD_RING entries while armed with a trigger, else NULL */
    uint32_t ring_n; /* entries written so far (the ring holds the last DD_RING) */
} g_dd;

/* The record extras of the draw dump (g_rx), after each change of its
   state, trigger or ring. */
static void dd_rx_update(void)
{
    rx_set(RX_DD_VB, g_dd.state == 1 || g_dd.state == 2);
    rx_set(RX_DD, g_dd.state == 2 ||
                      (g_dd.state == 1 && (g_dd.trig == 2 || g_dd.trig == 3 || g_dd.ring)));
}

static void dd_flush(void)
{
    if (g_dd.used && !g_dd.failed &&
        (fwrite(g_dd.buf, g_dd.used, 1, g_dd.f) != 1 || fflush(g_dd.f) != 0)) {
        g_dd.failed = true;
        O2N_ERR("NVN draw dump: a write to the card failed; the dump stops");
    }
    if (g_dd.used && !g_dd.failed) {
        fsync(fileno(g_dd.f)); /* what is written survives a crash later on */
    }
    g_dd.used = 0;
}

static void dd_put(const void *p, uint32_t n)
{
    const uint8_t *s = p;
    while (n && !g_dd.failed) {
        uint32_t k = DD_BUF - g_dd.used < n ? DD_BUF - g_dd.used : n;
        memcpy(g_dd.buf + g_dd.used, s, k);
        g_dd.used += k;
        s += k;
        n -= k;
        if (g_dd.used == DD_BUF) {
            dd_flush();
        }
    }
}

static void dd_entry(uint32_t tag, const void *hdr, uint32_t hn, const void *data, uint32_t dn)
{
    static const uint8_t pad[4];
    uint32_t len = (hn + dn + 3u) & ~3u;
    const uint32_t h[2] = {tag, len};
    dd_put(h, sizeof(h));
    dd_put(hdr, hn);
    if (dn) {
        dd_put(data, dn);
    }
    dd_put(pad, len - hn - dn);
    g_dd.bytes += sizeof(h) + len;
}

/* Writes size bytes at GPU address addr (CPU pointer p, or looked up when
   NULL); bytes already written for this address unchanged get a header only. */
static void dd_mem_at(const NvnQueueHost *q, uint32_t kind, uint32_t slot, uint64_t addr,
                      const void *p, uint32_t size, uint32_t stride, int32_t first)
{
    if (!p && addr && size) {
        p = cap_cpu(addr, size);
    }
    DdMem m = {kind, slot, addr, p ? size : 0, stride, first, (uint32_t)(q - g_nvn.queues) + 1};
    if (p && size >= 64 && g_dd.seen) {
        uint64_t h = 0xcbf29ce484222325ull;
        const uint8_t *b = p;
        for (uint32_t i = 0; i < size; i++) {
            h = (h ^ b[i]) * 0x100000001b3ull;
        }
        uint64_t *e = g_dd.seen + 3 * (((addr >> 4) ^ (addr >> 20) ^ size) & (DD_SEEN - 1));
        if (e[0] == addr && e[1] == size && e[2] == h) {
            m.kind |= DD_MEM_SAME;
            dd_entry(DD_TAG_MEM, &m, sizeof(m), NULL, 0);
            return;
        }
        e[0] = addr;
        e[1] = size;
        e[2] = h;
    }
    dd_entry(DD_TAG_MEM, &m, sizeof(m), p, m.size);
}

static void dd_mem(const NvnQueueHost *q, uint32_t kind, uint32_t slot, uint64_t addr,
                   uint32_t size, uint32_t stride, int32_t first)
{
    dd_mem_at(q, kind, slot, addr, NULL, size, stride, first);
}

/* A texture a dumped draw read or drew into, for the read-back at the end:
   the list keeps the DD_TEX_MAX used last. */
static void dd_tex_add(uint32_t slot)
{
    const NvnTexHost *h = slot ? nvn_tex_host(slot) : NULL;
    if (!h || !h->ok || h->buffer) {
        return;
    }
    uint64_t seq = ++g_dd.tex_seq;
    uint32_t oldest = 0;
    for (uint32_t i = 0; i < g_dd.ntex; i++) {
        DdTex *t = &g_dd.tex[i];
        if (t->slot == slot && t->w == h->width && t->h == h->height && t->fmt == h->format) {
            t->last = seq;
            return;
        }
        if (t->last < g_dd.tex[oldest].last) {
            oldest = i;
        }
    }
    DdTex e = {slot, h->width, h->height, h->format, h->gpu, seq};
    if (g_dd.ntex < DD_TEX_MAX) {
        g_dd.tex[g_dd.ntex++] = e;
    } else {
        g_dd.tex[oldest] = e;
    }
}

/* At the end: each texture's first level as the CPU reads it back. */
static void dd_texels(void)
{
    if (!g_dd.ntex || g_dd.failed) {
        return;
    }
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        if (g_nvn.queues[i].q) {
            dkQueueWaitIdle(g_nvn.queues[i].q); /* the dumped frames' work is done */
        }
    }
    /* The small ones first (an effect's noise or mask texture: a few big
       frame targets used the DD_TEX_TOTAL bytes up before them), then the
       one used last first: the bytes run out on the textures used first. */
    static uint16_t order[DD_TEX_MAX];
    static bool big[DD_TEX_MAX];
    for (uint32_t i = 0; i < g_dd.ntex; i++) {
        const DdTex *t = &g_dd.tex[i];
        const O2nNvnFormat *f = o2n_nvn_format(t->fmt);
        uint32_t bw = 1, bh = 1, bpb = f ? o2n_dk_format_block(f->image, &bw, &bh) : 0;
        big[i] = (uint64_t)((t->w + bw - 1) / bw) * bpb * ((t->h + bh - 1) / bh) > DD_TEX_SMALL;
        uint32_t j = i;
        for (; j && (big[order[j - 1]] > big[i] ||
                     (big[order[j - 1]] == big[i] && g_dd.tex[order[j - 1]].last < t->last));
             j--) {
            order[j] = order[j - 1];
        }
        order[j] = (uint16_t)i;
    }
    uint8_t *buf = malloc(DD_TEX_BYTES);
    uint32_t got = 0;
    uint64_t left = DD_TEX_TOTAL;
    for (uint32_t i = 0; i < g_dd.ntex; i++) {
        const DdTex *t = &g_dd.tex[order[i]];
        const NvnTexHost *h = nvn_tex_host(t->slot);
        const O2nNvnFormat *f = o2n_nvn_format(t->fmt);
        uint32_t bw = 1, bh = 1, bpb = f ? o2n_dk_format_block(f->image, &bw, &bh) : 0;
        struct {
            uint32_t slot, w, rows, h, fmt, bw, bh, bpb, full_w, full_h, flags, zero;
            uint64_t gpu;
        } hd = {t->slot, t->w, 0, t->h, t->fmt, bw, bh, bpb, 0, 0, 0, 0, t->gpu};
        uint64_t row = bpb ? (uint64_t)((t->w + bw - 1) / bw) * bpb : 0;
        bool same = h && h->ok && h->width == t->w && h->height == t->h && h->format == t->fmt &&
                    h->gpu == t->gpu;
        if (!same) {
            hd.flags |= 2;
        } else {
            hd.full_w = h->full_w;
            hd.full_h = h->full_h;
            hd.flags |= h->fini ? 1 : 0;
        }
        uint64_t total = 0;
        /* Not depth or stencil, multisampled or 3D: a copy to a buffer may fault. */
        bool can = same && buf && row && !(f->flags & O2N_FMT_DEPTH) && h->samples <= 1 &&
                   h->target != NVN_TARGET_3D;
        if (can && left < row) {
            hd.flags |= 8;
            can = false;
        }
        if (can) {
            uint64_t blocks = (t->h + bh - 1) / bh;
            uint64_t cap = left < DD_TEX_BYTES ? left : DD_TEX_BYTES;
            uint64_t take = cap / row < blocks ? cap / row : blocks;
            uint64_t rows = take * bh < t->h ? take * bh : t->h;
            NvnCopyRegion rg = {0, 0, 0, (int32_t)t->w, (int32_t)rows, 1};
            if (take && texels(t->slot, true, NULL, &rg, NULL, buf, 0, 0, NULL) == 0) {
                hd.rows = (uint32_t)rg.height;
                total = take * row;
                left -= total;
                got++;
            } else {
                hd.flags |= 4;
            }
        }
        dd_entry(DD_TAG_TEX, &hd, sizeof(hd), total ? buf : NULL, (uint32_t)total);
    }
    free(buf);
    O2N_INFO("NVN draw dump: %u of %u textures its draws used read back", got, g_dd.ntex);
}

static void dd_close(void)
{
    dd_flush(); /* the records are on the card before the read-back starts */
    dd_texels();
    dd_flush();
    bool ok = !g_dd.failed;
    ok &= fclose(g_dd.f) == 0;
    free(g_dd.buf);
    free(g_dd.seen);
    g_dd.f = NULL;
    g_dd.buf = NULL;
    g_dd.seen = NULL;
    g_dd.state = 3;
    dd_rx_update();
    O2N_INFO("NVN draw dump: %s %lu records, %lu draws, %lu KiB (presents %lu to %lu) to "
             "%s/draw-dump.bin",
             ok ? "wrote" : "could not write all of", (unsigned long)g_dd.recs,
             (unsigned long)g_dd.draws, (unsigned long)(g_dd.bytes >> 10),
             (unsigned long)g_dd.from, (unsigned long)g_dd.to, o2n_log_dir());
}

/* The request file the dump was started by ("" for Glitch capture). */
static char g_dd_request[O2N_PATH_MAX + 32];

static void dd_start(uint64_t n)
{
    g_dd.buf = malloc(DD_BUF);
    g_dd.seen = calloc(DD_SEEN * 3, sizeof(uint64_t));
    g_dd.f = g_dd.buf && g_dd.seen ? log_fopen("draw-dump.bin", "wb") : NULL;
    if (!g_dd.f) {
        free(g_dd.buf);
        free(g_dd.seen);
        g_dd.buf = NULL;
        g_dd.seen = NULL;
        g_dd.state = 3;
        free(g_dd.ring);
        g_dd.ring = NULL;
        dd_rx_update();
        O2N_ERR("NVN draw dump: no memory or no file for it; no dump");
        return;
    }
    g_dd.state = 2;
    g_dd.from = n;
    if (g_dd.trig) {
        g_dd.to = n + g_dd.frames;
    }
    /* Once only: a later start must not overwrite this dump. */
    if (g_dd_request[0]) {
        remove(g_dd_request);
    }
    dd_put("O2NDRAW1", 8);
    uint32_t kept = 0;
    if (g_dd.ring) {
        kept = g_dd.ring_n < DD_RING ? g_dd.ring_n : DD_RING;
        for (uint32_t i = g_dd.ring_n - kept; i != g_dd.ring_n; i++) {
            const DdRing *e = &g_dd.ring[i % DD_RING];
            char line[DD_RING_TEXT + 16];
            int len = o2n_snprintf(line, sizeof(line), "before start: %s", e->text);
            struct {
                uint32_t queue, op;
                uint64_t present, record;
            } h = {e->queue, e->op, e->present, e->record};
            dd_entry(DD_TAG_REC, &h, sizeof(h), line, len > 0 ? (uint32_t)strlen(line) : 0);
        }
        free(g_dd.ring);
        g_dd.ring = NULL;
    }
    dd_rx_update();
    O2N_INFO("NVN draw dump: started at present %lu (%u earlier writes and program binds "
             "first)",
             (unsigned long)n, kept);
}

/* target_view: the game draws into a texture it finalized before. */
void dd_kept(uint32_t slot, const NvnTexHost *h)
{
    /* Not before the game's first present: the self-test makes one. */
    if (g_dd.state == 1 && g_dd.trig == 1 && g_presents_seen &&
        g_presents_seen >= g_dd.not_before) {
        O2N_INFO("NVN draw dump: the game draws into texture %u (%ux%u, NVN format 0x%x) after "
                 "it finalized it",
                 slot, h->width, h->height, h->format);
        dd_start(g_presents_seen);
    }
}

/* Trigger 4: 1 when both sticks are pressed in on a connected controller
   (players 1 to 8 or handheld; Pro Controller, handheld or two Joy-Con), 0
   when not, -1 when no state is readable: the game mapped no HID shared
   memory, or no lifo has a newest entry that stayed the same while it was
   read (its sampling number read before and after; libnx HidSharedMemory
   layout). */
static int dd_sticks_in(void)
{
    uint64_t a = __atomic_load_n(&g_o2n_hid_shmem, __ATOMIC_ACQUIRE);
    if (!a) {
        return -1;
    }
    _Static_assert(sizeof(HidSharedMemory) == O2N_HID_SHMEM_SIZE, "HID shared memory size");
    const HidSharedMemory *m = (const HidSharedMemory *)(uintptr_t)a;
    const uint64_t both = HidNpadButton_StickL | HidNpadButton_StickR;
    int got = -1;
    for (uint32_t p = 0; p <= 8; p++) {
        const HidNpadInternalState *s = &m->npad.entries[p].internal_state;
        const HidNpadCommonLifo *l[3] = {&s->full_key_lifo, &s->handheld_lifo,
                                         &s->joy_dual_lifo};
        for (uint32_t i = 0; i < 3; i++) {
            const HidNpadCommonStateAtomicStorage *best = NULL;
            uint64_t best_n = 0;
            for (uint32_t k = 0; k < 17; k++) {
                const HidNpadCommonStateAtomicStorage *e = &l[i]->storage[k];
                uint64_t sn = __atomic_load_n(&e->sampling_number, __ATOMIC_ACQUIRE);
                if (sn && sn >= best_n) {
                    best = e;
                    best_n = sn;
                }
            }
            if (!best) {
                continue;
            }
            uint64_t buttons = __atomic_load_n(&best->state.buttons, __ATOMIC_ACQUIRE);
            uint32_t attr = __atomic_load_n(&best->state.attributes, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&best->sampling_number, __ATOMIC_ACQUIRE) != best_n) {
                continue; /* written again while read */
            }
            if (got < 0) {
                got = 0;
            }
            if ((attr & HidNpadAttribute_IsConnected) && (buttons & both) == both) {
                return 1;
            }
        }
    }
    return got;
}

static void dd_present_step(uint64_t n);

/* At every game present n: arms, starts and ends the dump. */
void dd_present(uint64_t n)
{
    dd_present_step(n);
    dd_rx_update();
}

static void dd_present_step(uint64_t n)
{
    if (g_dd.state == 0) {
        g_dd.state = 3;
        /* The game folder's request; the shared one a title built before
           it read. */
        snprintf(g_dd_request, sizeof(g_dd_request), "%s/%s", g_game_dir, O2N_DRAWDUMP_NAME);
        FILE *c = g_game_dir[0] ? fopen(g_dd_request, "r") : NULL;
        if (!c) {
            snprintf(g_dd_request, sizeof(g_dd_request), "%s", O2N_DRAWDUMP_FILE);
            c = fopen(g_dd_request, "r");
        }
        if (!c) {
            g_dd_request[0] = 0;
            /* The draw_dump_sticks setting (the settings app's Glitch
               capture): "on sticks frames DD_STICKS_FRAMES" at every start
               without a card file. */
            if (g_o2n_gfx.draw_dump_sticks) {
                g_dd.trig = 4;
                g_dd.frames = DD_STICKS_FRAMES;
                g_dd.state = 1;
                O2N_INFO("NVN draw dump: draw_dump_sticks: armed for both sticks pressed in at "
                         "once, then %u presents",
                         DD_STICKS_FRAMES);
            }
            return;
        }
        char text[96];
        size_t len = fread(text, 1, sizeof(text) - 1, c);
        fclose(c);
        text[len] = 0;
        unsigned long after = 0, frames = 0, w = 0, h = 0;
        unsigned long long key = 0;
        if (sscanf(text, " after %lu frames %lu", &after, &frames) == 2 && frames) {
            g_dd.trig = 0;
            g_dd.from = after;
            g_dd.to = after + frames;
            O2N_INFO("NVN draw dump: armed for presents %lu to %lu", after, after + frames);
        } else if (sscanf(text, " on kept frames %lu", &frames) == 1 && frames) {
            g_dd.trig = 1;
            O2N_INFO("NVN draw dump: armed for the game's first draw into a texture it finalized "
                     "before, then %lu presents",
                     frames);
        } else if (sscanf(text, " on shader %llx frames %lu", &key, &frames) == 2 && key &&
                   frames) {
            g_dd.trig = 2;
            g_dd.key = key;
            O2N_INFO("NVN draw dump: armed for the first draw with shader %016llx, then %lu "
                     "presents",
                     key, frames);
        } else if (sscanf(text, " on size %lux%lu frames %lu", &w, &h, &frames) == 3 && w &&
                   h && frames) {
            g_dd.trig = 3;
            g_dd.w = (uint32_t)w;
            g_dd.h = (uint32_t)h;
            O2N_INFO("NVN draw dump: armed for the first write into a %lux%lu texture, then %lu "
                     "presents",
                     w, h, frames);
        } else if (sscanf(text, " on sticks frames %lu", &frames) == 1 && frames) {
            g_dd.trig = 4;
            O2N_INFO("NVN draw dump: armed for both sticks pressed in at once, then %lu presents",
                     frames);
        } else {
            O2N_ERR("NVN draw dump: %s must read \"after M frames N\", \"on "
                    "kept frames N\", \"on shader <16 hex digits> frames N\", \"on size WxH "
                    "frames N\" or \"on sticks frames N\" (the last four may end in \"after "
                    "M\"); no dump", g_dd_request);
            return;
        }
        /* An event trigger ending in " after M" waits for the event only from
           present M on: a texture size or shader the game also uses earlier
           (one title writes 8x8 textures each time a match loads). */
        const char *a = g_dd.trig ? strstr(text, " after ") : NULL;
        unsigned long nb = 0;
        if (a && sscanf(a, " after %lu", &nb) == 1 && nb) {
            g_dd.not_before = nb;
            O2N_INFO("NVN draw dump: the trigger counts only from present %lu on", nb);
        }
        g_dd.frames = frames;
        g_dd.state = 1;
        /* None: the dump has no history. The sticks come long after what
           they show was drawn, and the ring would cost each write its line
           until then. */
        if (g_dd.trig && g_dd.trig != 4) {
            g_dd.ring = calloc(DD_RING, sizeof(DdRing));
        }
    }
    if (g_dd.state == 1 && !g_dd.trig && n >= g_dd.from) {
        dd_start(n);
    }
    if (g_dd.state == 1 && g_dd.trig == 4 && n >= g_dd.not_before) {
        int in = dd_sticks_in();
        if (in >= 0 && g_dd.pad_told != 1) {
            g_dd.pad_told = 1;
            O2N_INFO("NVN draw dump: controller states read from present %lu on",
                     (unsigned long)n);
        }
        if (in > 0) {
            O2N_INFO("NVN draw dump: both sticks pressed in at present %lu", (unsigned long)n);
            dd_start(n);
        } else if (in < 0 && !g_dd.pad_told && n >= 600) {
            g_dd.pad_told = 2;
            O2N_ERR("NVN draw dump: no controller state readable in the game's HID shared memory "
                    "(%s) at present %lu; the sticks cannot start the dump",
                    g_o2n_hid_shmem ? "mapped" : "not mapped", (unsigned long)n);
        }
    }
    if (g_dd.state == 2) {
        dd_entry(DD_TAG_PRESENT, &n, sizeof(n), NULL, 0);
        if (n >= g_dd.to || g_dd.failed || g_dd.bytes >= DD_FILE_MAX) {
            dd_close();
        }
    }
}

static bool dd_ring_op(uint32_t op)
{
    return op == OP_RENDER_TARGETS || op == OP_CLEAR_COLOR || op == OP_CLEAR_DS ||
           op == OP_CLEAR_TEX || op == OP_CLEAR_BUF || op == OP_COPY_BUF || op == OP_COPY_B2T ||
           op == OP_COPY_T2T || op == OP_COPY_T2B || op == OP_DISPATCH ||
           op == OP_DISPATCH_INDIRECT || op == OP_RESOLVE || op == OP_IMAGE || op == OP_PROGRAM;
}

static bool dd_is_draw(uint32_t op)
{
    return op == OP_DRAW || op == OP_DRAW_IDX || op == OP_DRAW_INDIRECT ||
           op == OP_DRAW_IDX_INDIRECT || op == OP_MULTI_DRAW_COUNT;
}

/* Trigger 3: whether texture slot has the size the dump waits for. */
static bool dd_size_is(uint32_t slot)
{
    const NvnTexHost *t = slot ? nvn_tex_host(slot) : NULL;
    return t && t->width == g_dd.w && t->height == g_dd.h;
}

/* Trigger 3: whether the record writes into a texture of that size. */
static bool dd_writes_size(uint32_t op, const void *pl)
{
    switch (op) {
    case OP_RENDER_TARGETS: {
        const RecRenderTargets *r = pl;
        for (uint32_t i = 0; i < r->ncolor && i < 8; i++) {
            if (dd_size_is(r->color[i].tex)) {
                return true;
            }
        }
        return dd_size_is(r->depth.tex);
    }
    case OP_CLEAR_TEX:
        return dd_size_is(((const RecClearTex *)pl)->dst.tex);
    case OP_COPY_T2T:
        return dd_size_is(((const RecCopyT2T *)pl)->dst.tex);
    case OP_COPY_B2T:
        return dd_size_is(((const RecCopyB2T *)pl)->dst.tex);
    case OP_IMAGE: {
        const NvnRegEntry *e = nvn_reg_find_image((uint32_t)(((const RecHandle *)pl)->handle &
                                                             0xFFFFFu));
        return e && dd_size_is(e->slot);
    }
    default:
        return false;
    }
}

/* After the present gate's choice for a record of a frame not shown: the
   dump marks each write and program bind (the ring's records) and each draw
   whose fate differs from the record marked before it on that queue as left
   out or run; an armed dump's ring adds the mark to the record's line. */
static uint8_t g_dd_fate[NVN_MAX_QUEUES]; /* the last mark: 0 none, 1 runs, 2 left out */

void dd_gate(const NvnQueueHost *q, uint32_t op, bool dropped)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    bool ring = dd_ring_op(op);
    if (g_dd.state == 1 && g_dd.ring && ring && g_dd.ring_n) {
        DdRing *e = &g_dd.ring[(g_dd.ring_n - 1) % DD_RING];
        if (e->record == q->records && e->queue == qi + 1) {
            const char *m = dropped ? " [not shown: left out]" : " [not shown: runs]";
            size_t len = strlen(e->text), ml = strlen(m);
            len = len + ml < DD_RING_TEXT ? len : DD_RING_TEXT - 1 - ml;
            memcpy(e->text + len, m, ml + 1);
        }
        return;
    }
    if (g_dd.state != 2 || qi >= NVN_MAX_QUEUES) {
        return;
    }
    uint8_t fate = dropped ? 2 : 1;
    if (!ring && !(dd_is_draw(op) && g_dd_fate[qi] != fate)) {
        return;
    }
    g_dd_fate[qi] = fate;
    static const char run[] = "present gate: frame not shown: runs";
    static const char out[] = "present gate: frame not shown: left out";
    struct {
        uint32_t queue, op;
        uint64_t present, record;
    } h = {qi + 1, op, g_presents_seen, q->records};
    dd_entry(DD_TAG_REC, &h, sizeof(h), dropped ? out : run,
             (uint32_t)(dropped ? sizeof(out) : sizeof(run)) - 1);
}

/* The vertex buffer bindings, which the dump's draws print: kept while the
   dump is armed or runs (RX_DD_VB). */
void dd_vb(const NvnQueueHost *q, uint32_t op, const void *pl)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    if (qi >= NVN_MAX_QUEUES) {
        return;
    }
    if (op == OP_VBUF) {
        const RecBuffer *r = pl;
        if (r->slot < 16) {
            g_dd.vb[qi][r->slot][0] = r->addr;
            g_dd.vb[qi][r->slot][1] = r->size;
        }
    } else if (op == OP_VSTREAM) {
        const RecWords *r = pl; /* DkVtxBufferState: stride, divisor (0: per vertex) */
        for (uint32_t i = 0; i < 16; i++) {
            g_dd.stride[qi][i] = i < r->n ? r->words[2 * i] : 0;
            g_dd.divisor[qi][i] = i < r->n ? r->words[2 * i + 1] : 0;
        }
    }
}

void dd_record(const NvnQueueHost *q, uint32_t op, const void *pl, uint32_t size)
{
    uint32_t qi = (uint32_t)(q - g_nvn.queues);
    if (qi < NVN_MAX_QUEUES && !q->rs.unshown) {
        g_dd_fate[qi] = 0;
    }
    dd_vb(q, op, pl);
    if (g_dd.state == 1 && g_dd.trig == 3 && g_presents_seen &&
        g_presents_seen >= g_dd.not_before && dd_writes_size(op, pl)) {
        O2N_INFO("NVN draw dump: a write into a %ux%u texture (%s)", g_dd.w, g_dd.h,
                 op < OP_COUNT && k_op_name[op] ? k_op_name[op] : "?");
        dd_start(g_presents_seen);
    }
    if (g_dd.state == 1 && g_dd.ring && dd_ring_op(op)) {
        DdRing *e = &g_dd.ring[g_dd.ring_n++ % DD_RING];
        e->queue = qi + 1;
        e->op = op;
        e->present = g_presents_seen;
        e->record = q->records;
        size_t len = (size_t)o2n_snprintf(e->text, sizeof(e->text), "%s: ",
                                          op < OP_COUNT && k_op_name[op] ? k_op_name[op] : "?");
        cap_format(e->text + len, sizeof(e->text) - len, op, pl, size);
    }
    if (g_dd.state == 1 && g_dd.trig == 2 && g_presents_seen >= g_dd.not_before &&
        (op == OP_DRAW || op == OP_DRAW_IDX || op == OP_DRAW_INDIRECT ||
         op == OP_DRAW_IDX_INDIRECT) &&
        nvn_prog_has(&q->rs, g_dd.key)) {
        dd_start(g_presents_seen);
    }
    if (g_dd.state != 2) {
        return;
    }
    char line[224];
    size_t len = (size_t)o2n_snprintf(line, sizeof(line), "%s: ",
                                      op < OP_COUNT && k_op_name[op] ? k_op_name[op] : "?");
    cap_format(line + len, sizeof(line) - len, op, pl, size);
    struct {
        uint32_t queue, op;
        uint64_t present, record;
    } h = {qi + 1, op, g_presents_seen, q->records};
    dd_entry(DD_TAG_REC, &h, sizeof(h), line, (uint32_t)strlen(line));
    g_dd.recs++;
    if (op == OP_UPDATE_UBO && size >= sizeof(RecUpdateUbo)) {
        const RecUpdateUbo *r = pl;
        uint32_t n = r->size <= size - sizeof(*r) ? r->size : size - (uint32_t)sizeof(*r);
        dd_mem_at(q, DD_MEM_UBO_UPDATE, 0, r->ubo + r->off, r->data, n, 0, 0);
        return;
    }
    if (op == OP_TEXTURE) {
        const RecHandle *r = pl;
        uint32_t sid = (uint32_t)(r->handle >> 20) & 0xFFFu;
        if (q->rs.samp_pool[0] && sid < q->rs.samp_pool[1]) {
            dd_mem(q, DD_MEM_SAMPLER, r->slot, q->rs.samp_pool[0] + sid * 32u, 32, 0, 0);
        }
        uint32_t tid = (uint32_t)r->handle & 0xFFFFFu;
        if (q->rs.tex_pool[0] && tid < q->rs.tex_pool[1]) {
            dd_mem(q, DD_MEM_TEXTURE, r->slot, q->rs.tex_pool[0] + tid * 32u, 32, 0, 0);
        }
        return;
    }
    bool indirect = op == OP_DRAW_INDIRECT || op == OP_DRAW_IDX_INDIRECT;
    if (op != OP_DRAW && op != OP_DRAW_IDX && !indirect) {
        return;
    }
    /* Vertex rows [lo, hi] and instance rows [ilo, ihi] (before the divisor). */
    int64_t lo = 0, hi = -1, ilo = 0, ihi = -1;
    if (indirect) {
        /* The arguments may be written by the GPU later; these are the bytes
           the CPU sees now. No vertex rows: the counts are not known. */
        const RecDrawIndirect *r = pl;
        dd_mem(q, DD_MEM_INDIRECT, op == OP_DRAW_IDX_INDIRECT, r->indirect,
               op == OP_DRAW_IDX_INDIRECT ? 20 : 16, 0, 0);
    } else if (op == OP_DRAW_IDX) {
        const RecDrawIdx *r = pl;
        uint32_t isz = r->type == 0 ? 1 : r->type == 1 ? 2 : 4;
        uint64_t nb = (uint64_t)r->count * isz;
        uint32_t take = nb < DD_IDX_MAX ? (uint32_t)nb : DD_IDX_MAX;
        const uint8_t *ib = take ? cap_cpu(r->ib, take) : NULL;
        dd_mem(q, DD_MEM_INDEX, isz, r->ib, take, 0, r->base_vertex);
        uint32_t mn = UINT32_MAX, mx = 0;
        for (uint32_t i = 0; ib && i < take / isz; i++) {
            uint32_t ix = isz == 1 ? ib[i] : isz == 2 ? ((const uint16_t *)ib)[i]
                                                      : ((const uint32_t *)ib)[i];
            mn = ix < mn ? ix : mn;
            mx = ix > mx ? ix : mx;
        }
        if (mn <= mx) {
            lo = (int64_t)mn + r->base_vertex;
            hi = (int64_t)mx + r->base_vertex;
        }
        ilo = r->base_instance;
        ihi = (int64_t)r->base_instance + (r->instances ? r->instances : 1) - 1;
    } else {
        const RecDraw *r = pl;
        lo = r->first;
        hi = (int64_t)r->first + r->count - 1;
        ilo = r->base_instance;
        ihi = (int64_t)r->base_instance + (r->instances ? r->instances : 1) - 1;
    }
    for (uint32_t s = 0; s < 16; s++) {
        uint64_t a = g_dd.vb[qi][s][0], sz = g_dd.vb[qi][s][1], st = g_dd.stride[qi][s];
        uint32_t dv = g_dd.divisor[qi][s];
        /* A per-instance stream reads row base_instance + instance / divisor. */
        int64_t rlo = dv ? ilo : lo;
        int64_t rhi = dv ? ilo + (ihi - ilo) / dv : hi;
        if (!a || !st || rlo < 0 || rhi < rlo) {
            continue;
        }
        uint64_t off = (uint64_t)rlo * st, n = (uint64_t)(rhi - rlo + 1) * st;
        n = n < DD_VB_MAX ? n : DD_VB_MAX;
        if (off < sz) {
            n = off + n <= sz ? n : sz - off;
            dd_mem(q, DD_MEM_VERTEX, s, a + off, (uint32_t)n, (uint32_t)st, (int32_t)rlo);
        }
    }
    for (uint32_t st = 0; st < 2; st++) {
        for (uint32_t slot = 0; slot < 16; slot++) {
            uint64_t a = q->rs.ubo[st][slot][0], n = q->rs.ubo[st][slot][1];
            if (a && n) {
                dd_mem(q, DD_MEM_UBO, st << 8 | slot, a,
                       n < DD_UBO_MAX ? (uint32_t)n : DD_UBO_MAX, 0, 0);
            }
            a = q->rs.ssbo[st][slot][0];
            n = q->rs.ssbo[st][slot][1];
            if (a && n) {
                dd_mem(q, DD_MEM_SSBO, st << 8 | slot, a,
                       n < DD_UBO_MAX ? (uint32_t)n : DD_UBO_MAX, 0, 0);
            }
        }
    }
    /* A shader-triggered dump starts at this draw. Preserve the descriptor
       sets as well as the UBOs: bindless handles need not appear in an
       OP_TEXTURE record. Flush now so a later GPU hang cannot lose them. */
    if (g_dd.trig == 2 && !g_dd.draws) {
        const uint64_t *pools[] = {q->rs.tex_pool, q->rs.samp_pool};
        const uint32_t kinds[] = {DD_MEM_TEXTURE, DD_MEM_SAMPLER};
        for (uint32_t i = 0; i < 2; i++) {
            if (pools[i][0] && pools[i][1] <= UINT32_MAX / 32u) {
                dd_mem(q, kinds[i], UINT32_MAX, pools[i][0],
                       (uint32_t)pools[i][1] * 32u, 0, 0);
            }
        }
        dd_flush();
    }
    /* What it reads in its fragment stage and draws into: read back at the end. */
    const NvnProgHost *fp = nvn_prog_host(q->rs.gprog[DkStage_Fragment]);
    for (uint32_t i = 0; fp && fp->state == 1 && i < fp->n; i++) {
        const NvnShader *sh = fp->sh[i];
        for (uint32_t k = 0; sh && sh->dk_stage == DkStage_Fragment && k < sh->ntex; k++) {
            uint32_t sl = sh->tex[k].slot;
            uint64_t hd = q->rs.tex[NVN_STAGE_FRAGMENT][sl & 31];
            const NvnRegEntry *e = (sl & O2N_PACK_TEX_FROM_IMAGE) || !hd
                                       ? NULL
                                       : nvn_reg_find(false, (uint32_t)(hd & 0xFFFFFu));
            if (e) {
                dd_tex_add(e->slot);
            }
        }
    }
    if (q->rs.have_rt) {
        for (uint32_t i = 0; i < q->rs.last_rt.ncolor; i++) {
            dd_tex_add(q->rs.last_rt.color[i].tex);
        }
    }
    g_dd.draws++;
}
