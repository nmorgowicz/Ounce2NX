// Fire Emblem: Fortune's Weave: the scene's render size (draft).
// Source of drafts/patches/10-render-size.ini: run scripts/o2n_cave.py on
// this file after a change. Not in the active profile yet.
//
// The renderer's render-size fields are at +0x3400 (width) and +0x3404
// (height); its picture/frame-size fields are +0x33f8/+0x33fc. At startup
// the scene targets are made from +0x3400/+0x3404 by main+0x64abec (format
// 4, RGBA8: the log's 1280x720 format 0x25) and main+0x64acc0 (format 0x14,
// RG11B10F: the log's format 0x3f). Their size comes from the DLSS preset
// size cached at +0x3408..+0x3414 by the display handler (main+0x1818534):
// main+0x64a660 compares those pairs with +0x33f8..+0x3404 (w21 != 0 when
// any differs), copies them over (main+0x64a7c8..0x64a7e8), and the same
// flag (w21) has it release the DLSS network (the object at +0x3440, the
// virtual call at main+0x64a7ec) and make it and the scene targets again
// (main+0x64abb4, main+0x64abec, main+0x64acc0).
//
// This code replaces that copy: the scene size is the runtime's render size
// (its picture, with no upscaler), from the two data words before the code
// that the runtime fills at boot, whatever size the preset had.
//
// The handler is not a one-off: main+0x1813ff0 caches the preset's sizes
// again and calls main+0x64a660 each time it runs. Its compare
// (main+0x64a684..0x64a6c0) sets w21 when the fields differ from the cached
// preset pairs; the game's copy then made them equal, so the next call
// found nothing to do. With the render size in the fields instead, they
// never equal the preset, and every call released and made the DLSS network
// and the scene targets again: in the first log of the render-size runs, 93
// networks in 88 frames, 6 times the GPU memory blocks of a run without the
// patch, and the GPU driver refusing new blocks at about 4 GiB of them.
//
// So the compare is patched too: `same` replaces its `cset w21, ne`
// (main+0x64a6c0) and sets w21 when the fields differ from the render size
// instead. The first call (fields at 3840x2160 from init) rebuilds and
// `render` stores the size; later calls find it there and take the game's
// own nothing-changed path (main+0x64a748 to 0x64a8e8), which still
// handles a preset index change (w20 != w26) and a format change as the
// game does. At main+0x64a6c0 x19 is the renderer (main+0x64a690), w8..w13
// and the flags are dead (the next instruction compares, and every path
// to main+0x64a740 sets w8, w9, w27 and w28).
//
// At main+0x64a7d4 the renderer is still in x19, x0 (used at
// main+0x64a7ec) is already loaded, and w9, w10 and the flags are dead at
// the branch target.

//! base = 0x90
//! size_step = 32x18
//! patch = main+0x64a7d4 0xb933fa68 b:{render} render size: the scene's targets take the render size
//! patch = main+0x64a6c0 0x1a9f07f5 b:{same} render size: rebuild only when the fields differ from it
//! scene_size = cave+0x80 0x0 0x0 handheld.w render size: scene width (the picture, no upscaler)
//! scene_size = cave+0x84 0x0 0x0 handheld.h render size: scene height

    .text
    .p2align 4
render:
    ldr     x9, size                // width in the low 32 bits, height in the high
    str     w9, [x19, #0x33f8]      // +13304: picture width
    str     w9, [x19, #0x3400]      // +13312: render width
    lsr     x10, x9, #32
    str     w10, [x19, #0x33fc]     // +13308: picture height
    str     w10, [x19, #0x3404]     // +13316: render height
    b       main_64a7ec
same:
    ldr     x9, size
    ldr     x10, [x19, #0x33f8]     // picture width and height
    ldr     x11, [x19, #0x3400]     // render width and height
    cmp     x10, x9
    ccmp    x11, x9, #0, eq
    cset    w21, ne
    b       main_64a6c4
    .set    size, render - 0x10     // the two size words at cave+0x80 (a literal, not a pointer)
