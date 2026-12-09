/* RomFS set-up on the launcher thread, before game entry. See o2n/romfs_io.h. */

#include <switch.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "o2n/config.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/romfs_io.h"
#include "o2n/util.h"

/* Files and folders; files past O2N_ROMFS_OPEN_AT_BOOT are opened when first
   read, so this bounds only the walk's and the image's memory (some MiB). */
#define ROMFS_MAX_ENTRIES 32768
#define CHECK_BYTES 64

static O2nRomfsImage g_img;
static O2nRomfsHandle *g_handles;
static FsFile *g_files;
static O2nIpcRomStorage g_storage;
static const char **g_names;
static O2nRomfsFileStat *g_fstat;
/* The overlay pack (o2n/romfs.h): its file object and the ranges served. */
static FsFile g_ovl_file;
static O2nRovl *g_ovl;
/* Files in parts (o2n/romfs.h): their file objects, handles and sizes. */
static FsFile *g_part_files;
static O2nRomfsHandle *g_part_handles;
static uint64_t *g_part_sizes;
/* Files opened when first read (o2n/romfs_io.h): their state, and the card
   path of the romfs folder. */
static O2nRomfsLazy *g_lazy;
static char *g_root;

typedef struct {
    O2nRomfsEntry *e;
    uint8_t *nparts; /* per entry: its parts, 0 for one file */
    uint32_t parts;  /* all entries' parts */
    uint32_t n;
    bool full;
    const char *const *hide; /* paths left out (game.ini romfs_hide) */
    uint32_t nhide;
    bool hit[O2N_ROMFS_HIDE_MAX];
} Walk;

/* Index of the romfs_hide path equal to rel, or -1. Called for every file and
   directory, so a directory path leaves out its whole subtree. */
static int hide_index(const Walk *w, const char *rel)
{
    for (uint32_t i = 0; i < w->nhide; i++) {
        if (strcmp(w->hide[i], rel) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* A folder of parts (o2n/romfs.h): their count and summed size. Every name
   in it must be a part, from 0 without a gap, none empty. */
static bool parts_scan(const char *path, uint32_t *count, uint64_t *total)
{
    DIR *d = opendir(path);
    if (!d) {
        O2N_ERR("romfs: cannot list %s", path);
        return false;
    }
    uint64_t seen = 0;
    int top = -1;
    bool ok = true;
    *total = 0;
    struct dirent *de;
    while (ok && (de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char full[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 8];
        struct stat st;
        int k = o2n_romfs_part_index(de->d_name);
        int fl = snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        if (k < 0 || fl < 0 || (size_t)fl >= sizeof(full) || stat(full, &st) != 0 ||
            !S_ISREG(st.st_mode) || st.st_size <= 0) {
            O2N_ERR("romfs: %s does not belong in a folder of parts (only the files 0 to %u, "
                    "none empty)",
                    full, O2N_ROMFS_PART_MAX - 1);
            ok = false;
            break;
        }
        seen |= 1ull << k;
        top = k > top ? k : top;
        *total += (uint64_t)st.st_size;
    }
    closedir(d);
    if (ok && (top < 0 || seen != (top == 63 ? ~0ull : (1ull << (top + 1)) - 1))) {
        O2N_ERR("romfs: %s: the parts must be 0 to n without a gap", path);
        ok = false;
    }
    *count = ok ? (uint32_t)(top + 1) : 0;
    return ok;
}

/* Adds everything under root/rel (rel "" for the root itself). */
static bool walk(Walk *w, const char *root, const char *rel)
{
    char path[O2N_PATH_MAX];
    snprintf(path, sizeof(path), "%s%s%s", root, rel[0] ? "/" : "", rel);
    DIR *d = opendir(path);
    if (!d) {
        O2N_ERR("romfs: cannot list %s", path);
        return false;
    }
    bool ok = true, empty = true;
    struct dirent *de;
    while (ok && (de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        empty = false;
        char child[O2N_ROMFS_PATH_MAX + 1], full[O2N_PATH_MAX + O2N_ROMFS_PATH_MAX + 2];
        int n = snprintf(child, sizeof(child), "%s%s%s", rel, rel[0] ? "/" : "", de->d_name);
        int fn = snprintf(full, sizeof(full), "%s/%s", root, child);
        struct stat st;
        if (n < 0 || (size_t)n >= sizeof(child) || fn < 0 || (size_t)fn >= sizeof(full) ||
            stat(full, &st) != 0) {
            O2N_ERR("romfs: cannot read %s", full);
            ok = false;
            break;
        }
        /* A folder of parts is the file it stands for. */
        size_t base = S_ISDIR(st.st_mode) ? o2n_romfs_parts_base(de->d_name) : 0;
        if (base) {
            child[n - (strlen(de->d_name) - base)] = 0;
        }
        int hi = hide_index(w, child);
        if (hi >= 0) {
            w->hit[hi] = true;
            O2N_INFO("romfs: left out %s%s (game.ini romfs_hide); the game finds it missing",
                     child, S_ISDIR(st.st_mode) && !base ? "/ and everything under it" : "");
            continue;
        }
        if (base) {
            uint32_t np;
            uint64_t total;
            if (w->n >= ROMFS_MAX_ENTRIES) {
                w->full = true;
                ok = false;
            } else if ((ok = parts_scan(full, &np, &total))) {
                w->e[w->n].path = strdup(child);
                w->e[w->n].size = total;
                w->e[w->n].dir = false;
                w->nparts[w->n] = (uint8_t)np;
                w->parts += np;
                ok = w->e[w->n++].path != NULL;
                O2N_INFO("romfs: %s is stored in %u parts, 0x%lx bytes in all", child, np,
                         (unsigned long)total);
            }
        } else if (S_ISDIR(st.st_mode)) {
            ok = walk(w, root, child);
        } else if (w->n >= ROMFS_MAX_ENTRIES) {
            w->full = true;
            ok = false;
        } else {
            w->e[w->n].path = strdup(child);
            w->e[w->n].size = (uint64_t)st.st_size;
            w->e[w->n].dir = false;
            ok = w->e[w->n++].path != NULL;
        }
    }
    closedir(d);
    if (ok && empty && rel[0]) {
        if (w->n >= ROMFS_MAX_ENTRIES) {
            w->full = true;
            return false;
        }
        w->e[w->n].path = strdup(rel);
        w->e[w->n].size = 0;
        w->e[w->n].dir = true;
        ok = w->e[w->n++].path != NULL;
    }
    return ok;
}

/* The raw read path against stdio, on the first file with enough bytes. */
static bool self_check(const char *root, const Walk *w)
{
    for (uint32_t i = 0; i < w->n; i++) {
        if (w->e[i].dir || w->nparts[i] || w->e[i].size < CHECK_BYTES ||
            (g_lazy && g_lazy[i].lazy)) {
            continue;
        }
        uint8_t *raw = (uint8_t *)malloc(CHECK_BYTES), want[CHECK_BYTES];
        char full[O2N_PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", root, w->e[i].path);
        FILE *f = fopen(full, "rb");
        bool have = f && fread(want, 1, CHECK_BYTES, f) == CHECK_BYTES;
        if (f) {
            fclose(f);
        }
        uint64_t got = 0;
        uint32_t rc = raw ? o2n_romfs_file_read(&g_handles[i], 0, (uint64_t)(uintptr_t)raw,
                                                CHECK_BYTES, &got)
                          : 1;
        bool same = have && rc == 0 && got == CHECK_BYTES && memcmp(raw, want, CHECK_BYTES) == 0;
        O2N_INFO("romfs: raw read check on %s: result 0x%x, %lu bytes, %s", w->e[i].path, rc,
                 (unsigned long)got, same ? "same as stdio" : "DIFFERENT from stdio");
        free(raw);
        return same;
    }
    O2N_INFO("romfs: no file of %u bytes to check the raw read path with", CHECK_BYTES);
    return true;
}

/* Closing for others: reads O2N_ROMFS_LAZY_OPEN + 2 files opened at their
   first read, entry first first, so the last ones close the least recently
   read; then entry first again, against stdio's bytes (want). All of them
   are closed after. */
static bool sweep_check(const Walk *w, uint32_t first, uint8_t *raw, const uint8_t *want)
{
    uint32_t opens0, closes0, opens1, closes1, n = 0, failed = 0;
    o2n_romfs_io_lazy_counts(&opens0, &closes0);
    for (uint32_t i = first; i < w->n && n < O2N_ROMFS_LAZY_OPEN + 2; i++) {
        if (!g_lazy[i].lazy || w->e[i].size == 0) {
            continue;
        }
        uint64_t len = w->e[i].size < CHECK_BYTES ? w->e[i].size : CHECK_BYTES;
        failed += o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw, len) != 0;
        n++;
    }
    uint32_t rc = o2n_romfs_io_read_file(first, 0, (uint64_t)(uintptr_t)raw, CHECK_BYTES);
    o2n_romfs_io_lazy_counts(&opens1, &closes1);
    bool same = rc == 0 && memcmp(raw, want, CHECK_BYTES) == 0;
    for (uint32_t i = 0; i < w->n; i++) {
        if (g_lazy[i].lazy) {
            o2n_romfs_io_lazy_close(i);
        }
    }
    /* With more files than slots, at least the first one went. */
    bool full = n == O2N_ROMFS_LAZY_OPEN + 2;
    O2N_INFO("romfs: closing for others, checked: %u files read (%u failed), %u opened, %u closed "
             "for others; the first read again: 0x%x, %s",
             n, failed, opens1 - opens0, closes1 - closes0, rc,
             same ? "same as stdio" : "DIFFERENT from stdio");
    return failed == 0 && same && (!full || closes1 - closes0 >= 2);
}

/* Opening at the first read against stdio, on the first file opened so with
   enough bytes: read (opens it), closed, read again (opens it again); then
   sweep_check. */
static bool lazy_check(const char *root, const Walk *w)
{
    for (uint32_t i = 0; i < w->n; i++) {
        if (!g_lazy[i].lazy || w->e[i].size < CHECK_BYTES) {
            continue;
        }
        uint8_t *raw = (uint8_t *)malloc(2 * CHECK_BYTES), want[CHECK_BYTES];
        char full[O2N_PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", root, w->e[i].path);
        FILE *f = fopen(full, "rb");
        bool have = f && fread(want, 1, CHECK_BYTES, f) == CHECK_BYTES;
        if (f) {
            fclose(f);
        }
        uint32_t rc1 = 1, rc2 = 1, obj = 0, left = 1;
        if (raw) {
            rc1 = o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw, CHECK_BYTES);
            obj = g_lazy[i].object;
            o2n_romfs_io_lazy_close(i);
            left = g_lazy[i].object;
            rc2 = o2n_romfs_io_read_file(i, 0, (uint64_t)(uintptr_t)raw + CHECK_BYTES,
                                         CHECK_BYTES);
            o2n_romfs_io_lazy_close(i);
        }
        bool same = have && rc1 == 0 && rc2 == 0 && obj != 0 && left == 0 &&
                    memcmp(raw, want, CHECK_BYTES) == 0 &&
                    memcmp(raw + CHECK_BYTES, want, CHECK_BYTES) == 0;
        O2N_INFO("romfs: opening at the first read, checked on %s: object %u, read 0x%x, closed, "
                 "read again 0x%x; %s",
                 w->e[i].path, obj, rc1, rc2, same ? "same as stdio" : "DIFFERENT from stdio");
        if (same) {
            same = sweep_check(w, i, raw, want);
        }
        free(raw);
        return same;
    }
    O2N_INFO("romfs: no file of %u bytes to check opening at the first read with", CHECK_BYTES);
    return true;
}

static void free_walk(Walk *w)
{
    for (uint32_t i = 0; i < w->n; i++) {
        free((void *)w->e[i].path);
    }
    free(w->e);
    free(w->nparts);
}

/* Opens the parts of entry i (path is the card path of the file they stand
   for) from g_part_*[*next] on, and checks their sizes add up. */
static bool open_parts(FsFileSystem *sd, const char *path, const Walk *w, uint32_t i,
                       uint32_t *next)
{
    uint32_t first = *next;
    uint64_t sum = 0;
    for (uint32_t k = 0; k < w->nparts[i]; k++) {
        char pp[FS_MAX_PATH];
        int pl = snprintf(pp, sizeof(pp), "%s%s/%u", path, O2N_ROMFS_PARTS_SUFFIX, k);
        FsFile *f = &g_part_files[first + k];
        s64 size = 0;
        Result rc = pl > 0 && (size_t)pl < sizeof(pp) ? fsFsOpenFile(sd, pp, FsOpenMode_Read, f)
                                                      : MAKERESULT(Module_Libnx, LibnxError_BadInput);
        if (R_SUCCEEDED(rc)) {
            ++*next;
            rc = fsFileGetSize(f, &size);
        }
        if (R_FAILED(rc)) {
            O2N_ERR("romfs: open %s: 0x%x; not served", pp, rc);
            return false;
        }
        g_part_handles[first + k].session = f->s.session;
        g_part_handles[first + k].object = f->s.object_id;
        g_part_sizes[first + k] = (uint64_t)size;
        sum += (uint64_t)size;
    }
    if (sum != w->e[i].size) {
        O2N_ERR("romfs: the parts of %s add up to 0x%lx bytes now, 0x%lx when listed; not served",
                path, (unsigned long)sum, (unsigned long)w->e[i].size);
        return false;
    }
    g_handles[i].session = g_part_handles[first].session;
    g_handles[i].object = g_part_handles[first].object;
    g_handles[i].nparts = w->nparts[i];
    g_handles[i].parts = &g_part_handles[first];
    g_handles[i].part_sizes = &g_part_sizes[first];
    return true;
}

/* The whole RomFS as one image built on the PC (tools/host/o2n_romfs_image.c, from the same
   romfs.c): the folder <romfs>.o2n-image next to the romfs folder, holding its parts 0, 1, ...
   (FAT32 holds files below 4 GiB). Served as it is, without listing the romfs folder: for a game of
   more files than the walk takes (ROMFS_MAX_ENTRIES) or than a FAT32 folder holds (about 65536
   slots, three or more for a long name). romfs_hide does not apply to it; movies.pack does
   (image_overlay_start). */
#define IMAGE_SUFFIX ".o2n-image"
static FsFile g_image_files[O2N_ROMFS_PART_MAX];
static O2nRomfsHandle g_image_parts[O2N_ROMFS_PART_MAX];
static uint64_t g_image_sizes[O2N_ROMFS_PART_MAX];
static uint32_t g_image_nparts;
static uint64_t g_image_size;
static uint32_t g_image_err_logged;

/* movies.pack over the image: ranges at absolute image offsets, sorted, not overlapping. */
typedef struct {
    uint64_t at, length, data;
} ImageOvl;
static ImageOvl *g_image_ovl;
static uint32_t g_image_novl;
static O2nRomfsHandle g_image_ovl_pack;
static uint64_t g_image_ovl_bytes;

static uint32_t image_read_raw(uint64_t off, uint64_t addr, uint64_t size);

/* Reads [off, off + size) of the image, the ranges of movies.pack from the pack. */
static uint32_t image_read(uint64_t off, uint64_t addr, uint64_t size)
{
    const ImageOvl *ov = __atomic_load_n(&g_image_ovl, __ATOMIC_ACQUIRE);
    if (!ov || off > g_image_size || size > g_image_size - off) {
        return image_read_raw(off, addr, size);
    }
    uint64_t done = 0;
    while (done < size) {
        uint64_t at = off + done, n = size - done;
        const ImageOvl *hit = NULL;
        for (uint32_t i = 0; i < g_image_novl; i++) {
            if (ov[i].at + ov[i].length <= at) {
                continue;
            }
            if (ov[i].at <= at) {
                hit = &ov[i];
            } else if (ov[i].at - at < n) {
                n = ov[i].at - at; /* the image's own bytes up to the range */
            }
            break;
        }
        uint32_t rc;
        if (!hit) {
            rc = image_read_raw(at, addr + done, n);
            if (rc) {
                return rc;
            }
            done += n;
            continue;
        }
        uint64_t in = at - hit->at;
        if (hit->length - in < n) {
            n = hit->length - in;
        }
        uint64_t got = 0;
        rc = o2n_romfs_file_read(&g_image_ovl_pack, hit->data + in, addr + done, n, &got);
        if (rc || got == 0) {
            if (__atomic_fetch_add(&g_image_err_logged, 1, __ATOMIC_RELAXED) < 8) {
                O2N_ERR("romfs image: %s read at 0x%lx (0x%lx bytes): 0x%x, %lu read",
                        O2N_ROVL_NAME, (unsigned long)(hit->data + in), (unsigned long)n, rc,
                        (unsigned long)got);
            }
            return rc ? rc : O2N_FS_RC_OUT_OF_RANGE;
        }
        __atomic_add_fetch(&g_image_ovl_bytes, got, __ATOMIC_RELAXED);
        done += got;
    }
    return 0;
}

static uint32_t image_read_raw(uint64_t off, uint64_t addr, uint64_t size)
{
    if (off > g_image_size || size > g_image_size - off) {
        if (__atomic_fetch_add(&g_image_err_logged, 1, __ATOMIC_RELAXED) < 8) {
            O2N_ERR("romfs image: a read of [0x%lx, +0x%lx) runs past its end (0x%lx)",
                    (unsigned long)off, (unsigned long)size, (unsigned long)g_image_size);
        }
        return O2N_FS_RC_OUT_OF_RANGE;
    }
    uint64_t done = 0;
    while (done < size) {
        uint32_t k;
        uint64_t in, left, got = 0;
        if (!o2n_romfs_part_at(g_image_sizes, g_image_nparts, off + done, &k, &in, &left)) {
            return O2N_FS_RC_OUT_OF_RANGE;
        }
        uint64_t n = size - done < left ? size - done : left;
        uint32_t rc = o2n_romfs_file_read(&g_image_parts[k], in, addr + done, n, &got);
        if (rc || got == 0) {
            if (__atomic_fetch_add(&g_image_err_logged, 1, __ATOMIC_RELAXED) < 8) {
                O2N_ERR("romfs image: IFile Read of part %u at 0x%lx (0x%lx bytes): 0x%x, %lu read",
                        k, (unsigned long)in, (unsigned long)n, rc, (unsigned long)got);
            }
            return rc ? rc : O2N_FS_RC_OUT_OF_RANGE;
        }
        done += got;
    }
    return 0;
}

/* 1: the image is served; 0: there is one, and it cannot be served; -1: there is none. */
static int image_start(const char *dir, const char *dev)
{
    char path[FS_MAX_PATH];
    struct stat st;
    int pl = snprintf(path, sizeof(path), "%s%s", dir, IMAGE_SUFFIX);
    if (pl < 0 || (size_t)pl >= sizeof(path) || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return -1;
    }
    u64 t0 = armGetSystemTick();
    uint32_t np;
    uint64_t total;
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (!sd || !parts_scan(path, &np, &total)) {
        O2N_ERR("romfs image: %s cannot be read; not served", path);
        return 0;
    }
    for (uint32_t k = 0; k < np; k++) {
        char pp[FS_MAX_PATH];
        snprintf(pp, sizeof(pp), "%s/%u", path + strlen(dev), k);
        s64 size = 0;
        Result rc = fsFsOpenFile(sd, pp, FsOpenMode_Read, &g_image_files[k]);
        if (R_SUCCEEDED(rc)) {
            rc = fsFileGetSize(&g_image_files[k], &size);
        }
        if (R_FAILED(rc)) {
            O2N_ERR("romfs image: open %s: 0x%x; not served", pp, rc);
            for (uint32_t j = 0; j <= k && j < np; j++) {
                if (serviceIsActive(&g_image_files[j].s)) {
                    fsFileClose(&g_image_files[j]);
                }
            }
            return 0;
        }
        g_image_parts[k].session = g_image_files[k].s.session;
        g_image_parts[k].object = g_image_files[k].s.object_id;
        g_image_sizes[k] = (uint64_t)size;
    }
    g_image_nparts = np;
    g_image_size = total;
    /* The header's first word is its own size (0x50): a cheap check that part 0 is an image. */
    uint8_t head[16] = {0};
    if (image_read(0, (uint64_t)(uintptr_t)head, sizeof(head)) != 0 || head[0] != 0x50 ||
        head[1] || head[2] || head[3]) {
        O2N_ERR("romfs image: %s/0 does not start with a RomFS header; not served", path);
        return 0;
    }
    g_storage.size = g_image_size;
    g_storage.read = image_read;
    o2n_ipc_set_rom_storage(&g_storage);
    O2N_INFO("romfs image: %s, %u parts, 0x%lx bytes, %lu ms; served for fsp-srv 200 (the romfs "
             "folder is not listed)",
             path, np, (unsigned long)total,
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    return 1;
}

bool o2n_romfs_start(const char *dir, const char *const *hide, uint32_t nhide)
{
    if (!dir || !dir[0]) {
        O2N_INFO("romfs: the dump has no romfs folder; fsp-srv 200 goes to the service");
        return false;
    }
    const char *dev = "sdmc:";
    if (strncmp(dir, dev, strlen(dev)) != 0) {
        O2N_ERR("romfs: %s is not on the SD card; not served", dir);
        return false;
    }
    int im = image_start(dir, dev);
    if (im >= 0) {
        return im == 1;
    }
    u64 t0 = armGetSystemTick();
    Walk w = {0};
    w.e = (O2nRomfsEntry *)calloc(ROMFS_MAX_ENTRIES, sizeof(O2nRomfsEntry));
    w.nparts = (uint8_t *)calloc(ROMFS_MAX_ENTRIES, 1);
    w.hide = hide;
    w.nhide = nhide < O2N_ROMFS_HIDE_MAX ? nhide : O2N_ROMFS_HIDE_MAX;
    if (!w.e || !w.nparts) {
        O2N_ERR("romfs: out of memory; not served");
        return false;
    }
    char err[160] = "";
    if (!walk(&w, dir, "")) {
        if (w.full) {
            O2N_ERR("romfs: more than %u files and folders; not served", ROMFS_MAX_ENTRIES);
        }
        free_walk(&w);
        return false;
    }
    for (uint32_t i = 0; i < w.nhide; i++) {
        if (!w.hit[i]) {
            O2N_ERR("romfs: romfs_hide %s matches nothing in %s", w.hide[i], dir);
        }
    }
    if (o2n_romfs_build(w.e, w.n, &g_img, err, sizeof(err)) != 0) {
        O2N_ERR("romfs: %s; not served", err);
        free_walk(&w);
        return false;
    }
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    g_handles = (O2nRomfsHandle *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsHandle));
    g_files = (FsFile *)calloc(w.n ? w.n : 1, sizeof(FsFile));
    uint32_t np = w.parts ? w.parts : 1, parts_open = 0;
    g_part_files = (FsFile *)calloc(np, sizeof(FsFile));
    g_part_handles = (O2nRomfsHandle *)calloc(np, sizeof(O2nRomfsHandle));
    g_part_sizes = (uint64_t *)calloc(np, sizeof(uint64_t));
    /* More files (and parts) than O2N_ROMFS_OPEN_AT_BOOT: the rest are
       opened when first read, as objects of the SD card's domain session,
       by their path in the folder (the read log's names). */
    uint32_t want = 0;
    for (uint32_t i = 0; i < w.n; i++) {
        want += w.e[i].dir ? 0 : w.nparts[i] ? w.nparts[i] : 1;
    }
    bool lazy = want > O2N_ROMFS_OPEN_AT_BOOT;
    if (lazy) {
        g_lazy = (O2nRomfsLazy *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsLazy));
        g_root = strdup(dir + strlen(dev));
    }
    /* For the read log and those opens: each file's path, the walk's until
       the romfs is served, and its counters. Without them the reads are
       only counted in total. */
    g_names = (const char **)calloc(w.n ? w.n : 1, sizeof(char *));
    g_fstat = (O2nRomfsFileStat *)calloc(w.n ? w.n : 1, sizeof(O2nRomfsFileStat));
    if (g_names && g_fstat) {
        for (uint32_t i = 0; i < w.n; i++) {
            g_names[i] = w.e[i].path;
        }
    } else {
        if (!lazy) {
            O2N_ERR("romfs: out of memory for the per-file read log; reads are counted in total");
        }
        free(g_names);
        free(g_fstat);
        g_names = NULL;
        g_fstat = NULL;
    }
    bool ok = sd && g_handles && g_files && g_part_files && g_part_handles && g_part_sizes &&
              (!lazy || (g_lazy && g_root && g_names));
    if (ok && lazy && sd->s.object_id == 0) {
        O2N_ERR("romfs: %u files, and the SD card's session is not a domain to open those past "
                "%u on; not served",
                want, O2N_ROMFS_OPEN_AT_BOOT);
        ok = false;
    } else if (!ok) {
        O2N_ERR("romfs: %s; not served", sd ? "out of memory" : "no SD card file system");
    }
    uint32_t opened = 0, later = 0;
    for (uint32_t i = 0; ok && i < w.n; i++) {
        if (w.e[i].dir) {
            continue;
        }
        char path[FS_MAX_PATH];
        snprintf(path, sizeof(path), "%s/%s", dir + strlen(dev), w.e[i].path);
        if (w.nparts[i]) {
            ok = open_parts(sd, path, &w, i, &parts_open);
            opened += ok ? w.nparts[i] : 0;
            continue;
        }
        if (lazy && opened >= O2N_ROMFS_OPEN_AT_BOOT) {
            g_lazy[i].lazy = 1;
            later++;
            continue;
        }
        Result rc = fsFsOpenFile(sd, path, FsOpenMode_Read, &g_files[i]);
        if (R_FAILED(rc)) {
            O2N_ERR("romfs: open %s: 0x%x; not served", path, rc);
            ok = false;
            break;
        }
        g_handles[i].session = g_files[i].s.session;
        g_handles[i].object = g_files[i].s.object_id;
        if (opened++ == 0) {
            O2N_INFO("romfs: file objects on session 0x%x (own handle %u), first object %u",
                     g_files[i].s.session, g_files[i].s.own_handle, g_files[i].s.object_id);
        }
    }
    if (ok && !self_check(dir, &w)) {
        O2N_ERR("romfs: the raw read path does not match stdio; not served");
        ok = false;
    }
    if (ok && lazy) {
        o2n_romfs_io_set_lazy(g_lazy, sd->s.session, sd->s.object_id, g_root);
        o2n_romfs_io_set(&g_img, g_handles, g_names, NULL);
        if (!lazy_check(dir, &w)) {
            O2N_ERR("romfs: opening files at their first read does not work; not served");
            ok = false;
        }
    }
    if (!ok) {
        o2n_romfs_io_set(NULL, NULL, NULL, NULL);
        o2n_romfs_io_set_lazy(NULL, 0, 0, NULL);
        free(g_lazy);
        free(g_root);
        free(g_names); /* its paths are the walk's */
        free(g_fstat);
        g_lazy = NULL;
        g_root = NULL;
        g_names = NULL;
        g_fstat = NULL;
        for (uint32_t i = 0; g_files && i < w.n; i++) {
            if (!w.e[i].dir && serviceIsActive(&g_files[i].s)) {
                fsFileClose(&g_files[i]);
            }
        }
        for (uint32_t k = 0; g_part_files && k < parts_open; k++) {
            fsFileClose(&g_part_files[k]);
        }
        free(g_files);
        free(g_handles);
        free(g_part_files);
        free(g_part_handles);
        free(g_part_sizes);
        g_files = NULL;
        g_handles = NULL;
        g_part_files = NULL;
        g_part_handles = NULL;
        g_part_sizes = NULL;
        o2n_romfs_free(&g_img);
        free_walk(&w);
        return false;
    }
    /* The names take the walk's paths over. */
    for (uint32_t i = 0; g_names && i < w.n; i++) {
        w.e[i].path = NULL;
    }
    free_walk(&w);
    o2n_romfs_io_set(&g_img, g_handles, g_names, g_fstat);
    g_storage.size = g_img.size;
    g_storage.read = o2n_romfs_io_read;
    o2n_ipc_set_rom_storage(&g_storage);
    char more[96] = "";
    if (later) {
        snprintf(more, sizeof(more), " (%u more opened at their first read, at most %u at once)",
                 later, O2N_ROMFS_LAZY_OPEN);
    }
    O2N_INFO("romfs: %u files, %u directories, image 0x%lx bytes (metadata 0x%x at 0x%lx), "
             "%u files open%s, %lu ms; served for fsp-srv 200",
             g_img.file_count, g_img.dir_count, (unsigned long)g_img.size, g_img.meta_size,
             (unsigned long)g_img.meta_offset, opened, more,
             (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    return true;
}

/* The image file of entry e (its size), or NULL. */
static const O2nRomfsFile *file_of_entry(uint32_t e)
{
    for (uint32_t j = 0; j < g_img.file_count; j++) {
        if (g_img.files[j].entry == e) {
            return &g_img.files[j];
        }
    }
    return NULL;
}

/* Whether range r (file entry e) still holds the bytes the pack was made
   over: the file's size and the hash of the range's first bytes. */
static bool overlay_check(const O2nRovlEntry *r, uint32_t e, uint8_t *buf)
{
    const O2nRomfsFile *f = file_of_entry(e);
    if (!f || f->size != r->file_size) {
        O2N_ERR("romfs: %s: %s is 0x%lx bytes, the pack was made for 0x%lx; its range at "
                "+0x%lx is left out",
                O2N_ROVL_NAME, r->path, (unsigned long)(f ? f->size : 0),
                (unsigned long)r->file_size, (unsigned long)r->offset);
        return false;
    }
    uint64_t n = r->length < O2N_ROVL_CHECK ? r->length : O2N_ROVL_CHECK;
    uint32_t rc = o2n_romfs_io_read_file(e, r->offset, (uint64_t)(uintptr_t)buf, n);
    if (rc || o2n_fnv64(O2N_FNV64_INIT, buf, n) != r->check) {
        O2N_ERR("romfs: %s: the bytes of %s at +0x%lx are not the ones the pack was made over "
                "(read 0x%x); the range is left out",
                O2N_ROVL_NAME, r->path, (unsigned long)r->offset, rc);
        return false;
    }
    return true;
}

/* A file of the image by its path (relative, '/' between names): its data's
   offset in the image and its size, through the image's own hash tables. */
static bool image_find(const char *path, uint64_t *at, uint64_t *size)
{
    uint8_t h[0x50];
    if (image_read_raw(0, (uint64_t)(uintptr_t)h, sizeof(h)) != 0) {
        return false;
    }
    uint64_t dh = o2n_rd64(h + 0x08), dhn = o2n_rd64(h + 0x10) / 4, dt = o2n_rd64(h + 0x18);
    uint64_t dts = o2n_rd64(h + 0x20), fh = o2n_rd64(h + 0x28), fhn = o2n_rd64(h + 0x30) / 4;
    uint64_t ft = o2n_rd64(h + 0x38), fts = o2n_rd64(h + 0x40), data = o2n_rd64(h + 0x48);
    if (!dhn || !fhn) {
        return false;
    }
    uint32_t parent = 0; /* the root's entry */
    const char *p = path;
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (!len || len > 0x300) {
            return false;
        }
        bool file = !slash;
        uint64_t hash_tab = file ? fh : dh, tab = file ? ft : dt, tab_size = file ? fts : dts;
        uint32_t head = file ? 0x20 : 0x18, next_at = file ? 24 : 16;
        uint32_t b = o2n_romfs_hash(parent, p, len) % (uint32_t)(file ? fhn : dhn);
        uint8_t w[4];
        if (image_read_raw(hash_tab + (uint64_t)b * 4, (uint64_t)(uintptr_t)w, 4) != 0) {
            return false;
        }
        uint32_t eo = o2n_rd32(w);
        bool found = false;
        for (uint32_t steps = 0; eo != O2N_ROMFS_EMPTY && steps < 4096; steps++) {
            uint8_t e[0x20 + 0x300];
            if ((uint64_t)eo + head > tab_size) {
                return false;
            }
            uint64_t n = head + len;
            if (n > tab_size - eo) {
                n = tab_size - eo;
            }
            if (image_read_raw(tab + eo, (uint64_t)(uintptr_t)e, n) != 0) {
                return false;
            }
            if (o2n_rd32(e) == parent && o2n_rd32(e + head - 4) == len && n == head + len &&
                memcmp(e + head, p, len) == 0) {
                if (file) {
                    *at = data + o2n_rd64(e + 8);
                    *size = o2n_rd64(e + 16);
                    return true;
                }
                parent = eo;
                found = true;
                break;
            }
            eo = o2n_rd32(e + next_at);
        }
        if (!found) {
            return false;
        }
        p = slash + 1;
    }
}

/* movies.pack for a game served from its image (o2n/romfs.h): each range is
   found by its file's path in the image and checked as for the folder. */
static void image_overlay_start(const char *path)
{
    const char *dev = "sdmc:";
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    struct stat st;
    if (!sd || strncmp(path, dev, strlen(dev)) != 0 || stat(path, &st) != 0) {
        return;
    }
    s64 size = 0;
    Result rc = fsFsOpenFile(sd, path + strlen(dev), FsOpenMode_Read, &g_ovl_file);
    if (R_SUCCEEDED(rc)) {
        rc = fsFileGetSize(&g_ovl_file, &size);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("romfs image: open %s: 0x%x; the game's own bytes are served", path, rc);
        return;
    }
    size_t tab = O2N_ROVL_HEADER + (size_t)O2N_ROVL_MAX * O2N_ROVL_ENTRY;
    if ((uint64_t)size < tab) {
        tab = (size_t)size;
    }
    uint8_t *buf = (uint8_t *)malloc(tab > O2N_ROVL_CHECK ? tab : O2N_ROVL_CHECK);
    O2nRovlEntry *ents = (O2nRovlEntry *)calloc(O2N_ROVL_MAX, sizeof(O2nRovlEntry));
    ImageOvl *ov = (ImageOvl *)calloc(O2N_ROVL_MAX, sizeof(ImageOvl));
    u64 got = 0;
    char err[128] = "";
    int n = -1;
    if (buf && ents && ov &&
        R_SUCCEEDED(fsFileRead(&g_ovl_file, 0, buf, tab, FsReadOption_None, &got)) &&
        got == tab) {
        n = o2n_rovl_parse(buf, tab, (uint64_t)size, ents, O2N_ROVL_MAX, err, sizeof(err));
    } else {
        snprintf(err, sizeof(err), "cannot read its entry table");
    }
    uint32_t kept = 0;
    uint64_t bytes = 0;
    for (int i = 0; i < n; i++) {
        uint64_t at = 0, fsize = 0;
        if (!image_find(ents[i].path, &at, &fsize)) {
            O2N_ERR("romfs image: %s names %s, which the image does not have; left out",
                    O2N_ROVL_NAME, ents[i].path);
            continue;
        }
        if (fsize != ents[i].file_size || ents[i].offset > fsize ||
            ents[i].length > fsize - ents[i].offset) {
            O2N_ERR("romfs image: %s: %s is 0x%lx bytes, the pack was made for 0x%lx; left out",
                    O2N_ROVL_NAME, ents[i].path, (unsigned long)fsize,
                    (unsigned long)ents[i].file_size);
            continue;
        }
        uint64_t c = ents[i].length < O2N_ROVL_CHECK ? ents[i].length : O2N_ROVL_CHECK;
        if (image_read_raw(at + ents[i].offset, (uint64_t)(uintptr_t)buf, c) != 0 ||
            o2n_fnv64(O2N_FNV64_INIT, buf, c) != ents[i].check) {
            O2N_ERR("romfs image: %s: the bytes of %s at +0x%lx are not the ones the pack was "
                    "made over; left out",
                    O2N_ROVL_NAME, ents[i].path, (unsigned long)ents[i].offset);
            continue;
        }
        ImageOvl r = {at + ents[i].offset, ents[i].length, ents[i].data};
        uint32_t k = kept;
        while (k && ov[k - 1].at > r.at) {
            ov[k] = ov[k - 1];
            k--;
        }
        ov[k] = r;
        kept++;
        bytes += r.length;
    }
    free(ents);
    free(buf);
    for (uint32_t i = 1; i < kept; i++) {
        if (ov[i - 1].at + ov[i - 1].length > ov[i].at) {
            snprintf(err, sizeof(err), "two ranges overlap in the image");
            kept = 0;
            n = -1;
        }
    }
    if (n < 0) {
        O2N_ERR("romfs image: %s: %s; the game's own bytes are served", path, err);
    }
    if (!kept) {
        fsFileClose(&g_ovl_file);
        free(ov);
        return;
    }
    g_image_ovl_pack = (O2nRomfsHandle){g_ovl_file.s.session, g_ovl_file.s.object_id, 0, NULL,
                                        NULL};
    g_image_novl = kept;
    __atomic_store_n(&g_image_ovl, ov, __ATOMIC_RELEASE);
    O2N_INFO("romfs image: %s: %u of %d ranges are served from it (0x%lx bytes)", O2N_ROVL_NAME,
             kept, n, (unsigned long)bytes);
}

void o2n_romfs_overlay_start(const char *path)
{
    if (g_image_nparts) {
        image_overlay_start(path);
        return;
    }
    const char *dev = "sdmc:";
    if (!g_handles || !g_names || strncmp(path, dev, strlen(dev)) != 0) {
        return;
    }
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    struct stat st;
    if (!sd || stat(path, &st) != 0) {
        return; /* no pack: the game's own bytes */
    }
    s64 size = 0;
    Result rc = fsFsOpenFile(sd, path + strlen(dev), FsOpenMode_Read, &g_ovl_file);
    if (R_SUCCEEDED(rc)) {
        rc = fsFileGetSize(&g_ovl_file, &size);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("romfs: open %s: 0x%x; the game's own bytes are served", path, rc);
        return;
    }
    size_t tab = O2N_ROVL_HEADER + (size_t)O2N_ROVL_MAX * O2N_ROVL_ENTRY;
    if ((uint64_t)size < tab) {
        tab = (size_t)size;
    }
    uint8_t *buf = (uint8_t *)malloc(tab > O2N_ROVL_CHECK ? tab : O2N_ROVL_CHECK);
    O2nRovlEntry *ents = (O2nRovlEntry *)calloc(O2N_ROVL_MAX, sizeof(O2nRovlEntry));
    g_ovl = (O2nRovl *)calloc(O2N_ROVL_MAX, sizeof(O2nRovl));
    u64 got = 0;
    char err[128] = "";
    int n = -1;
    if (buf && ents && g_ovl &&
        R_SUCCEEDED(fsFileRead(&g_ovl_file, 0, buf, tab, FsReadOption_None, &got)) &&
        got == tab) {
        n = o2n_rovl_parse(buf, tab, (uint64_t)size, ents, O2N_ROVL_MAX, err, sizeof(err));
    } else {
        snprintf(err, sizeof(err), "cannot read its entry table");
    }
    uint32_t kept = 0, files = 0, last = UINT32_MAX;
    uint64_t bytes = 0;
    for (int i = 0; i < n; i++) {
        uint32_t e = UINT32_MAX;
        for (uint32_t k = 0; k < g_img.file_count && e == UINT32_MAX; k++) {
            uint32_t ek = g_img.files[k].entry;
            if (g_names[ek] && strcmp(g_names[ek], ents[i].path) == 0) {
                e = ek;
            }
        }
        if (e == UINT32_MAX) {
            O2N_ERR("romfs: %s names %s, which the RomFS does not have; left out", O2N_ROVL_NAME,
                    ents[i].path);
            continue;
        }
        if (!overlay_check(&ents[i], e, buf)) {
            continue;
        }
        /* Sorted by entry, then offset (the pack sorts by path). */
        uint32_t at = kept;
        while (at && (g_ovl[at - 1].entry > e ||
                      (g_ovl[at - 1].entry == e && g_ovl[at - 1].offset > ents[i].offset))) {
            g_ovl[at] = g_ovl[at - 1];
            at--;
        }
        g_ovl[at] = (O2nRovl){e, ents[i].offset, ents[i].length, ents[i].data};
        kept++;
        files += e != last;
        last = e;
        bytes += ents[i].length;
    }
    free(ents);
    free(buf);
    if (n < 0) {
        O2N_ERR("romfs: %s: %s; the game's own bytes are served", path, err);
    }
    if (!kept) {
        fsFileClose(&g_ovl_file);
        free(g_ovl);
        g_ovl = NULL;
        return;
    }
    O2nRomfsHandle h = {g_ovl_file.s.session, g_ovl_file.s.object_id, 0, NULL, NULL};
    o2n_romfs_io_set_overlay(g_ovl, kept, &h);
    O2N_INFO("romfs: %s: %u of %d ranges over %u file(s) are served from it (0x%lx bytes of "
             "the files)",
             O2N_ROVL_NAME, kept, n, files, (unsigned long)bytes);
}
