/*
 * CPU exception handler. The kernel enters it at our NSO's entry point (the
 * process entry point) for any thread that faults, so it also catches game
 * threads. It runs on libnx's single exception stack and must not use libnx
 * thread state: built with -mgeneral-regs-only, logs through the lock-free
 * ring only, then ends the faulting thread so the stack is free again.
 */

#include <switch/types.h>
#include <switch/arm/thread_context.h>
#include <switch/kernel/svc.h>
#include <switch/result.h>

#include "o2n/commit.h"
#include "o2n/gate.h"
#include "o2n/giveback.h"
#include "o2n/owncmp.h"
#include "o2n/reclaim.h"
#include "o2n/log.h"
#include "o2n/util.h"

alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

uint64_t g_o2n_launcher_tid;
static uint32_t g_crash_count;

bool o2n_gate_readable(uint64_t addr, uint64_t size);

/* Called when the launcher's own main thread faults: write what we have. */
__attribute__((weak)) void o2n_on_launcher_crash(void)
{
}

static const char *ec_name(uint32_t ec)
{
    switch (ec) {
    case 0x00:
        return "undefined instruction";
    case 0x0E:
        return "illegal execution state";
    case 0x15:
        return "svc";
    case 0x18:
        return "system register trap";
    case 0x20:
    case 0x21:
        return "instruction abort";
    case 0x22:
        return "pc alignment";
    case 0x24:
    case 0x25:
        return "data abort";
    case 0x26:
        return "sp alignment";
    case 0x2F:
        return "serror";
    case 0x3C:
        return "brk";
    default:
        return "other";
    }
}

static bool cmp_crash_pointer(const char *name, uint64_t value,
                              const O2nCmpEvent *events, uint32_t count)
{
    bool compressed = o2n_cmp_is_compressed(&g_o2n_owncmp, value);
    bool restored = false;
    for (uint32_t i = 0; i < count; i++) {
        const O2nCmpEvent *e = &events[i];
        if ((e->path == O2N_CMP_EVENT_MAP || e->path == O2N_CMP_EVENT_FAULT ||
             e->path == O2N_CMP_EVENT_RECOVERY) &&
            !e->result && value - e->addr < e->size) {
            restored = true;
        }
    }
    if (compressed || restored) {
        O2N_ERR("  %s 0x%lx: %s%s", name, (unsigned long)value,
                compressed ? "compressed" : "", restored ? " recently restored" : "");
    }
    return compressed || restored;
}

static void cmp_crash_dump(const ThreadExceptionDump *ctx)
{
    O2nCmpEvent events[O2N_CMP_EVENT_COUNT];
    uint64_t end = o2n_cmp_event_count();
    uint64_t start = end > O2N_CMP_EVENT_COUNT ? end - O2N_CMP_EVENT_COUNT : 0;
    uint32_t count = 0;
    for (uint64_t i = start; i < end; i++) {
        if (o2n_cmp_event_get(i, &events[count])) {
            count++;
        }
    }
    O2N_ERR("compressed memory: fault and register matches, then %u recent events:", count);
    bool matched = cmp_crash_pointer("far", ctx->far.x, events, count);
    for (unsigned i = 0; i < 29; i++) {
        char name[8];
        name[0] = 'x';
        name[1] = '0' + i / 10;
        name[2] = '0' + i % 10;
        name[3] = 0;
        matched |= cmp_crash_pointer(name, ctx->cpu_gprs[i].x, events, count);
    }
    matched |= cmp_crash_pointer("fp", ctx->fp.x, events, count);
    matched |= cmp_crash_pointer("lr", ctx->lr.x, events, count);
    matched |= cmp_crash_pointer("sp", ctx->sp.x, events, count);
    matched |= cmp_crash_pointer("pc", ctx->pc.x, events, count);
    if (!matched) {
        O2N_ERR("  no fault or register address is compressed or recently restored");
    }
    for (uint32_t i = 0; i < count; i++) {
        const O2nCmpEvent *e = &events[i];
        const char *path = e->path == O2N_CMP_EVENT_COMPRESS ? "compress" :
                           e->path == O2N_CMP_EVENT_FAULT ? "fault" :
                           e->path == O2N_CMP_EVENT_RECOVERY ? "recovery" : "map";
        O2N_ERR("  %s [0x%lx, +0x%lx) tick %lu thread %lu result 0x%x", path,
                (unsigned long)e->addr, (unsigned long)e->size, (unsigned long)e->tick,
                (unsigned long)e->thread, e->result);
    }
}

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    uint32_t n = __atomic_fetch_add(&g_crash_count, 1, __ATOMIC_ACQ_REL);
    u64 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);

    char pc[48], lr[48];
    o2n_gate_describe(ctx->pc.x, pc, sizeof(pc));
    o2n_gate_describe(ctx->lr.x, lr, sizeof(lr));
    uint32_t ec = ctx->esr >> 26;
    O2N_ERR("crash #%u on thread %lu: %s (desc 0x%x, esr 0x%x) at %s, lr %s, far 0x%lx", n,
            (unsigned long)tid, ec_name(ec), ctx->error_desc, ctx->esr, pc, lr,
            (unsigned long)ctx->far.x);
    cmp_crash_dump(ctx);
    /* A fault in the lazy heap that the exception entry passed on. */
    bool out_of_memory = false;
    if (ec == 0x24 && (ctx->esr & 0x3c) == 0x04 && o2n_commit_inside(&g_o2n_commit, ctx->far.x)) {
        if (g_o2n_commit.fail_count) {
            out_of_memory = true;
            O2N_ERR("lazy memory: no memory for the chunk at 0x%lx (map result 0x%x) with %lu "
                    "MiB mapped: the game ran out of memory here",
                    (unsigned long)g_o2n_commit.fail_addr, g_o2n_commit.fail_rc,
                    (unsigned long)(o2n_commit_bytes(&g_o2n_commit) >> 20));
        } else if (g_o2n_commit.gave_up) {
            O2N_ERR("lazy memory: the chunk is marked mapped but the access kept faulting");
        }
    }
    if (__atomic_load_n(&g_o2n_gate_phys.maps, __ATOMIC_RELAXED)) {
        O2N_ERR("game memory: %lu MiB mapped by the game itself (%lu MiB of it given back by the "
                "runtime; peak %lu MiB), %lu failed map(s)%s",
                (unsigned long)(__atomic_load_n(&g_o2n_gate_phys.mapped, __ATOMIC_RELAXED) >> 20),
                (unsigned long)(__atomic_load_n(&g_o2n_gb.out, __ATOMIC_RELAXED) >> 20),
                (unsigned long)(__atomic_load_n(&g_o2n_gate_phys.peak, __ATOMIC_RELAXED) >> 20),
                (unsigned long)__atomic_load_n(&g_o2n_gate_phys.failed, __ATOMIC_RELAXED),
                __atomic_load_n(&g_o2n_gate_phys.pending, __ATOMIC_RELAXED)
                    ? ", the last one too: no map has succeeded since"
                    : "");
    }

    if (n == 0) {
        for (int r = 0; r < 28; r += 4) {
            O2N_ERR("  x%-2d %016lx %016lx %016lx %016lx", r, (unsigned long)ctx->cpu_gprs[r].x,
                    (unsigned long)ctx->cpu_gprs[r + 1].x, (unsigned long)ctx->cpu_gprs[r + 2].x,
                    (unsigned long)ctx->cpu_gprs[r + 3].x);
        }
        O2N_ERR("  x28 %016lx fp %016lx lr %016lx sp %016lx pstate %x",
                (unsigned long)ctx->cpu_gprs[28].x, (unsigned long)ctx->fp.x,
                (unsigned long)ctx->lr.x, (unsigned long)ctx->sp.x, ctx->pstate);
        uint64_t p = ctx->pc.x & ~3ULL;
        if (o2n_gate_readable(p - 8, 20)) {
            const uint32_t *w = (const uint32_t *)(uintptr_t)(p - 8);
            O2N_ERR("  code at pc-8: %08x %08x [%08x] %08x %08x", w[0], w[1], w[2], w[3], w[4]);
        }
        /* Frame-pointer backtrace. */
        uint64_t fp = ctx->fp.x;
        for (int depth = 0; depth < 24 && fp && !(fp & 0xF); depth++) {
            if (!o2n_gate_readable(fp, 16)) {
                break;
            }
            const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
            char where[48];
            o2n_gate_describe(frame[1], where, sizeof(where));
            O2N_ERR("  #%-2d %s", depth, where);
            if (frame[0] <= fp) {
                break;
            }
            fp = frame[0];
        }
    }

    if (tid == g_o2n_launcher_tid) {
        o2n_on_launcher_crash();
        svcBreak(BreakReason_Panic, 0, 0);
    }
    o2n_gate_stop(out_of_memory ? O2N_STOP_MEMORY : O2N_STOP_CRASH, ctx->error_desc, ctx->pc.x,
                  ctx->far.x, ctx->pc.x);
    svcExitThread();
}
