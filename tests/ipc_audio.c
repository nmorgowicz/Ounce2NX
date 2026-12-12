/* Host check: cc -std=c11 -Iinclude tests/ipc_audio.c \
 * src/runtime/ipc.c src/common/util.c src/common/log.c src/runtime/iface.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "o2n/config.h"
#include "o2n/ipc.h"
#include "o2n/log.h"
#include "o2n/util.h"
#include "o2n/audren_cpu.h"

/* ipc.c gates the audren:u update on the CPU + manual renderer (audren_cpu.c).
   The host test runs without it, so the gate is false and the update is
   walked as before. */
bool o2n_audren_active(void) { return false; }

static uint8_t update[0x300];
static uint8_t resp_buf[0x100];
static unsigned traced, samples, metadata, errors, commits, voice_lines, resp_lines, hwopus_lines;
static bool sample2048, sample4096;
static char g_voice_line[256];

static void sink(void *ctx, const char *line, size_t len)
{
    (void)ctx;
    (void)len;
    traced += strstr(line, "ipc audio #") != NULL;
    metadata += strstr(line, "update at ") != NULL;
    errors += strstr(line, "ipc audio: ") != NULL;
    if (strstr(line, "voice ") && strstr(line, " in use:")) {
        voice_lines++;
        if (voice_lines == 1) {
            snprintf(g_voice_line, sizeof(g_voice_line), "%s", line);
        }
    }
    resp_lines += strstr(line, "response: played") != NULL;
    hwopus_lines += strstr(line, "hwopus:0 command") != NULL;
    if (strstr(line, "ipc audio sample #")) {
        samples++;
        assert(strstr(line, "audren:u:0 cmif 4") != NULL);
        sample2048 |= strstr(line, "#2048:") != NULL;
        sample4096 |= strstr(line, "#4096:") != NULL;
    }
}

static bool readable(uint64_t addr, uint64_t size)
{
    uint64_t lo = (uint64_t)(uintptr_t)update;
    uint64_t hi = (uint64_t)(uintptr_t)resp_buf;
    return (addr >= lo && addr + size <= lo + sizeof(update)) ||
           (addr >= hi && addr + size <= hi + sizeof(resp_buf));
}

static uint32_t commit(uint64_t addr, uint64_t size)
{
    assert(addr == 0x12345000 && size == 0x1000);
    commits++;
    return 0;
}

static void request(uint8_t *msg)
{
    memset(msg, 0, 128);
    uint64_t addr = (uint64_t)(uintptr_t)update;
    o2n_wr32(msg, 4u | (1u << 20)); /* request, one A buffer */
    o2n_wr32(msg + 4, 8); /* raw words, including alignment */
    o2n_wr32(msg + 8, sizeof(update));
    o2n_wr32(msg + 12, (uint32_t)addr);
    o2n_wr32(msg + 16, (uint32_t)(((addr >> 32) & 15) << 28) |
                         (uint32_t)(((addr >> 36) & 0x3fffff) << 2));
    o2n_wr32(msg + 32, 0x49434653); /* SFCI */
    o2n_wr32(msg + 40, 4); /* RequestUpdate */
}

static void reply(uint8_t *msg, uint32_t result)
{
    memset(msg, 0, 128);
    /* Response: type 6, n_recv 1 at bits 24-27, n_data 12 words (48 bytes:
       12-byte B descriptor at +8, then SFCO header at +32 after align). */
    o2n_wr32(msg, 6u | (1u << 24));
    o2n_wr32(msg + 4, 12);
    uint64_t raddr = (uint64_t)(uintptr_t)resp_buf;
    o2n_wr32(msg + 8, 0x100); /* B buffer size */
    o2n_wr32(msg + 12, (uint32_t)raddr);
    o2n_wr32(msg + 16, (uint32_t)(((raddr >> 32) & 15) << 28) |
                         (uint32_t)(((raddr >> 36) & 0x3fffff) << 2));
    o2n_wr32(msg + 32, 0x4f434653); /* SFCO */
    o2n_wr32(msg + 40, result);
}

int main(void)
{
    o2n_log_set_level(O2N_LOG_INFO);
    o2n_ipc_reset();
    o2n_ipc_set_readable(readable);
    o2n_ipc_set_writable(readable);
    o2n_ipc_set_commit(commit);
    o2n_ipc_name_handle(0x1234, "audren:u:0");
    o2n_ipc_name_handle(0x5678, "hwopus:0");
    o2n_ipc_audio_set_dump(1);
    uint8_t msg[128], resp[128];
    reply(resp, 0);
    for (unsigned i = 1; i <= 4096; i++) {
        memset(update, 0, sizeof(update));
        o2n_wr32(update, 0x40764552);
        o2n_wr32(update + 4, 0x10); /* behaviour */
        o2n_wr32(update + 8, 0x20); /* pools */
        o2n_wr32(update + 0x10, 0x70); /* resources: one entry, before voices */
        o2n_wr32(update + 0xc, 0x170); /* voices: one voice */
        o2n_wr32(update + 0x40, 0x40764552);
        o2n_wr64(update + 0x50, 0x12345000);
        o2n_wr64(update + 0x58, 0x1000);
        o2n_wr32(update + 0x60, i == 1 ? 4 : 5);
        /* One in-use voice at +0xe0 (after header 0x40 + behaviour 0x10 + pools 0x20 +
           resources 0x70). */
        uint8_t *v = update + 0xe0;
        o2n_wr32(v, 42); /* id */
        v[8] = 1; /* new */
        v[9] = 1; /* in use */
        v[0x0a] = 0; /* state: started */
        v[0x0b] = 2; /* format: PCM16 */
        o2n_wr32(v + 0x0c, 48000); /* sample rate */
        v[0x18] = 2; /* channel count */
        o2n_wr32(v + 0x58, 0); /* mix ID */
        o2n_wr32(v + 0x5c, 0); /* splitter ID */
        o2n_wr32(v + 0x60, 1); /* wave buffer count */
        /* Response: header then one voice entry at +0xe0 (after behaviour 0x10 + pools
           0x20 + resources 0x70). */
        memset(resp_buf, 0, sizeof(resp_buf));
        o2n_wr32(resp_buf, 0x40564552);
        o2n_wr32(resp_buf + 4, 0x10); /* behaviour */
        o2n_wr32(resp_buf + 8, 0x20); /* pools */
        o2n_wr32(resp_buf + 0x10, 0x70); /* resources: one entry, before voices */
        o2n_wr32(resp_buf + 0xc, 1); /* one voice */
        o2n_wr64(resp_buf + 0xe0, 1000 + i); /* played samples */
        o2n_wr32(resp_buf + 0xe8, 1); /* wave buffers consumed */
        request(msg);
        O2nIpcCall c;
        o2n_ipc_begin(&c, 0x1234, msg, sizeof(msg));
        o2n_ipc_translate(&c, msg, sizeof(msg));
        assert(o2n_rd32(update) == 0x40564552);
        assert(o2n_rd32(update + 0x40) == 0x40564552);
        if (i == 2048) {
            /* Another audio call completes while the sampled one is in flight. */
            O2nIpcCall other;
            o2n_ipc_begin(&other, 0x5678, msg, sizeof(msg));
            o2n_ipc_end(&other, 0, resp, sizeof(resp), O2N_TRACE_OFF);
        }
        o2n_ipc_end(&c, 0, resp, sizeof(resp), O2N_TRACE_OFF);
        o2n_log_drain(sink, NULL);
    }
    assert(traced == 1 && samples == 2 && sample2048 && sample4096);
    assert(metadata == 3 && commits == 1);
    assert(errors == 0);
    assert(voice_lines >= 3); /* at least one voice line per sampled update */
    assert(resp_lines >= 3); /* at least one response line per sampled update */
    /* The voice lines read the voice section after the resources section: the
       first in-use voice's fields are the ones the test wrote at +0xe0. */
    assert(strstr(g_voice_line, "id 42") && strstr(g_voice_line, "rate 48000"));

    /* Later service and kernel failures are visible, but bounded. */
    for (unsigned i = 0; i < 40; i++) {
        request(msg);
        O2nIpcCall c;
        o2n_ipc_begin(&c, 0x5678, msg, sizeof(msg));
        reply(resp, 0x1234);
        o2n_ipc_end(&c, i & 1 ? 0x3456 : 0, resp, sizeof(resp), O2N_TRACE_OFF);
        o2n_log_drain(sink, NULL);
    }
    assert(errors == 32);
    o2n_ipc_audio_set_dump(0);
    O2nIpcCall c;
    request(msg);
    o2n_ipc_begin(&c, 0x5678, msg, sizeof(msg));
    o2n_ipc_end(&c, 0x3456, resp, sizeof(resp), O2N_TRACE_OFF);
    o2n_log_drain(sink, NULL);
    assert(errors == 32 && traced == 1 && samples == 2);
    puts("ipc_audio: ok");
    return 0;
}
