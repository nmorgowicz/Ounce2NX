/* Host check of game.ini's cpu_boost parse (src/common/config.c): off by
 * default, on when the line says so, and an invalid value keeps off and sets
 * clocks_bad_line. Compile and run on the host:
 *   gcc -std=c11 -Wall -Wextra -Werror -I include tests/cpu_boost_config.c \
 *     src/common/config.c src/common/util.c src/common/patch.c \
 *     src/common/bisect.c src/common/peek.c src/common/upscale.c \
 *     -o cpu_boost_config */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "o2n/config.h"
#include "o2n/gfx.h"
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
    FILE *f = fopen("cpu_boost_test.ini", "w");
    assert(f);
    fprintf(f, "name = Test\ntitle_id = 0x0100000000000001\n%s", lines);
    fclose(f);
    memset(&gi, 0, sizeof(gi));
    assert(o2n_game_info_load(&gi, "cpu_boost_test.ini"));
}

int main(void)
{
    /* No line: off, and no bad line. */
    load("");
    assert(!gi.cpu_boost && !gi.clocks_bad_line);

    /* on: the runtime pins the CPU. */
    load("cpu_boost = on\n");
    assert(gi.cpu_boost && !gi.clocks_bad_line);

    /* off: explicit, still off. */
    load("cpu_boost = off\n");
    assert(!gi.cpu_boost && !gi.clocks_bad_line);

    /* An invalid value keeps off and marks the line (line 3 after the two
       header lines). */
    load("cpu_boost = maybe\n");
    assert(!gi.cpu_boost && gi.clocks_bad_line == 3);
    remove("cpu_boost_test.ini");

    /* The re-pin decision (nvn_dk.c o2n_nvn_cpu_boost_wanted): only when the
       pin is on, the clkrst session is open and the CPU reads below 1785.
       When the rate is refused the re-pin logs it with its result code and
       counts it in the frame pacing summary (cpu_boost_repin). */
    assert(!o2n_nvn_cpu_boost_wanted(false, true, 1020));
    assert(!o2n_nvn_cpu_boost_wanted(true, false, 1020));
    assert(!o2n_nvn_cpu_boost_wanted(true, true, 1785));
    assert(!o2n_nvn_cpu_boost_wanted(true, true, 1800));
    assert(o2n_nvn_cpu_boost_wanted(true, true, 1020));
    assert(o2n_nvn_cpu_boost_wanted(true, true, 0));
    return 0;
}
