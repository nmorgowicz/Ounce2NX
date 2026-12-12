#pragma once

/*
 * Replacing exported functions of the game's modules (the SDK's graphics API).
 *
 * A hook is found by its symbol name in the module's dynamic symbol table, so
 * the runtime holds no per-game addresses. Its first instruction becomes a
 * branch to a veneer in the patch area:
 *
 *   movz w17, #index      which hook (for handlers shared by several hooks)
 *   ldr  x16, target
 *   br   x16
 *   udf
 *   .quad target          8-byte aligned
 *
 * Only the first instruction is replaced, because some SDK functions are a
 * single instruction (a tail call). x16 and x17 are free at a function entry
 * (AAPCS64 intra-procedure-call registers). A hook that must call the
 * function it replaced gets a trampoline instead (o2n_hook_install_tramp),
 * which runs the displaced instruction and branches back into the function.
 *
 * Patches are written after the CPU rewrite and before the code is mapped.
 * The game's own rtld resolves imports to the patched entries, and calls
 * inside the module reach them too.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/nso.h"
#include "o2n/rewrite.h"

#define O2N_HOOK_VENEER_WORDS 6

typedef struct {
    const char *name; /* mangled symbol name */
    uint64_t target;  /* absolute address the veneer jumps to */
} O2nHookDef;

/* An SDK function or object a set of hooks calls: its runtime address goes
   to the field at off of the set's address struct. */
typedef struct {
    const char *name;
    uint16_t off;  /* offset of its field in the set's struct */
    bool object;   /* a data symbol */
    bool optional; /* the set works without it */
} O2nHookSym;

/* Patch area words to reserve for n hooks (veneers plus alignment). */
uint64_t o2n_hook_reserve_words(uint32_t n);

/* Module offset of the defined function `name` in a loaded module image (text,
 * ro and data at their memory offsets), or 0 when the module does not define
 * it. */
uint64_t o2n_hook_find(const uint8_t *img, uint64_t img_size, const O2nNsoHeader *h,
                       const char *name);
/* The same for a defined data object (a vtable, for instance). */
uint64_t o2n_hook_find_object(const uint8_t *img, uint64_t img_size, const O2nNsoHeader *h,
                              const char *name);

/* For a defined setter of the form `adrp xN, page; strb w0, [xN, #off]` (it
 * stores its bool argument in a global): the module offset of that global,
 * or 0 when the module does not define `name`, the code has another form or
 * the global lies outside mem_size (image + BSS). */
uint64_t o2n_hook_setter_global(const uint8_t *img, uint64_t img_size, uint64_t mem_size,
                                const O2nNsoHeader *h, const char *name);

/* Encodes the veneer for hook `index` at veneer_addr (8-byte aligned) and the
 * branch that replaces the instruction at entry_addr. Returns false when the
 * branch is out of range or an argument is invalid. */
bool o2n_hook_encode(uint64_t entry_addr, uint64_t veneer_addr, uint32_t index, uint64_t target,
                     uint32_t veneer[O2N_HOOK_VENEER_WORDS], uint32_t *entry_insn);

/* Installs one hook at text offset off of a module (a function the module
 * does not export, named by a private profile): veneer from t's patch area,
 * hook index `index`. Returns false with err set when off is not in text,
 * the patch area is full or the veneer is out of branch range. */
bool o2n_hook_install_at(uint8_t *img, uint64_t text_size, uint64_t img_addr, O2nRewriteTarget *t,
                         uint64_t off, uint32_t index, uint64_t target, char *err, size_t errsz);

/* Trampolines: a hook that replaces a function's entry and also calls the
 * function gets one. It holds the instruction(s) the entry branch displaced
 * and a branch back into the function, so the hook can call it as its
 * original:
 *
 *   <the displaced instruction(s)>
 *   b    <entry + 4 * n>
 *   udf                  (pads the words to 8 bytes)
 *
 * Nothing else is needed: the trampoline is entered from the hook's call,
 * with the stack pointer at the hook's frame, and the displaced instruction
 * (a stp, a sub sp or a pacibsp) is position independent. A displaced
 * instruction that uses the pc cannot move (o2n_probe_unmovable). */
#define O2N_TRAMP_MAX_INSNS 2
/* Words one trampoline takes at most: the instructions, the branch back and
   the padding. */
#define O2N_TRAMP_WORDS (O2N_TRAMP_MAX_INSNS + 2)

/* Patch area words to reserve for n trampolines (the hooks' veneers come on
   top of these, o2n_hook_reserve_words). */
uint64_t o2n_hook_tramp_reserve_words(uint32_t n);

/* Installs hook `index` at the function entry at text offset off, as
 * o2n_hook_install_at does, and makes the trampoline for the first insns
 * instructions there (1 to O2N_TRAMP_MAX_INSNS); *tramp_addr is where the
 * hook calls it as its original. name is the hooked symbol, for errors.
 * Returns false with err set when off is not in text, an instruction cannot
 * move, the patch area is full or a branch is out of range; nothing is
 * written then. */
bool o2n_hook_install_tramp(uint8_t *img, uint64_t text_size, uint64_t img_addr,
                            O2nRewriteTarget *t, const char *name, uint64_t off, uint32_t index,
                            uint64_t target, uint32_t insns, uint64_t *tramp_addr, char *err,
                            size_t errsz);

/* Probes (game.ini probe, o2n/gamelog.h): the instruction at a text offset
 * moves into a veneer that calls target with w17 = index and every register
 * kept, runs the instruction and branches back after it:
 *
 *   stp  x16, x17, [sp, #-32]!
 *   str  x30, [sp, #16]
 *   movz w17, #index
 *   ldr  x16, target
 *   blr  x16              target keeps all registers and the flags
 *   ldr  x30, [sp, #16]
 *   ldp  x16, x17, [sp], #32
 *   <the instruction>
 *   b    <its address + 4>
 *   udf
 *   .quad target          8-byte aligned
 *
 * The stack below the game's sp is free (AAPCS64 has no red zone). */
#define O2N_PROBE_VENEER_WORDS 12

/* Patch area words to reserve for n probes. */
uint64_t o2n_probe_reserve_words(uint32_t n);
/* Why insn cannot run from a probe veneer (it uses the pc, branches, is a
   svc or an exclusive access), or NULL when it can. */
const char *o2n_probe_unmovable(uint32_t insn);
/* Encodes the veneer for probe `index` at veneer_addr (8-byte aligned) for
   the instruction insn at at_addr, and the branch that replaces it. False
   when a branch is out of range, insn cannot move or an argument is invalid. */
bool o2n_probe_encode(uint64_t at_addr, uint32_t insn, uint64_t veneer_addr, uint32_t index,
                      uint64_t target, uint32_t veneer[O2N_PROBE_VENEER_WORDS],
                      uint32_t *at_insn);
/* Installs probe `index` at text offset off, as o2n_hook_install_at does a
   hook. err also says when the instruction there cannot move. */
bool o2n_hook_install_probe_at(uint8_t *img, uint64_t text_size, uint64_t img_addr,
                               O2nRewriteTarget *t, uint64_t off, uint32_t index,
                               uint64_t target, char *err, size_t errsz);

/* Installs every hook in defs that this module defines and that is not yet
 * installed (installed[i] is set for each one). img is the writable image,
 * img_addr its runtime address; veneers are taken from t's patch area.
 * Returns the number installed, or -1 with err set. */
int o2n_hook_install(uint8_t *img, uint64_t img_size, const O2nNsoHeader *h, uint64_t img_addr,
                     O2nRewriteTarget *t, const O2nHookDef *defs, uint32_t n, bool *installed,
                     char *err, size_t errsz);
