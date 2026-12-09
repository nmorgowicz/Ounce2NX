#pragma once

/*
 * nn::codec's video decoders, taken over (src/runtime/vdec.c, vdec_vpx.c;
 * the protocol is o2n/vdec_core.h).
 *
 * The Switch 2 SDK sends every decoder call to a video decoder service
 * (nn::codec::video, IPC) that a Switch 1 does not have. Games whose movie
 * player sits on nn::codec (movie::VideoDecoder in the game's own module,
 * fed by nn::movie's demuxer) get the runtime's decoder instead: VP8 and
 * VP9 with libvpx on a runtime thread, pictures kept as NV12 and copied out
 * by ReadDecoderOutputImageNv12 / Rgba / Bgra. The player waits on two kinds
 * of events, both the SDK's in-process system events (nn::os::
 * CreateSystemEvent, not inter-process: an application on a Switch 1 may
 * make no kernel events, its resource limit allows none): the decoder's
 * submission-ready event, and the nn::syncpt sync point events it arms with
 * a picture's sync handle. nn::os signals them on threads the SDK knows, so
 * what the worker finishes is signalled by a notifier thread made with
 * nn::os::CreateThread. The sync point library is set up by the Switch 2
 * graphics initialisation the runtime replaces, so its events are the
 * runtime's too, and so is nn::gs::TryWaitNativeSync.
 *
 * Not served, each with a typed error logged once: H.264 and AV1 decoders,
 * encrypted input, and HDR readback.
 *
 * Image pools: the game allocates a pitch-linear image buffer
 * (CalculateDecoderImagePoolBuffer's size), fills an image preference, and
 * gets a pool whose native images the decoder writes in place
 * (GetDecoderImagePoolNativeImageHandle answers the pool's base handle;
 * image i is base + i). The NVN layer turns such a handle into a texture
 * by looking the memory, pitch and format up in o2n/native_image.h, where
 * this file and src/common/native_image.c keep the registry. Alias pools
 * (InitializeDecoderAliasImagePool) write into native images another owner
 * registered there. The decoder never frees image memory: it is the
 * client's.
 *
 * The hooks are installed only when every required function below is
 * found, so the game never mixes the SDK's decoder with the runtime's; the
 * graphics table's stops for nn::codec then step aside.
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/hook.h"

/* Runtime addresses of the SDK functions the decoder calls (game threads). */
typedef struct {
    uint64_t create_system_event;  /* nn::os::CreateSystemEvent */
    uint64_t signal_system_event;  /* nn::os::SignalSystemEvent */
    uint64_t clear_system_event;   /* nn::os::ClearSystemEvent */
    uint64_t destroy_system_event; /* nn::os::DestroySystemEvent */
    uint64_t holder_system_event;  /* nn::os::InitializeMultiWaitHolder(SystemEventType) */
    uint64_t trywait_system_event; /* nn::os::TryWaitSystemEvent */
    uint64_t create_thread;        /* nn::os::CreateThread (the notifier) */
    uint64_t start_thread;         /* nn::os::StartThread */
    uint64_t set_thread_name;      /* nn::os::SetThreadName, optional */
} O2nVdecSdk;

extern const O2nHookSym g_o2n_vdec_syms[];
extern const uint32_t g_o2n_vdec_sym_count;
extern const O2nHookDef g_o2n_vdec_hooks[];
/* true: hooked when the game defines it, and not needed for the set. */
extern const bool g_o2n_vdec_hook_optional[];
extern const uint32_t g_o2n_vdec_hook_count;
extern const char *const g_o2n_vdec_need_one[][4];
extern const uint32_t g_o2n_vdec_need_one_count;

/* Boot, launcher thread, before the hooks are installed. */
void o2n_vdec_set_sdk(const O2nVdecSdk *sdk);
/* Boot, launcher thread, outside virtmemLock: starts the decoder's worker.
   Without it every decoder the game makes fails (logged). */
bool o2n_vdec_start(void);
/* The worker starts when the game first opens a decoder, not at boot: a
   Switch 1 application has 96 threads, and a Switch 2 game may want all of
   them at boot. o2n_vdec_defer arms it; the supervisor calls o2n_vdec_tick,
   which starts the worker once a decoder asks for it. */
void o2n_vdec_defer(void);
void o2n_vdec_tick(void);
