/* Host check: cc -std=c11 -Iinclude tests/s2_audio_notify.c \
 * src/runtime/s2only.c src/common/util.c src/common/log.c */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "o2n/config.h"
#include "o2n/log.h"
#include "o2n/s2only.h"
#include "o2n/iface.h"
#include "o2n/util.h"

/* A SystemEvent whose type byte (offset 0x28) CreateSystemEvent writes and
   SignalSystemEvent sets. */
static uint8_t ev[0x40];
static unsigned created, signalled;
static uint32_t create_rc;

static uint32_t fake_create(void *e, int mode, bool signal)
{
    (void)mode;
    (void)signal;
    assert(e == ev);
    created++;
    o2n_wr32((uint8_t *)e + 0x28, 1); /* the SDK writes the event's type byte here */
    return create_rc;
}

static void fake_signal(void *e)
{
    assert(e == ev);
    signalled++;
    o2n_wr32((uint8_t *)e + 0x28, 1 | 2); /* signalled, and still the event's type */
}

int main(void)
{
    o2n_log_set_level(O2N_LOG_INFO);
    O2nS2Audio sdk = {0};
    sdk.create_system_event = (uint64_t)(uintptr_t)fake_create;
    sdk.signal_system_event = (uint64_t)(uintptr_t)fake_signal;
    o2n_s2_audio_set_sdk(&sdk);

    memset(ev, 0, sizeof(ev));
    create_rc = 0;
    assert(o2n_s2_audio_out_notification(ev) == 0);
    assert(created == 1 && signalled == 1);
    assert((o2n_rd32(ev + 0x28) & 2) != 0); /* signalled before the game waits */

    /* A create failure signals nothing. */
    memset(ev, 0, sizeof(ev));
    created = signalled = 0;
    create_rc = 0x1234;
    assert(o2n_s2_audio_out_notification(ev) == 0x1234);
    assert(created == 1 && signalled == 0);

    /* No create_system_event: an error, nothing made. */
    o2n_s2_audio_set_sdk(&(O2nS2Audio){0});
    created = signalled = 0;
    assert(o2n_s2_audio_out_notification(ev) == O2N_IPC_RC_UNKNOWN_COMMAND);
    assert(created == 0 && signalled == 0);

    o2n_log_drain(NULL, NULL);
    puts("s2_audio_notify: ok");
    return 0;
}
