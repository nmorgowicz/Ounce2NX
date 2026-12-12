#pragma once

/*
 * The game's own SDK audio renderer, run in CPU + manual mode (src/runtime/
 * audren_cpu.c). The Switch 2 SDK's nn::audio renderer can render on the
 * CPU and be driven by hand (AudioRendererParameter +0x2c renderingDevice =
 * 1 CPU, +0x30 executionMode = 1 manual): OpenAudioRenderer then goes
 * through the in-process DFC manager, RequestUpdate is parsed in process,
 * and rendering happens on the CPU of whichever thread calls
 * nn::audio::ExecuteAudioRendererRendering, which signals the renderer's
 * event. The runtime forces that mode, runs the SDK's CommandListProcessor
 * itself on a runtime thread every 5 ms under the SDK's update lock, takes
 * the DeviceSink command's output and plays it through libnx's audout
 * (48 kHz stereo PCM16). Both OpenAudioRenderer forms are hooked: the event
 * form hands the SDK a CPU + manual copy of the game's parameter, so the SDK
 * creates the game's renderer event instead of asking a CPU renderer for a
 * DSP one; that event is signalled once per rendered frame, since the runtime,
 * not the game, renders.
 *
 * This is nxnative's approach (dm/host/hle_audren.c, MIT; Copyright (c)
 * 2026 seedds), ported to the Switch 1 runtime: the same CPU + manual
 * forcing, work-buffer contract, render thread, update-lock read-off and
 * DeviceSink capture, with the host output replaced by audout.
 *
 * Off by default: the game.ini option audio_renderer_cpu turns it on for one
 * game. Without it (or when the SDK's renderer is not in the process) the
 * Switch 2 audren:u updates pass through to the Switch 1 renderer as before
 * (ipc.c).
 */

#include <stdbool.h>
#include <stdint.h>

#include "o2n/hook.h"

/* nn::audio functions the renderer calls, found by name at boot (0 when the
   game's SDK lacks one). */
typedef struct {
    uint64_t work_size;         /* nn::audio::GetAudioRendererWorkBufferSize */
    uint64_t open;              /* nn::audio::OpenAudioRenderer (no event) */
    uint64_t open_ev;           /* nn::audio::OpenAudioRenderer (with event) */
    uint64_t close;             /* nn::audio::CloseAudioRenderer */
    uint64_t exec;              /* nn::audio::ExecuteAudioRendererRendering */
    uint64_t exec_impl;         /* ...::AudioRendererManagerImpl::AudioRendererImpl::ExecuteAudioRendererRendering */
    uint64_t exec_ars;          /* ...::AudioRenderSystem::ExecuteAudioRendererRendering (SDK 20) */
    uint64_t update;            /* ...::AudioRenderSystem::Update */
    uint64_t update_impl;       /* ...::AudioRenderSystem::UpdateImpl (SDK 19+) */
    uint64_t mode;              /* ...::AudioRenderSystem::GetExecutionMode */
    uint64_t device;            /* ...::AudioRenderSystem::GetRenderingDevice */
    uint64_t cbuf;              /* ...::AudioRenderSystem::GetCommandBufferWorkBuffer */
    uint64_t cbsz;              /* ...::AudioRenderSystem::GetCommandBufferWorkBufferSize */
    uint64_t gen;               /* ...::AudioRenderSystem::GenerateCommand(ptr, size) */
    uint64_t gen20;             /* ...::AudioRenderSystem::GenerateCommand(Span) (SDK 20) */
    uint64_t tmax;              /* nn::audio::dsp::CommandListProcessor::SetProcessTimeMax */
    uint64_t setup;             /* nn::audio::dsp::CommandListProcessor::Setup */
    uint64_t process;           /* nn::audio::dsp::CommandListProcessor::Process */
    uint64_t lock;              /* nn::os::SdkMutexType::Lock */
    uint64_t unlock;            /* nn::os::SdkMutexType::Unlock */
    uint64_t lock_mutex;        /* nn::os::LockMutex (SDK without SdkMutexType) */
    uint64_t unlock_mutex;      /* nn::os::UnlockMutex */
    uint64_t clear_event;       /* nn::os::ClearSystemEvent */
    uint64_t signal_event;      /* nn::os::SignalSystemEvent */
} O2nAudRenSdk;

/* The SDK functions the renderer's hooks call (boot finds them by name). */
extern const O2nHookSym g_o2n_audren_syms[];
extern const uint32_t g_o2n_audren_sym_count;
/* The hooks (audren_cpu.c), installed when the setting is on and the game's
   SDK has the renderer in the process. */
extern const O2nHookDef g_o2n_audren_hooks[];
extern const uint32_t g_o2n_audren_hook_count;

/* Boot: the renderer is in the game's SDK (ExecuteAudioRendererRendering is
   defined). false: the SDK's client talks to audren:u, served as before. */
bool o2n_audren_in_process(const O2nAudRenSdk *sdk);
/* Boot: the CPU + manual renderers are taken over (audren_cpu.c). */
void o2n_audren_set_sdk(const O2nAudRenSdk *sdk);
/* Boot, launcher thread, after the code is mapped: starts the render thread
   and the audout output. dump_seconds (game.ini audio_dump, 0: off) has the
   render thread write the first N seconds of the final PCM to the log
   folder's audio.raw and log its peak and RMS every second. false when it
   could not. */
bool o2n_audren_start(uint32_t dump_seconds);
/* The ipc trace's update gate: true while the CPU + manual renderer owns the
   audren:u updates (ipc.c then leaves them alone). */
bool o2n_audren_active(void);
/* One render frame for the IPC trace: generates commands and processes them
   under the update lock, captures the DeviceSink output into dst (six
   channels and their stereo fold, *nout samples). 0 when the renderer is not
   in CPU + manual mode or the capture found nothing. */
uint32_t o2n_audren_render(void *a, uint8_t *sys, int16_t *dst, int *nout);
/* The work buffer the SDK's OpenAudioRenderer needs for a CPU + manual
   parameter (nxnative's dm_audren_work_size): 0 when the parameter's
   revision is outside the service's gate, else the size. */
size_t o2n_audren_work_size(const uint8_t *p, uint32_t revision);