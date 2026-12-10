#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/log.h"

void o2n_log(int level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

static O2nGameInfo gi;

/* Loads a game.ini holding the lines and reports whether it parsed. */
static void load(const char *lines)
{
    FILE *f = fopen("ssbo_test.ini", "w");
    fprintf(f, "name = Test\ntitle_id = 0x0100000000000001\n%s", lines);
    fclose(f);
    memset(&gi, 0, sizeof(gi));
    assert(o2n_game_info_load(&gi, "ssbo_test.ini"));
}

int main(void)
{
    load("");
    assert(!gi.ssbo_snapshot.bytes && !gi.ssbo_snapshot_bad_line);

    load("ssbo_snapshot = 04865110b5bd18b8 fragment 1 21504\n");
    assert(!gi.ssbo_snapshot_bad_line && gi.ssbo_snapshot.bytes == 21504);
    assert(gi.ssbo_snapshot.key == 0x04865110b5bd18b8ull && gi.ssbo_snapshot.stage == 1);
    assert(gi.ssbo_snapshot.slot == 1 && gi.ssbo_snapshot.after == 0);

    load("ssbo_snapshot = 04865110b5bd18b8 fragment 1 21504 after 1600\n");
    assert(!gi.ssbo_snapshot_bad_line && gi.ssbo_snapshot.after == 1600);

    load("ssbo_snapshot = 04865110B5BD18B8 vertex 15 4\n");
    assert(!gi.ssbo_snapshot_bad_line && gi.ssbo_snapshot.stage == 0 &&
           gi.ssbo_snapshot.slot == 15 && gi.ssbo_snapshot.bytes == 4);

    load("ssbo_snapshot = 04865110b5bd18b8 fragment 0 1048576\n");
    assert(!gi.ssbo_snapshot_bad_line && gi.ssbo_snapshot.bytes == O2N_SSBO_SNAPSHOT_MAX);

    /* A repeated line is refused, and names the second line. */
    load("ssbo_snapshot = 04865110b5bd18b8 fragment 1 64\nssbo_snapshot = 04865110b5bd18b8 vertex 1 64\n");
    assert(gi.ssbo_snapshot_bad_line == 4 && !gi.ssbo_snapshot.bytes);

    static const char *const bad[] = {
        "ssbo_snapshot = 04865110b5bd18b fragment 1 64\n",       /* short key */
        "ssbo_snapshot = 04865110b5bd18b8 compute 1 64\n",       /* stage */
        "ssbo_snapshot = 04865110b5bd18b8 fragment 16 64\n",     /* slot */
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1 0\n",       /* bytes */
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1 62\n",      /* not a multiple of 4 */
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1 1048580\n", /* over the limit */
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1\n",         /* no bytes */
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1 64 after\n",
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1 64 later 5\n",
        "ssbo_snapshot = 04865110b5bd18b8 fragment 1 64 after 5 x\n",
        "ssbo_snapshot = 04865110b5bd18b8 fragment x 64\n",
        "ssbo_snapshot = \n",
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        load(bad[i]);
        if (gi.ssbo_snapshot_bad_line != 3 || gi.ssbo_snapshot.bytes) {
            fprintf(stderr, "case %u accepted: %s", i, bad[i]);
            return 1;
        }
    }
    /* draw_skip */
    load("");
    assert(!gi.draw_skip.on && !gi.draw_skip_bad_line);
    load("draw_skip = 04865110b5bd18b8\n");
    assert(!gi.draw_skip_bad_line && gi.draw_skip.on && gi.draw_skip.after == 0 &&
           gi.draw_skip.key == 0x04865110b5bd18b8ull);
    load("draw_skip = 04865110B5BD18B8 after 1500\n");
    assert(!gi.draw_skip_bad_line && gi.draw_skip.on && gi.draw_skip.after == 1500);
    load("draw_skip = 04865110b5bd18b8\ndraw_skip = 04865110b5bd18b8 after 5\n");
    assert(gi.draw_skip_bad_line == 4 && !gi.draw_skip.on);
    static const char *const bad_skip[] = {
        "draw_skip = 04865110b5bd18b\n", "draw_skip = 04865110b5bd18b8 after\n",
        "draw_skip = 04865110b5bd18b8 after x\n", "draw_skip = 04865110b5bd18b8 later 5\n",
        "draw_skip = 04865110b5bd18b8 after 5 x\n", "draw_skip = \n",
    };
    for (unsigned i = 0; i < sizeof(bad_skip) / sizeof(bad_skip[0]); i++) {
        load(bad_skip[i]);
        if (gi.draw_skip_bad_line != 3 || gi.draw_skip.on) {
            fprintf(stderr, "draw_skip case %u accepted: %s", i, bad_skip[i]);
            return 1;
        }
    }
    remove("ssbo_test.ini");
    return 0;
}
