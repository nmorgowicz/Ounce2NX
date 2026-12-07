#include <stdlib.h>
#include <string.h>

#include "platform.h"

/* The desktop build answers from the environment, so a screenshot script
   can show each state:
     O2N_SD_ROOT      the Ounce2NX folder (default ./sd)
     O2N_UI_APP_TID   a running application's program ID (hex)
     O2N_UI_ICON      "same" or "different": the icon comparison */

const char *o2n_ui_root(void)
{
    const char *r = getenv("O2N_SD_ROOT");
    return r && *r ? r : "./sd";
}

void o2n_ui_running_app(O2nUiApp *out)
{
    memset(out, 0, sizeof(*out));
    const char *t = getenv("O2N_UI_APP_TID");
    if (t && *t) {
        out->tid = strtoull(t, NULL, 16);
        out->pid = 0x51;
    } else {
        out->rc = 0x10f; /* what pm:dmnt says with no application */
    }
}

uint32_t o2n_ui_end_app(uint64_t pid)
{
    (void)pid;
#ifdef _WIN32
    _putenv("O2N_UI_APP_TID="); /* an empty value removes it */
#else
    unsetenv("O2N_UI_APP_TID");
#endif
    return 0;
}

uint32_t o2n_ui_icon_compare(uint64_t tid, O2nUiIcon *out)
{
    (void)tid;
    memset(out, 0, sizeof(*out));
    const char *v = getenv("O2N_UI_ICON");
    out->cache_bytes = 0x4c2a;
    out->storage_bytes = v && strcmp(v, "different") == 0 ? 0x5180 : 0x4c2a;
    out->same = out->cache_bytes == out->storage_bytes;
    return 0;
}

uint32_t o2n_ui_icon_cache_clear(void)
{
    return 0;
}
