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

static void load(const char *lines)
{
    FILE *f = fopen("sync_trace_test.ini", "w");
    assert(f);
    fprintf(f, "name = Test\ntitle_id = 0x0100000000000001\n%s", lines);
    fclose(f);
    memset(&gi, 0, sizeof(gi));
    assert(o2n_game_info_load(&gi, "sync_trace_test.ini"));
}

int main(void)
{
    O2nConfig cfg;
    o2n_config_defaults(&cfg);
    assert(!cfg.diagnostics);
    load("");
    assert(!gi.sync_trace && !gi.sync_trace_bad_line);

    load("sync_trace = on\n");
    assert(gi.sync_trace && !gi.sync_trace_bad_line);

    load("sync_trace = off\n");
    assert(!gi.sync_trace && !gi.sync_trace_bad_line);

    load("sync_trace = maybe\n");
    assert(!gi.sync_trace && gi.sync_trace_bad_line == 3);
    remove("sync_trace_test.ini");
    return 0;
}
