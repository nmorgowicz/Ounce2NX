/* The shader load path (nvn_shader_load.h): the pack's opening and slot
   fixes, shader swaps and depth-off keys, the missing/loaded/image notes,
   the prefetch thread with the warm list, and load_shader with the table of
   shaders kept. Service thread, and the prefetch thread for its reads. */
#include "nvn_shader_load.h"
#include "nvn_limits.h"
#include "nvn_pack_runtime.h"

#include <switch.h>
#include <deko3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "o2n/bisect.h"
#include "o2n/config.h"
#include "o2n/dksh_edit.h"
#include "o2n/log.h"

#include "nvn_shader_buf.h"
#include "o2n/nvn_pack.h"
#include "o2n/util.h"

#define ONCE(...)                                                                                  \
    do {                                                                                           \
        static bool once_;                                                                         \
        if (!once_) {                                                                              \
            once_ = true;                                                                          \
            O2N_ERR(__VA_ARGS__);                                                                  \
        }                                                                                          \
    } while (0)

static bool g_pack_tried;

/* Storage buffer slot corrections for the pack (nvn_pack.h O2N_SBUF_NAME),
   optional. */
static O2nSbufEntry *g_sbuf_fix;
static uint32_t g_sbuf_nfix, g_sbuf_applied;

static void sbuf_fix_open(void)
{
    char path[O2N_PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/%s", g_game_dir, O2N_SBUF_NAME) >= (int)sizeof(path)) {
        return;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        O2N_INFO("NVN: no %s: the pack's storage buffer slots are used as they are",
                 O2N_SBUF_NAME);
        return;
    }
    O2nPackHeader h;
    O2nSbufEntry *e = NULL;
    if (fread(&h, sizeof(h), 1, f) != 1 || memcmp(h.magic, O2N_SBUF_MAGIC, 8) != 0 ||
        h.count > O2N_SBUF_MAX || !(e = malloc((size_t)h.count * sizeof(*e) + 1)) ||
        fread(e, sizeof(*e), h.count, f) != h.count) {
        O2N_ERR("NVN: %s is not a storage slot table; not used", path);
        free(e);
        fclose(f);
        return;
    }
    fclose(f);
    g_sbuf_fix = e;
    g_sbuf_nfix = h.count;
    O2N_INFO("NVN: %s: storage buffer slots of %u shaders corrected", path, h.count);
}

/* Applies the shader's corrections, if the table has it. */
static void sbuf_fix_apply(NvnShader *s)
{
    uint32_t lo = 0, hi = g_sbuf_nfix;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g_sbuf_fix[mid].key < s->key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo >= g_sbuf_nfix || g_sbuf_fix[lo].key != s->key) {
        return;
    }
    const O2nSbufEntry *e = &g_sbuf_fix[lo];
    for (uint32_t i = 0; i < e->n && i < 16; i++) {
        for (uint32_t k = 0; k < s->nsbuf; k++) {
            if (s->sbuf[k].binding == e->pairs[i][0]) {
                s->sbuf[k].slot = e->pairs[i][1];
            }
        }
    }
    g_sbuf_applied++;
}

static void warm_read(void);

void pack_open(void)
{
    if (g_pack_tried) {
        return;
    }
    g_pack_tried = true;
    sbuf_fix_open();
    warm_read();
    o2n_pack_runtime_open(g_game_dir, QUEUE_SCRATCH_DEFAULT);
    uint32_t scratch = o2n_pack_runtime_gfx_scratch();
    if (scratch) {
        uint32_t a = DK_PER_WARP_SCRATCH_MEM_ALIGNMENT;
        uint32_t want = (scratch + a - 1) & ~(a - 1);
        g_queue_scratch = want < SMALL_SCRATCH_PER_WARP ? SMALL_SCRATCH_PER_WARP
                          : want > QUEUE_SCRATCH_CEIL  ? QUEUE_SCRATCH_CEIL
                                                       : want;
        if (want > QUEUE_SCRATCH_CEIL) {
            O2N_ERR("NVN: the pack's largest graphics shader needs 0x%x bytes of scratch per "
                    "warp; the first queue gets at most 0x%x, and such shaders are not loaded",
                    want, QUEUE_SCRATCH_CEIL);
        }
    }
}

/* Shader swaps (game.ini shader_swap lines whose option is on), set at boot
   before the game makes a device: the game's shader g_swap_from[i] is
   loaded as the pack's module g_swap_to[i]. */
static uint64_t g_swap_from[O2N_SHADER_SWAP_MAX], g_swap_to[O2N_SHADER_SWAP_MAX];
static uint32_t g_nswap;

void o2n_nvn_set_shader_swaps(const uint64_t *from, const uint64_t *to, uint32_t n)
{
    g_nswap = n < O2N_SHADER_SWAP_MAX ? n : O2N_SHADER_SWAP_MAX;
    for (uint32_t i = 0; i < g_nswap; i++) {
        g_swap_from[i] = from[i];
        g_swap_to[i] = to[i];
    }
}

/* The pack key the game's shader key is loaded as. */
static uint64_t swap_key(uint64_t key)
{
    for (uint32_t i = 0; i < g_nswap; i++) {
        if (g_swap_from[i] == key) {
            return g_swap_to[i];
        }
    }
    return key;
}

/* shader_depth_off (o2n/config.h): the game's pixel shaders that are loaded
   without their depth output, set at boot before the game makes a device. */
static uint64_t g_depth_off[O2N_SHADER_DEPTH_OFF_MAX];
static uint32_t g_ndepth_off, g_depth_off_done;

void o2n_nvn_set_shader_depth_off(const uint64_t *keys, uint32_t n)
{
    g_ndepth_off = n < O2N_SHADER_DEPTH_OFF_MAX ? n : O2N_SHADER_DEPTH_OFF_MAX;
    for (uint32_t i = 0; i < g_ndepth_off; i++) {
        g_depth_off[i] = keys[i];
    }
}

static bool depth_off_key(uint64_t key)
{
    for (uint32_t i = 0; i < g_ndepth_off; i++) {
        if (g_depth_off[i] == key) {
            return true;
        }
    }
    return false;
}


uint32_t g_shaders_loaded;
static uint32_t g_shaders_missing, g_shaders_scratch, g_shaders_fix;
/* The most scratch per warp a graphics shader loaded so far needs: whether
   the first queue's g_queue_scratch (sized for the largest graphics module
   in the pack) is ever needed in a run. */
static uint32_t g_gfx_scratch_max;
#define GFX_SCRATCH_NOTE 0x4000u /* a new largest from this much is logged */

/* Every distinct key the pack lacks goes to logs/shaders-missing.txt (one hex
   key per line), so the next offline translation can target exactly what
   the game asked for. */
#define MISSING_SET 16384
static uint64_t g_missing_set[MISSING_SET];
static uint32_t g_missing_n;
static FILE *g_missing_file;

static void note_missing(uint64_t key)
{
    if (!key || g_missing_n >= MISSING_SET / 2) {
        return;
    }
    uint32_t i = (uint32_t)(key ^ key >> 29) & (MISSING_SET - 1);
    while (g_missing_set[i]) {
        if (g_missing_set[i] == key) {
            return;
        }
        i = (i + 1) & (MISSING_SET - 1);
    }
    g_missing_set[i] = key;
    g_missing_n++;
    if (!g_missing_file) {
        if (o2n_log_get_level() == O2N_LOG_OFF) {
            return; /* log_level off: no log files */
        }
        g_missing_file = log_fopen("shaders-missing.txt", "w");
        if (!g_missing_file) {
            return;
        }
    }
    fprintf(g_missing_file, "%016lx\n", (unsigned long)key);
    if ((g_missing_n & 31) == 1) {
        fflush(g_missing_file);
    }
}

/* A shader the pack lacks, kept for the next offline build: its control
   section and code area as the game gave them, one file per key,
   logs/shader-dumps/<key>.bin (control first, its length at control +0x30;
   the code area's at +0x44). The program notes where they are when the
   game sets it (no file calls on game threads: libnx's need the runtime's
   own); the service thread writes the file when it first loads the program
   and the pack lacks the key (prog_load). The first DUMP_MAX keys of a run. */
#define DUMP_MAX 64
static uint64_t g_dump[DUMP_MAX];
static uint32_t g_ndump;

bool o2n_nvn_pack_lacks(uint64_t key)
{
    uint32_t part;
    return key && o2n_pack_runtime_count() &&
           !o2n_pack_runtime_find(key, &part) &&
           !o2n_pack_runtime_find(swap_key(key), &part);
}

/* Service thread: shader i of program p, which the pack lacks or its entry
   could not be read, to its file (once a key). Its code is kept for this
   (o2n_nvn_pack_lacks). */
void dump_write(const NvnProgHost *p, uint32_t i)
{
    uint64_t key = p->key[i];
    const uint8_t *ctl = p->dctl[i], *code = p->dcode[i];
    uint32_t ncode = p->dncode[i];
    if (o2n_log_get_level() == O2N_LOG_OFF || g_ndump >= DUMP_MAX) {
        return;
    }
    for (uint32_t k = 0; k < g_ndump; k++) {
        if (g_dump[k] == key) {
            return;
        }
    }
    g_dump[g_ndump++] = key;
    bool lacks = o2n_nvn_pack_lacks(key);
    uint32_t nctl = 0;
    if (ctl) {
        o2n_memcpy(&nctl, ctl + 0x30, 4);
    }
    if (ctl && (nctl < 0x48 || nctl > 0x1000)) {
        /* A control section the game made itself can leave its length 0:
           write 0x200 bytes (the largest of one game's packs is 0x158), not
           past the page it starts in. */
        uint32_t room = 0x1000 - (uint32_t)((uintptr_t)ctl & 0xfff);
        nctl = room < 0x200 ? (room < 0x48 ? 0x48 : room) : 0x200;
    }
    if (!ctl || !code || !ncode || o2n_nvn_code_gone((uint64_t)(uintptr_t)code, ncode)) {
        O2N_INFO("NVN: shader %016lx (%s): not written (control %s, length 0x%x; "
                 "code %s, 0x%x bytes)",
                 (unsigned long)key, lacks ? "not in the pack" : "pack read failed",
                 ctl ? "kept" : "none", nctl, code ? "kept" : "none", ncode);
        return;
    }
    mkdir(O2N_LOG_DIR "/shader-dumps", 0777);
    char path[96];
    snprintf(path, sizeof(path), O2N_LOG_DIR "/shader-dumps/%016lx.bin", (unsigned long)key);
    FILE *f = fopen(path, "wb");
    if (!f) {
        return;
    }
    bool ok = fwrite(ctl, 1, nctl, f) == nctl && fwrite(code, 1, ncode, f) == ncode;
    fclose(f);
    O2N_INFO("NVN: shader %016lx (%s): control 0x%x and code 0x%x bytes written to "
             "%s%s",
             (unsigned long)key, lacks ? "not in the pack" : "pack read failed", nctl, ncode,
             path, ok ? "" : " (the write failed)");
}

/* Every distinct key loaded goes to logs/shaders-loaded.txt with the file it
   came from ("fix" for the fix pack, else the part number), so a run shows
   which modules it used. */
#define LOADED_SET 32768
static uint64_t g_loaded_set[LOADED_SET];
static uint32_t g_loaded_n;
static FILE *g_loaded_file;

/* --- shader prefetch -------------------------------------------------------------
   A shader is read from the pack when a draw first binds it, on the service
   thread: bursts of 40 loads in one frame took 60-103 ms in a hardware run,
   about 90% of it reading the pack from the SD card. The game registers each
   shader (NC_SHADER_SEEN) before it draws with it; how long before is not
   known, and the frame pacing summary gives it. A reader thread reads the
   pack entries of registered shaders that earlier runs loaded (WARM_NAME in
   the game's folder: every run adds the shaders it loads) into memory, so
   the load finds them read. Only those, so that shaders the game registers
   but never draws with are not read. A load whose entry is being read waits
   for that read; one whose entry is only queued reads it itself. At most
   PF_BYTES are kept; the oldest read entries go first. */
#define WARM_NAME O2N_WARM_NAME
#define WARM_MAX 32768u
#define PF_ENTS 512u
#define PF_BYTES (8u << 20)
#define PF_STACK 0x4000
#define PF_PRIO 0x2C
#define PF_CORES 0x7
#define SEEN_SET 16384u
/* A load waits this long at most for the thread's read, then reads itself. */
#define PF_WAIT_MAX_NS 100000000ull

enum { PF_FREE, PF_QUEUED, PF_READING, PF_READY };

typedef struct {
    uint64_t key;
    uint64_t seq;   /* the order of requests, then of finished reads */
    uint64_t asked; /* tick of the request */
    uint8_t *buf;
    uint32_t size;
    uint32_t state;
} PfEnt;

static struct {
    Thread t;
    bool up, failed;
    Mutex lock;
    CondVar work, done;
    PfEnt e[PF_ENTS];
    uint64_t seq;
    uint32_t bytes;
    FILE *f[O2N_PACK_PARTS + 1];
    /* Since the start, under lock. */
    uint64_t asked, dropped, evicted, failed_reads, found, waited, wait_ticks, own;
} g_pf;

static uint64_t *g_warm;
static uint32_t g_warm_n, g_warm_added;
static FILE *g_warm_file;

/* When each key was first registered (for the gap to its first load). */
static struct {
    uint64_t key, tick;
} g_seen_at[SEEN_SET];
static uint32_t g_seen_n;
/* First loads by time since the key was registered: < 50 ms, < 1 s, < 10 s,
   longer, never registered. */
static uint64_t g_gap[5];

static int u64_cmp(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void warm_read(void)
{
    char path[O2N_PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/%s", g_game_dir, WARM_NAME) >= (int)sizeof(path)) {
        return;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        O2N_INFO("NVN: no %s yet: no shader prefetch this run (it lists the shaders this run "
                 "loads)",
                 WARM_NAME);
        return;
    }
    g_warm = malloc(WARM_MAX * sizeof(uint64_t));
    char line[64];
    while (g_warm && g_warm_n < WARM_MAX && fgets(line, sizeof(line), f)) {
        char *end = NULL;
        unsigned long long k = strtoull(line, &end, 16);
        if (end != line && k) {
            g_warm[g_warm_n++] = k;
        }
    }
    fclose(f);
    if (!g_warm) {
        return;
    }
    qsort(g_warm, g_warm_n, sizeof(uint64_t), u64_cmp);
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_warm_n; i++) {
        if (!n || g_warm[i] != g_warm[n - 1]) {
            g_warm[n++] = g_warm[i];
        }
    }
    g_warm_n = n;
    O2N_INFO("NVN: %s: %u shaders earlier runs loaded; registered ones among them are read "
             "ahead",
             WARM_NAME, n);
}

static bool warm_has(uint64_t key)
{
    return g_warm_n && bsearch(&key, g_warm, g_warm_n, sizeof(uint64_t), u64_cmp);
}

/* A shader this run loaded that the list lacks. */
static void warm_add(uint64_t key)
{
    if (warm_has(key) || g_warm_n + g_warm_added >= WARM_MAX) {
        return;
    }
    if (!g_warm_file) {
        char path[O2N_PATH_MAX];
        if (snprintf(path, sizeof(path), "%s/%s", g_game_dir, WARM_NAME) >= (int)sizeof(path) ||
            !(g_warm_file = fopen(path, "a"))) {
            g_warm_added = WARM_MAX; /* not again */
            return;
        }
    }
    fprintf(g_warm_file, "%016lx\n", (unsigned long)key);
    if ((++g_warm_added & 15) == 1) {
        fflush(g_warm_file);
    }
}

static void seen_note(uint64_t key)
{
    if (!key || g_seen_n >= SEEN_SET / 2) {
        return;
    }
    uint32_t i = (uint32_t)(key ^ key >> 29) & (SEEN_SET - 1);
    while (g_seen_at[i].key) {
        if (g_seen_at[i].key == key) {
            return;
        }
        i = (i + 1) & (SEEN_SET - 1);
    }
    g_seen_at[i].key = key;
    g_seen_at[i].tick = armGetSystemTick();
    g_seen_n++;
}

/* At a key's first load this run: how long ago it was registered. */
static void seen_gap(uint64_t key)
{
    uint32_t i = (uint32_t)(key ^ key >> 29) & (SEEN_SET - 1);
    while (g_seen_at[i].key && g_seen_at[i].key != key) {
        i = (i + 1) & (SEEN_SET - 1);
    }
    if (!g_seen_at[i].key) {
        g_gap[4]++;
        return;
    }
    uint64_t ms = armTicksToNs(armGetSystemTick() - g_seen_at[i].tick) / 1000000ull;
    g_gap[ms < 50 ? 0 : ms < 1000 ? 1 : ms < 10000 ? 2 : 3]++;
}

/* Frees the oldest read entries (not keep) while more than PF_BYTES are kept. */
static void pf_evict_locked(const PfEnt *keep)
{
    while (g_pf.bytes > PF_BYTES) {
        PfEnt *old = NULL;
        for (uint32_t i = 0; i < PF_ENTS; i++) {
            PfEnt *e = &g_pf.e[i];
            if (e->state == PF_READY && e != keep && (!old || e->seq < old->seq)) {
                old = e;
            }
        }
        if (!old) {
            return;
        }
        shader_buf_free(old->buf);
        old->buf = NULL;
        g_pf.bytes -= old->size;
        old->state = PF_FREE;
        g_pf.evicted++;
    }
}

static void pf_main(void *arg)
{
    (void)arg;
    mutexLock(&g_pf.lock);
    for (;;) {
        PfEnt *e = NULL;
        for (uint32_t i = 0; i < PF_ENTS; i++) {
            if (g_pf.e[i].state == PF_QUEUED && (!e || g_pf.e[i].seq < e->seq)) {
                e = &g_pf.e[i];
            }
        }
        if (!e) {
            condvarWait(&g_pf.work, &g_pf.lock);
            continue;
        }
        e->state = PF_READING; /* nobody else changes it until it is done */
        uint64_t key = e->key;
        mutexUnlock(&g_pf.lock);
        uint32_t part = 0;
        const O2nPackIndex *ix = o2n_pack_runtime_find(key, &part);
        uint8_t *buf = NULL;
        uint32_t size = ix ? ix->size : 0;
        if (ix) {
            /* The buffer comes from malloc (shader_buf_alloc), as
               load_shader reads it. */
            buf = shader_buf_alloc(size);
            if (buf && !o2n_pack_runtime_read(part, ix->off, buf, size, true)) {
                shader_buf_free(buf);
                buf = NULL;
            }
        }
        mutexLock(&g_pf.lock);
        if (buf) {
            e->buf = buf;
            e->size = size;
            e->seq = ++g_pf.seq;
            e->state = PF_READY;
            g_pf.bytes += size;
            pf_evict_locked(e);
        } else {
            e->state = PF_FREE;
            g_pf.failed_reads++;
        }
        condvarWakeAll(&g_pf.done);
    }
}

static bool pf_start(void)
{
    mutexInit(&g_pf.lock);
    condvarInit(&g_pf.work);
    condvarInit(&g_pf.done);
    Result rc = threadCreate(&g_pf.t, pf_main, NULL, NULL, PF_STACK, PF_PRIO, -2);
    if (R_SUCCEEDED(rc)) {
        svcSetThreadCoreMask(g_pf.t.handle, -3, PF_CORES);
        rc = threadStart(&g_pf.t);
        if (R_FAILED(rc)) {
            threadClose(&g_pf.t);
        }
    }
    if (R_FAILED(rc)) {
        g_pf.failed = true;
        O2N_ERR("NVN: shader prefetch thread: 0x%x; shaders are read when first drawn", rc);
        return false;
    }
    g_pf.up = true;
    O2N_INFO("NVN: shader prefetch thread up (priority 0x%x, cores 0x%x, %u MiB kept at most)",
             PF_PRIO, PF_CORES, PF_BYTES >> 20);
    return true;
}

static NvnShader *sh_kept(uint64_t key);

/* NC_SHADER_SEEN (service thread): the game registered key. A shader that
   is loaded already (sh_kept) is not read again. */
void pf_request(uint64_t key)
{
    seen_note(key);
    pack_open();
    uint32_t part;
    uint64_t game_key = key;
    key = swap_key(key); /* the module that is read */
    if (g_pf.failed || !warm_has(game_key) || sh_kept(game_key) ||
        !o2n_pack_runtime_find(key, &part)) {
        return;
    }
    if (!g_pf.up && !pf_start()) {
        return;
    }
    mutexLock(&g_pf.lock);
    PfEnt *slot = NULL, *old = NULL;
    for (uint32_t i = 0; i < PF_ENTS; i++) {
        PfEnt *e = &g_pf.e[i];
        if (e->state != PF_FREE && e->key == key) {
            mutexUnlock(&g_pf.lock);
            return;
        }
        if (e->state == PF_FREE && !slot) {
            slot = e;
        }
        if (e->state == PF_READY && (!old || e->seq < old->seq)) {
            old = e;
        }
    }
    if (!slot && old) {
        shader_buf_free(old->buf);
        old->buf = NULL;
        g_pf.bytes -= old->size;
        old->state = PF_FREE;
        g_pf.evicted++;
        slot = old;
    }
    if (!slot) {
        g_pf.dropped++;
        mutexUnlock(&g_pf.lock);
        return;
    }
    slot->key = key;
    slot->seq = ++g_pf.seq;
    slot->asked = armGetSystemTick();
    slot->buf = NULL;
    slot->state = PF_QUEUED;
    g_pf.asked++;
    condvarWakeOne(&g_pf.work);
    mutexUnlock(&g_pf.lock);
}

/* At a load (service thread): the entry's bytes if the thread read them
   (the caller frees them with shader_buf_free), else NULL and the caller
   reads them. */

static uint8_t *pf_take(uint64_t key, uint32_t size)
{
    if (!g_pf.up) {
        return NULL;
    }
    uint8_t *buf = NULL;
    bool waited = false;
    uint64_t t0 = armGetSystemTick();
    mutexLock(&g_pf.lock);
    for (;;) {
        PfEnt *e = NULL;
        for (uint32_t i = 0; i < PF_ENTS; i++) {
            if (g_pf.e[i].state != PF_FREE && g_pf.e[i].key == key) {
                e = &g_pf.e[i];
                break;
            }
        }
        if (!e) {
            break;
        }
        if (e->state == PF_QUEUED) {
            e->state = PF_FREE; /* read here instead */
            g_pf.own++;
            break;
        }
        if (e->state == PF_READING) {
            if (armTicksToNs(armGetSystemTick() - t0) >= PF_WAIT_MAX_NS) {
                g_pf.own++; /* the thread's read is left to the eviction */
                break;
            }
            waited = true;
            condvarWaitTimeout(&g_pf.done, &g_pf.lock, 10000000ull);
            continue;
        }
        if (e->size == size) {
            buf = e->buf;
            g_pf.found++;
        } else {
            shader_buf_free(e->buf);
        }
        e->buf = NULL;
        g_pf.bytes -= e->size;
        e->state = PF_FREE;
        break;
    }
    if (waited) {
        g_pf.waited++;
        g_pf.wait_ticks += armGetSystemTick() - t0;
    }
    mutexUnlock(&g_pf.lock);
    return buf;
}

static void note_loaded(uint64_t key, uint32_t part)
{
    if (!key || g_loaded_n >= LOADED_SET / 2) {
        return;
    }
    uint32_t i = (uint32_t)(key ^ key >> 29) & (LOADED_SET - 1);
    while (g_loaded_set[i]) {
        if (g_loaded_set[i] == key) {
            return;
        }
        i = (i + 1) & (LOADED_SET - 1);
    }
    g_loaded_set[i] = key;
    g_loaded_n++;
    seen_gap(key);
    warm_add(key);
    if (!g_loaded_file) {
        if (o2n_log_get_level() == O2N_LOG_OFF) {
            return;
        }
        g_loaded_file = log_fopen("shaders-loaded.txt", "w");
        if (!g_loaded_file) {
            return;
        }
    }
    if (o2n_pack_runtime_is_fix(part)) {
        fprintf(g_loaded_file, "%016lx fix\n", (unsigned long)key);
    } else {
        fprintf(g_loaded_file, "%016lx %u\n", (unsigned long)key,
                part - (o2n_pack_runtime_is_fix(0) ? 1u : 0u));
    }
    if ((g_loaded_n & 63) == 1) {
        fflush(g_loaded_file);
    }
}

/* The format each image binding of a shader gets, to logs/shader-images.txt:
   "<key> <image slot> 0x<NVN format> <1 for a texel buffer, else 0>", once
   per shader, image pair and format. The offline translator cannot see an
   image's format and declares unknown ones RGBA8 (the Ryujinx library's
   default); uam then converts an image load from RGBA8 in the shader (mesa's
   GM107 lowering reads the raw texel and unpacks it by the declared format),
   so a load of any other format reads wrong values, while a store is
   converted by the hardware from the descriptor's format and comes out
   right. The list names the formats to translate such shaders with. A
   diagnostic: the texture comes from the registration table the frame
   capture uses (nvn_reg_find, written by game threads). */
static FILE *g_img_file;
uint32_t g_img_notes;

void note_image(NvnShader *s, uint32_t k, uint64_t handle)
{
    const NvnRegEntry *e = nvn_reg_find_image((uint32_t)(handle & 0xFFFFFu));
    const NvnTexHost *t = e ? nvn_tex_host(e->slot) : NULL;
    if (!t || !t->used) {
        return;
    }
    uint32_t fmt = (e->view.set & NVN_VIEW_FORMAT) ? e->view.format : t->format;
    if (!fmt || fmt > 0xFFFFu || fmt == s->img_fmt[k]) {
        return;
    }
    s->img_fmt[k] = (uint16_t)fmt;
    if (!g_img_file) {
        g_img_file = o2n_log_get_level() == O2N_LOG_OFF
                         ? NULL
                         : log_fopen("shader-images.txt", "w");
        if (!g_img_file) {
            g_img_notes = IMG_NOTES_MAX;
            return;
        }
    }
    g_img_notes++;
    fprintf(g_img_file, "%016lx %u 0x%x %u\n", (unsigned long)s->key, s->img[k].slot & 7u, fmt,
            t->buffer ? 1u : 0u);
    if (g_img_notes == 1 || g_img_notes == IMG_NOTES_MAX) {
        fflush(g_img_file);
    }
}

void flush_missing(void)
{
    if (g_missing_file) {
        fflush(g_missing_file);
    }
    if (g_loaded_file) {
        fflush(g_loaded_file);
    }
    if (g_img_file) {
        fflush(g_img_file);
    }
}

/* Service thread time in shader loads (all of it, and the pack reads in
   it, ticks), the loads, the loads that reused a loaded shader (sh_keep),
   and the time making GPU memory blocks: the frame pacing report. */
uint64_t g_ld_ticks, g_ld_read_ticks, g_ld_n, g_ld_reused, g_blk_ticks;

/* Loaded shaders by key, kept for the run: games free their programs and
   make them again, and each load read the pack entry again (about 0.7 ms
   from the SD card) and took new code memory, which is bump allocated and
   never given back. In a hardware run more than 2048 loads were of 1076
   shaders, and code memory grew to 12 MiB after the 2048th. That run's
   longest frames were bursts of 270-460 loads (250-350 ms); how many of
   those were reloads is unverified. A shader's record is the same for every
   program with its key (code, binds and constants all come from the pack
   entry and the key), so programs share it. Service thread only. When the
   table is full, a load makes a record of the program's own, freed with it. */
#define SH_TABLE 16384u
static NvnShader *g_sh_table[SH_TABLE];
uint32_t g_sh_table_n;

static NvnShader *sh_kept(uint64_t key)
{
    for (uint32_t i = (uint32_t)(key ^ key >> 29) & (SH_TABLE - 1); g_sh_table[i];
         i = (i + 1) & (SH_TABLE - 1)) {
        if (g_sh_table[i]->key == key) {
            return g_sh_table[i];
        }
    }
    return NULL;
}

/* The generic attributes a translated module reads and writes, from the
   hardware header at its entry point (uam's dksh: graphics programs start
   with it): input map at +0x18 (pixel shaders one byte per location, other
   stages 4 bits), output map at +0x36 (4 bits). */
static void sh_attrs(NvnShader *s, const uint8_t *mod, const O2nDkshHeader *dh)
{
    uint32_t entry;
    if (s->dk_stage >= DkStage_MaxGraphics ||
        (uint64_t)dh->programs_offset + 8 > dh->control_size) {
        return;
    }
    memcpy(&entry, mod + dh->programs_offset + 4, sizeof(entry));
    if ((uint64_t)entry + 0x50 > dh->code_size) {
        return;
    }
    const uint8_t *h = mod + dh->control_size + entry;
    for (uint32_t i = 0; i < 32; i++) {
        if (s->dk_stage == DkStage_Fragment) {
            s->attr_in |= h[0x18 + i] ? 1u << i : 0u;
            continue;
        }
        s->attr_in |= ((h[0x18 + i / 2] >> (i & 1) * 4) & 15) ? 1u << i : 0u;
        s->attr_out |= ((h[0x36 + i / 2] >> (i & 1) * 4) & 15) ? 1u << i : 0u;
    }
}

void sh_keep(NvnShader *s)
{
    if (g_sh_table_n >= SH_TABLE / 4 * 3) {
        ONCE("NVN: the table of loaded shaders is full (%u); later ones are read again at "
             "each load",
             g_sh_table_n);
        return;
    }
    uint32_t i = (uint32_t)(s->key ^ s->key >> 29) & (SH_TABLE - 1);
    while (g_sh_table[i]) {
        i = (i + 1) & (SH_TABLE - 1);
    }
    g_sh_table[i] = s;
    g_sh_table_n++;
    s->kept = 1;
}

/* At a device reset, whose code memory goes with it: every program loads
   its shaders again, and the kept records are freed. */
void sh_table_reset(void)
{
    for (uint32_t b = 0; b < NVN_PROG_BLOCKS; b++) {
        NvnProgHost *blk = __atomic_load_n(&g_nvn.prog[b], __ATOMIC_ACQUIRE);
        for (uint32_t j = 0; blk && j < NVN_PROG_BLOCK; j++) {
            NvnProgHost *p = &blk[j];
            for (uint32_t i = 0; i < NVN_STAGES; i++) {
                if (p->sh[i] && !p->sh[i]->kept) {
                    free(p->sh[i]);
                }
                p->sh[i] = NULL;
            }
            p->state = 0;
        }
    }
    for (uint32_t i = 0; i < SH_TABLE; i++) {
        free(g_sh_table[i]);
        g_sh_table[i] = NULL;
    }
    g_sh_table_n = 0;
}

NvnShader *load_shader(uint64_t key)
{
    NvnShader *kept = sh_kept(key);
    if (kept) {
        g_ld_reused++;
        return kept;
    }
    pack_open();
    uint32_t part = 0;
    /* src: the module read for the game's shader key (a shader swap). */
    uint64_t src = swap_key(key);
    const O2nPackIndex *e = o2n_pack_runtime_find(src, &part);
    if (!e && src != key) {
        O2N_ERR("NVN: shader %016lx: its replacement %016lx (shader_swap) is not in the shader "
                "pack; the game's own shader is used",
                (unsigned long)key, (unsigned long)src);
        src = key;
        e = o2n_pack_runtime_find(key, &part);
    } else if (src != key) {
        O2N_INFO("NVN: shader %016lx is loaded as %016lx from %s (shader_swap)", (unsigned long)key,
                 (unsigned long)src,
                 o2n_pack_runtime_is_fix(part) ? O2N_PACK_FIX_NAME : O2N_PACK_NAME);
    }
    if (!e) {
        note_missing(key);
        if (++g_shaders_missing <= 16) {
            O2N_ERR("NVN: shader %016lx is not in the shader pack%s", (unsigned long)key,
                    g_shaders_missing == 16 ? " (later misses are counted only)" : "");
        }
        return NULL;
    }
    uint64_t t0 = armGetSystemTick();
    uint8_t *buf = pf_take(src, e->size);
    bool read_ok = buf != NULL;
    if (!buf) {
        /* The entry's bytes come from malloc (shader_buf_alloc): the arena
           route coincided with a silent process kill at the cutscene start
           in two console runs, and the cause is not yet known. */
        buf = shader_buf_alloc(e->size);
        read_ok = buf && o2n_pack_runtime_read(part, e->off, buf, e->size, false);
    }
    g_ld_read_ticks += armGetSystemTick() - t0;
    if (!read_ok) {
        O2N_ERR("NVN: shader %016lx: pack read failed (part %u, entry at 0x%x, %u bytes%s)",
                (unsigned long)key, part, e->off, e->size, buf ? "" : ", no memory for it");
        shader_buf_free(buf);
        return NULL;
    }
    const O2nPackEntry *pe = (const O2nPackEntry *)buf;
    uint32_t nb = (uint32_t)pe->ncbuf + pe->ntex + pe->nimg + pe->nsbuf;
    uint32_t hdr = (uint32_t)((sizeof(O2nPackEntry) + nb * 2 + pe->nc2tex * sizeof(O2nPackC2Tex) +
                               7) &
                              ~7u);
    const O2nDkshHeader *dh = (const O2nDkshHeader *)(buf + hdr);
    if (e->size < hdr + sizeof(O2nDkshHeader) || pe->ncbuf > 16 || pe->ntex > NVN_SH_MAX_BIND ||
        pe->nc2tex > NVN_SH_MAX_BIND || pe->nimg > 8 || pe->nsbuf > 16 ||
        dh->magic != O2N_DKSH_MAGIC ||
        dh->program_count != 1 || (uint64_t)dh->control_size + dh->code_size > e->size - hdr) {
        O2N_ERR("NVN: shader %016lx: bad pack entry", (unsigned long)key);
        shader_buf_free(buf);
        return NULL;
    }
    if (pe->dk_stage > DkStage_Compute) {
        O2N_ERR("NVN: shader %016lx: stage %u in the pack", (unsigned long)key, pe->dk_stage);
        shader_buf_free(buf);
        return NULL;
    }
    /* A constant buffer pair must fit one of deko3d's uniform buffer slots;
       binding 0 is every stage's support block, so the shader's own pairs
       take the others. A pack written by tools/host/o2n_shpack.py keeps
       this; a hand-made one must not make deko3d bind past its table. */
    for (uint32_t i = 0; i < pe->ncbuf; i++) {
        uint32_t binding = pe->bind[2 * i];
        if (!binding || binding >= DK_NUM_UNIFORM_BUFS) {
            O2N_ERR("NVN: shader %016lx: constant buffer binding %u outside deko3d's %u slots "
                    "(binding 0 is the support block)",
                    (unsigned long)key, binding, (unsigned)DK_NUM_UNIFORM_BUFS);
            shader_buf_free(buf);
            return NULL;
        }
    }
    /* The module's program header: type, entrypoint, num_gprs, constbuf1
       offset and size, then per_warp_scratch_sz (deko3d's dksh.h). */
    uint32_t scratch = 0;
    if ((uint64_t)dh->programs_offset + 24 <= dh->control_size) {
        memcpy(&scratch, buf + hdr + dh->programs_offset + 20, sizeof(scratch));
    }
    bool big = scratch > g_queue_scratch;
    if (big && (pe->dk_stage != DkStage_Compute || scratch > BIG_SCRATCH_MAX)) {
        if (++g_shaders_scratch <= 8) {
            O2N_ERR("NVN: shader %016lx needs 0x%x bytes of scratch per warp, the queues have "
                    "0x%x (0x%x for compute shaders): not loaded%s",
                    (unsigned long)key, scratch, g_queue_scratch, BIG_SCRATCH_MAX,
                    g_shaders_scratch == 8 ? " (later ones are counted only)" : "");
        }
        shader_buf_free(buf);
        return NULL;
    }
    if (big) {
        O2N_INFO("NVN: compute shader %016lx needs 0x%x bytes of scratch per warp: its "
                 "dispatches run on the big-scratch queue",
                 (unsigned long)key, scratch);
    }
    if (pe->dk_stage == DkStage_Fragment && depth_off_key(key)) {
        bool done = o2n_dksh_drop_depth(buf + hdr, dh->control_size, buf + hdr + dh->control_size,
                                        dh->code_size);
        if (!done) {
            O2N_ERR("NVN: shader %016lx keeps its depth output: its module is not a pixel "
                    "shader that writes depth as uam builds one (shader_depth_off)",
                    (unsigned long)key);
        } else if (++g_depth_off_done <= 8) {
            O2N_INFO("NVN: shader %016lx is loaded without its depth output "
                     "(shader_depth_off)%s",
                     (unsigned long)key,
                     g_depth_off_done == 8 ? "; later ones are not logged" : "");
        }
    }
    NvnShader *s = calloc(1, sizeof(*s) + pe->nc2tex * sizeof(NvnC2Tex));
    DkMemBlock mb;
    uint32_t off;
    if (!s || !code_alloc(dh->code_size, &mb, &off)) {
        free(s);
        shader_buf_free(buf);
        return NULL;
    }
    memcpy((uint8_t *)dkMemBlockGetCpuAddr(mb) + off, buf + hdr + dh->control_size, dh->code_size);
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, mb, off);
    sm.control = buf + hdr;
    uint32_t err0 = g_dk_errors;
    dkShaderInitialize(&s->shader, &sm);
    if (g_dk_errors != err0 || !dkShaderIsValid(&s->shader)) {
        O2N_ERR("NVN: shader %016lx: deko3d refused it", (unsigned long)key);
        free(s);
        shader_buf_free(buf);
        return NULL;
    }
    s->dk_stage = pe->dk_stage;
    s->scratch = scratch;
    s->key = key;
    s->gs_pt = pe->dk_stage == DkStage_Geometry && (pe->flags & O2N_PACK_GS_PASSTHROUGH);
    sh_attrs(s, buf + hdr, dh);
    if (pe->dk_stage != DkStage_Compute && scratch > g_gfx_scratch_max) {
        g_gfx_scratch_max = scratch;
        if (scratch >= GFX_SCRATCH_NOTE) {
            O2N_INFO("NVN: shader %016lx (stage %u) needs 0x%x bytes of scratch per warp, the "
                     "most of any graphics shader loaded so far (the first queue has 0x%x)",
                     (unsigned long)key, pe->dk_stage, scratch, g_queue_scratch);
        }
    }
    const uint8_t *b = pe->bind;
    s->ncbuf = pe->ncbuf;
    s->ntex = pe->ntex;
    s->nimg = pe->nimg;
    s->nsbuf = pe->nsbuf;
    for (uint32_t i = 0; i < s->ncbuf; i++, b += 2) {
        s->cbuf[i] = (NvnBind){b[0], b[1]};
    }
    for (uint32_t i = 0; i < s->ntex; i++, b += 2) {
        s->tex[i] = (NvnBind){b[0], b[1]};
    }
    for (uint32_t i = 0; i < s->nimg; i++, b += 2) {
        s->img[i] = (NvnBind){b[0], b[1]};
    }
    for (uint32_t i = 0; i < s->nsbuf; i++, b += 2) {
        s->sbuf[i] = (NvnBind){b[0], b[1]};
    }
    s->nc2tex = pe->nc2tex;
    for (uint32_t i = 0; i < s->nc2tex; i++, b += sizeof(O2nPackC2Tex)) {
        O2nPackC2Tex r;
        memcpy(&r, b, sizeof(r));
        s->c2tex[i] = (NvnC2Tex){r.binding, r.kind, r.tex, r.samp};
    }
    if (s->nsbuf && g_sbuf_nfix) {
        sbuf_fix_apply(s);
    }
    shader_buf_free(buf);
    g_shaders_loaded++;
    if (o2n_pack_runtime_is_fix(part)) {
        g_shaders_fix++;
    }
    note_loaded(key, part);
    sh_keep(s);
    if (g_shaders_loaded <= 4 || (g_shaders_loaded & (g_shaders_loaded - 1)) == 0) {
        O2N_INFO("NVN: %u shader(s) loaded from the pack, %u of them from %s (%u missing, %u "
                 "over the scratch limit so far; graphics scratch at most 0x%x per warp)",
                 g_shaders_loaded, g_shaders_fix, O2N_PACK_FIX_NAME, g_shaders_missing,
                 g_shaders_scratch, g_gfx_scratch_max);
    }
    return s;
}

/* The prefetch thread's and the first loads' counts since the start, for
   the frame pacing summary. */
void shader_prefetch_log(void)
{
    if (g_pf.up) {
        mutexLock(&g_pf.lock);
    }
    O2N_INFO("frame pacing: shader prefetch since the start: %lu read ahead, %lu loads found "
             "them read, %lu waited for the read (%lu ms in all), %lu read their own, %lu "
             "dropped, %lu evicted unused, %lu reads failed",
             (unsigned long)g_pf.asked, (unsigned long)g_pf.found, (unsigned long)g_pf.waited,
             (unsigned long)(armTicksToNs(g_pf.wait_ticks) / 1000000ull),
             (unsigned long)g_pf.own, (unsigned long)g_pf.dropped, (unsigned long)g_pf.evicted,
             (unsigned long)g_pf.failed_reads);
    O2N_INFO("frame pacing: shaders by the time from their registration to their first load: "
             "< 50 ms %lu, < 1 s %lu, < 10 s %lu, longer %lu, never registered %lu",
             (unsigned long)g_gap[0], (unsigned long)g_gap[1], (unsigned long)g_gap[2],
             (unsigned long)g_gap[3], (unsigned long)g_gap[4]);
    if (g_pf.up) {
        mutexUnlock(&g_pf.lock);
    }
}
