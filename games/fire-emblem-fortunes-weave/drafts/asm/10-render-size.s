// Fire Emblem: Fortune's Weave: the scene's render size (draft).
// Source of drafts/patches/10-render-size.ini: run scripts/o2n_cave.py on
// this file after a change. Not in the active profile yet.
//
// The renderer's render-size fields are at +0x3400 (width) and +0x3404
// (height); its picture/frame-size fields are +0x33f8/+0x33fc. At startup
// the scene targets are made from +0x3400/+0x3404 by main+0x64abec (format
// 4, RGBA8: the log's 1280x720 format 0x25) and main+0x64acc0 (format 0x14,
// RG11B10F: the log's format 0x3f). Their size comes from the DLSS preset
// size cached at +0x3408..+0x3414 by the display handler: main+0x64a660
// copies those pairs into +0x33f8..+0x3404 when they differ
// (main+0x64a7c8..0x64a7e8), and the same flag (w21) has it make the scene
// targets from them (main+0x64abb4, main+0x64abec, main+0x64acc0).
// This code replaces that copy: the scene size is the runtime's render size
// (its picture, with no upscaler), from the two data words before the code
// that the runtime fills at boot, whatever size the preset had.
//
// At main+0x64a7d4 the renderer is still in x19, x0 (used at
// main+0x64a7ec) is already loaded, and w9, w10 and the flags are dead at
// the branch target. The block runs once, from the renderer's
// initialization (main+0x180fe60 -> main+0x64a660), only when the preset's
// size differs from the fields (w21 != 0), which it does at boot (the
// fields start at 3840x2160).
//
// Fixed size, not the live one: main+0x64a660's only caller found is the
// renderer's initialization, so the scene targets are made once, and
// nothing reads a size per frame; the runtime's live word cannot move them.
// The data words are a size (handheld.w/h), not live.lo/live.hi, so dynamic
// resolution stays off and the runtime's controller does not scale a stale
// picture.

//! base = 0x90
//! size_step = 32x18
//! patch = main+0x64a7d4 0xb933fa68 b:cave+0x90 render size: the scene's targets take the render size
//! scene_size = cave+0x80 0x0 0x0 handheld.w render size: scene width (the picture, no upscaler)
//! scene_size = cave+0x84 0x0 0x0 handheld.h render size: scene height

    .text
    .p2align 4
render:
    ldr     x9, render - 0x10       // the two size words at cave+0x80: width in the
                                    // low 32 bits, height in the high (a literal, not a pointer)
    str     w9, [x19, #0x33f8]      // +13304: picture width
    str     w9, [x19, #0x3400]      // +13312: render width
    lsr     x10, x9, #32
    str     w10, [x19, #0x33fc]     // +13308: picture height
    str     w10, [x19, #0x3404]     // +13316: render height
    b       main_64a7ec
