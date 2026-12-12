/* Host check of the flattened replay walk (o2n_nvn_cmd_walk_flat in
 * include/o2n/nvn_cmd.h): the array walk must yield the identical
 * (op, payload, size) sequence, and the identical walk result, as
 * o2n_nvn_cmd_walk_inline's callback sequence, on the same list. Compile
 * and run on the host:
 *   gcc -std=c11 -Wall -Wextra -Werror tests/nvn_replay_flatten.c -o nvn_replay_flatten
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "o2n/nvn_cmd.h"

#define OPS 64u
#define PAYSZ 96u

/* The records the two walks see, in order. */
typedef struct {
    uint32_t op;
    uint32_t size;
    uint8_t pl[PAYSZ];
} Rec;
typedef struct {
    Rec r[8192];
    uint32_t n;
} Seq;

typedef struct {
    uint64_t seed;
} Flat;

static uint32_t rnd(Flat *f)
{
    f->seed = f->seed * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(f->seed >> 33);
}

static void rec_push(void *ctx, uint32_t op, const void *pl, uint32_t size)
{
    Seq *s = ctx;
    assert(s->n < (uint32_t)(sizeof(s->r) / sizeof(*s->r)));
    if (size > PAYSZ) {
        size = PAYSZ;
    }
    s->r[s->n].op = op;
    s->r[s->n].size = size;
    memcpy(s->r[s->n].pl, pl, size);
    s->n++;
}

static bool flat_cb(uint32_t op, const void *pl, uint32_t size, void *ctx)
{
    Seq *s = ctx;
    assert(s->n < (uint32_t)(sizeof(s->r) / sizeof(*s->r)));
    if (size > PAYSZ) {
        size = PAYSZ;
    }
    s->r[s->n].op = op;
    s->r[s->n].size = size;
    memcpy(s->r[s->n].pl, pl, size);
    s->n++;
    return true;
}

/* Builds one list: npiece pieces of records, joined by one link entry at
 * the end that points at a separate block holding the list's end (0).
 * Returns the handle (the first control entry); *mem, *ctl and *link are
 * malloc'd and must be freed. */
static uint64_t build(Flat *f, uint8_t **mem, uint64_t **ctl, size_t *ctl_n, uint64_t **link,
                      uint32_t npiece, uint32_t maxrec)
{
    size_t cap = 1u << 16;
    uint8_t *m = malloc(cap);
    assert(m);
    size_t used = 0;
    uint64_t *c = NULL;
    size_t cn = 0, ccap = 0;
    for (uint32_t pi = 0; pi < npiece; pi++) {
        uint32_t nrec = 1 + rnd(f) % maxrec;
        size_t need = nrec * (8 + PAYSZ) + 64;
        if (used + need > cap) {
            cap *= 2;
            m = realloc(m, cap);
            assert(m);
        }
        uint8_t *p = m + used;
        for (uint32_t k = 0; k < nrec; k++) {
            uint32_t size = 8 + 8 * (1 + rnd(f) % ((PAYSZ - 8) / 8));
            uint32_t *h = (uint32_t *)p;
            h[0] = rnd(f) % OPS;
            h[1] = size;
            for (uint32_t b = 0; b + 4 <= size - 8; b += 4) {
                *(uint32_t *)(p + 8 + b) = rnd(f);
            }
            p += size;
        }
        size_t len = (size_t)(p - (m + used));
        used += len;
        if (cn + 2 > ccap) {
            ccap = ccap ? ccap * 2 : 16;
            c = realloc(c, ccap * sizeof(*c));
            assert(c);
        }
        c[cn++] = O2N_NVN_CTL_PIECE << 62 | (uint64_t)(len >> 3) << 44 |
                 ((uint64_t)(uintptr_t)(m + used - len) >> 3);
    }
    if (cn + 1 > ccap) {
        ccap = ccap ? ccap * 2 : 16;
        c = realloc(c, ccap * sizeof(*c));
        assert(c);
    }
    uint64_t *l = malloc(16);
    assert(l);
    l[0] = 0;
    c[cn++] = O2N_NVN_CTL_LINK << 62 | ((uint64_t)(uintptr_t)l >> 3);
    *mem = m;
    *ctl = c;
    *ctl_n = cn;
    *link = l;
    return (uint64_t)(uintptr_t)c;
}

static void free_list(uint8_t *m, uint64_t *c, uint64_t *l)
{
    free(m);
    free(c);
    free(l);
}

static void check(const char *what, uint64_t handle)
{
    static Seq a, b; /* 8192 records each: too big for the stack frame */
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    O2nNvnWalk wa, wb;
    memset(&wa, 0, sizeof(wa));
    memset(&wb, 0, sizeof(wb));
    o2n_nvn_cmd_walk_inline(handle, rec_push, &a, &wa);
    bool ok = o2n_nvn_cmd_walk_flat(handle, flat_cb, &b, &wb);
    assert(ok == (wa.bad == 0));
    assert(wa.records == wb.records && wa.pieces == wb.pieces && wa.links == wb.links);
    assert(wa.bad == wb.bad && wa.bad_at == wb.bad_at);
    assert(a.n == b.n);
    for (uint32_t i = 0; i < a.n; i++) {
        assert(a.r[i].op == b.r[i].op);
        assert(a.r[i].size == b.r[i].size);
        assert(memcmp(a.r[i].pl, b.r[i].pl, a.r[i].size) == 0);
    }
    printf("%s: %u records, %u pieces, %u links%s\n", what, wa.records, wa.pieces, wa.links,
           wa.bad ? " (broken)" : "");
}

int main(void)
{
    /* Empty list. */
    uint64_t *e = malloc(16);
    assert(e);
    e[0] = 0;
    check("empty", (uint64_t)(uintptr_t)e);
    free(e);

    Flat f = {12345};
    uint8_t *m;
    uint64_t *c;
    uint64_t *l;
    size_t cn;
    uint64_t h;

    h = build(&f, &m, &c, &cn, &l, 1, 1);
    check("single record", h);
    free_list(m, c, l);

    h = build(&f, &m, &c, &cn, &l, 3, 8);
    check("multi-piece", h);
    free_list(m, c, l);
    h = build(&f, &m, &c, &cn, &l, 2, 200);
    check("linked pieces", h);
    free_list(m, c, l);

    /* The largest record the format allows. */
    size_t cap = O2N_NVN_REC_MAX + 64;
    m = malloc(cap);
    assert(m);
    uint32_t *h0 = (uint32_t *)m;
    h0[0] = 7;
    h0[1] = O2N_NVN_REC_MAX;
    c = malloc(32);
    assert(c);
    c[0] = O2N_NVN_CTL_PIECE << 62 | (uint64_t)(O2N_NVN_REC_MAX >> 3) << 44 |
           ((uint64_t)(uintptr_t)m >> 3);
    c[1] = 0;
    check("max-size record", (uint64_t)(uintptr_t)c);
    free(m);
    free(c);

    /* 100 random lists: pieces, links, random record sizes. */
    for (uint32_t i = 0; i < 100; i++) {
        h = build(&f, &m, &c, &cn, &l, 1 + rnd(&f) % 5, 1 + rnd(&f) % 32);
        static Seq a, b;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        O2nNvnWalk wa, wb;
        memset(&wa, 0, sizeof(wa));
        memset(&wb, 0, sizeof(wb));
        o2n_nvn_cmd_walk_inline(h, rec_push, &a, &wa);
        bool ok = o2n_nvn_cmd_walk_flat(h, flat_cb, &b, &wb);
        assert(ok == (wa.bad == 0));
        assert(wa.records == wb.records && wa.pieces == wb.pieces && wa.links == wb.links &&
               wa.bad == wb.bad && wa.bad_at == wb.bad_at);
        assert(a.n == b.n);
        for (uint32_t k = 0; k < a.n; k++) {
            assert(a.r[k].op == b.r[k].op && a.r[k].size == b.r[k].size &&
                   memcmp(a.r[k].pl, b.r[k].pl, a.r[k].size) == 0);
        }
        free_list(m, c, l);
    }
    printf("100 random lists: identical\n");
    return 0;
}
