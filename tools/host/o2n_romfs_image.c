/* The whole RomFS of a dump's romfs folder as one image, in parts that FAT32 holds:
   <out>/0, 1, ... (0xFFFF0000 bytes each, the last shorter), the folder the runtime serves as is
   (romfs.o2n-image next to the dump's romfs folder; src/runtime/romfs_boot.c). For a game of more
   files than the runtime lists at boot, or than a FAT32 folder holds (about 65536 slots: a long
   name takes three or more).

   The image is built by the runtime's own code (src/common/romfs.c) and written span by span with
   o2n_romfs_span, so it holds the bytes the runtime would serve from the loose files.

   Build: cc -O2 -Iinclude -o o2n_romfs_image tools/host/o2n_romfs_image.c src/common/romfs.c \
              src/common/util.c
   Use:   find <romfs> ... | o2n_romfs_image <romfs> <out>   (stdin: one line per entry,
          "f <size> <path>" or "d 0 <path>" for an empty folder; path relative to <romfs>) */
#include "o2n/romfs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define PART 0xFFFF0000ull

static FILE *g_out;
static unsigned g_part;
static uint64_t g_in_part, g_written;
static const char *g_dir;

static void die(const char *what)
{
    fprintf(stderr, "o2n_romfs_image: %s: %s\n", what, errno ? strerror(errno) : "failed");
    exit(1);
}

static void next_part(void)
{
    if (g_out && fclose(g_out) != 0) {
        die("close a part");
    }
    char p[4096];
    snprintf(p, sizeof(p), "%s/%u", g_dir, g_part++);
    g_out = fopen(p, "wb");
    if (!g_out) {
        die(p);
    }
    g_in_part = 0;
}

static void put(const void *b, uint64_t n)
{
    const uint8_t *p = (const uint8_t *)b;
    while (n) {
        if (g_in_part == PART) {
            next_part();
        }
        uint64_t k = PART - g_in_part < n ? PART - g_in_part : n;
        if (fwrite(p, 1, k, g_out) != k) {
            die("write");
        }
        g_in_part += k;
        g_written += k;
        p += k;
        n -= k;
    }
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: o2n_romfs_image <romfs folder> <out folder>  (entries on stdin)\n");
        return 2;
    }
    const char *root = argv[1];
    g_dir = argv[2];
    size_t cap = 1 << 16, n = 0;
    O2nRomfsEntry *e = malloc(cap * sizeof(*e));
    char line[8192];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\n")] = 0;
        char kind;
        unsigned long long size;
        int at = 0;
        if (sscanf(line, "%c %llu %n", &kind, &size, &at) != 2 || !line[at]) {
            fprintf(stderr, "o2n_romfs_image: bad line: %s\n", line);
            return 1;
        }
        if (n == cap) {
            cap *= 2;
            e = realloc(e, cap * sizeof(*e));
        }
        if (!e) {
            die("memory");
        }
        e[n].path = strdup(line + at);
        e[n].size = size;
        e[n].dir = kind == 'd';
        n++;
    }
    O2nRomfsImage img;
    char err[256] = "";
    if (o2n_romfs_build(e, (uint32_t)n, &img, err, sizeof(err)) != 0) {
        fprintf(stderr, "o2n_romfs_image: %s\n", err);
        return 1;
    }
    fprintf(stderr, "image: %u files, %u folders, 0x%llx bytes (%.2f GiB), metadata 0x%x at 0x%llx\n",
            img.file_count, img.dir_count, (unsigned long long)img.size, img.size / 1073741824.0,
            img.meta_size, (unsigned long long)img.meta_offset);
    mkdir(g_dir, 0755);
    next_part();
    static uint8_t zero[1 << 16], buf[1 << 20];
    uint64_t off = 0;
    uint32_t open_file = UINT32_MAX;
    FILE *src = NULL;
    time_t last = time(NULL), t0 = last;
    while (off < img.size) {
        O2nRomfsSpan s;
        if (!o2n_romfs_span(&img, off, img.size - off, &s)) {
            die("span");
        }
        if (s.kind == O2N_ROMFS_SPAN_MEM) {
            put(s.mem, s.len);
        } else if (s.kind == O2N_ROMFS_SPAN_ZERO) {
            for (uint64_t d = 0; d < s.len;) {
                uint64_t k = s.len - d < sizeof(zero) ? s.len - d : sizeof(zero);
                put(zero, k);
                d += k;
            }
        } else {
            if (open_file != s.file) {
                if (src) {
                    fclose(src);
                }
                char p[4096];
                snprintf(p, sizeof(p), "%s/%s", root, e[img.files[s.file].entry].path);
                src = fopen(p, "rb");
                if (!src) {
                    die(p);
                }
                open_file = s.file;
            }
            if (fseeko(src, (off_t)s.file_off, SEEK_SET) != 0) {
                die("seek");
            }
            for (uint64_t d = 0; d < s.len;) {
                uint64_t k = s.len - d < sizeof(buf) ? s.len - d : sizeof(buf);
                if (fread(buf, 1, k, src) != k) {
                    errno = 0;
                    die(e[img.files[s.file].entry].path);
                }
                put(buf, k);
                d += k;
            }
        }
        off += s.len;
        time_t now = time(NULL);
        if (now - last >= 10) {
            last = now;
            double rate = g_written / 1e6 / (double)(now - t0 ? now - t0 : 1);
            fprintf(stderr, "  %.1f%%  %.2f of %.2f GiB  %.0f MB/s  about %.0f min left\n",
                    100.0 * off / img.size, off / 1073741824.0, img.size / 1073741824.0, rate,
                    (img.size - off) / 1e6 / (rate > 0 ? rate : 1) / 60);
        }
    }
    if (src) {
        fclose(src);
    }
    if (fclose(g_out) != 0) {
        die("close the last part");
    }
    fprintf(stderr, "done: %u parts, 0x%llx bytes\n", g_part, (unsigned long long)g_written);
    return 0;
}
