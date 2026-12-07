#!/usr/bin/env python3
"""Assembles a profile's cave code into game.ini lines (docs/profile.md).

usage: o2n_cave.py [--check] games/<folder>/asm/<name>.s ...

Each source becomes games/<folder>/patches/<name>.ini (a version's
versions/<version>/asm/<name>.s: versions/<version>/patches/<name>.ini): its
machine code as
`code` lines at the cave offset the source names, plus the lines the source
asks for (the patches that branch into the code, its option set). With
--check, nothing is written: the script fails when a generated file is
missing or differs from what the source gives.

In the source:
  //! base = 0x<offset>   where the code starts in the cave (16-aligned)
  //! <line>              copied to the .ini; {label} becomes cave+0x<offset>
                          of that label in the code
  b main_<hex>            a branch (or bl) to a game module's code becomes
                          b:main+0x<hex>; any module: main, rtld, sdk,
                          subsdk0..subsdk9

The code goes through devkitA64's assembler for ARMv8.0-A (the Switch 1's
Cortex-A57). Everything stays in .text: the cave is read-only, so the code
keeps no variables and its constants sit in literal pools.
"""

import os
import re
import struct
import subprocess
import sys
import tempfile

ARCH = "armv8-a"
WORDS_PER_LINE = 8
CAVE_MAX = 0x4000
MODULE = re.compile(r"^(main|rtld|sdk|subsdk[0-9])_([0-9a-f]+)$")
R_AARCH64_JUMP26 = 282
R_AARCH64_CALL26 = 283


def assembler():
    default = "C:\\devkitPro" if os.name == "nt" else "/opt/devkitpro"
    base = os.environ.get("DEVKITPRO", default)
    for name in ("aarch64-none-elf-as", "aarch64-none-elf-as.exe"):
        path = os.path.join(base, "devkitA64", "bin", name)
        if os.access(path, os.X_OK):
            return path
    return None


class Fail(Exception):
    pass


def elf_parts(obj):
    """The .text bytes, its symbols {name: (value, defined)} and its
    relocations [(offset, type, symbol name, addend)] of a relocatable
    little-endian ELF64 object."""
    if obj[:4] != b"\x7fELF" or obj[4] != 2 or obj[5] != 1:
        raise Fail("the assembler did not give a little-endian ELF64 object")
    shoff, = struct.unpack_from("<Q", obj, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", obj, 0x3A)
    secs = []
    for i in range(shnum):
        name, typ, flags, _addr, off, size, link, info, _align, entsize = struct.unpack_from(
            "<IIQQQQIIQQ", obj, shoff + i * shentsize)
        secs.append(dict(name=name, type=typ, flags=flags, off=off, size=size, link=link,
                         info=info, entsize=entsize))
    shstr = secs[shstrndx]

    def cstr(sec, o):
        b = obj[sec["off"] + o:]
        return b[:b.index(0)].decode()

    for s in secs:
        s["name"] = cstr(shstr, s["name"])
    text_i = next((i for i, s in enumerate(secs) if s["name"] == ".text"), None)
    if text_i is None:
        raise Fail("no .text section")
    SHF_ALLOC = 2
    for i, s in enumerate(secs):
        if i != text_i and s["flags"] & SHF_ALLOC and s["size"]:
            raise Fail("section %s is not empty: the cave holds only .text "
                       "(read-only, no variables)" % s["name"])
    text = obj[secs[text_i]["off"]:secs[text_i]["off"] + secs[text_i]["size"]]
    symtab = next(s for s in secs if s["type"] == 2)
    strtab = secs[symtab["link"]]
    syms = []
    for k in range(symtab["size"] // 24):
        name, info, _other, shndx, value, _size = struct.unpack_from(
            "<IBBHQQ", obj, symtab["off"] + k * 24)
        syms.append((cstr(strtab, name), shndx, value, info & 0xF))
    labels = {n: v for n, shndx, v, typ in syms if n and shndx == text_i and typ != 3}
    relocs = []
    for s in secs:
        if s["type"] == 4 and s["info"] == text_i:  # SHT_RELA for .text
            for k in range(s["size"] // 24):
                off, info, addend = struct.unpack_from("<QQq", obj, s["off"] + k * 24)
                sym = syms[info >> 32]
                relocs.append((off, info & 0xFFFFFFFF, sym[0], sym[1], addend))
        elif s["type"] in (4, 9) and s["info"] != text_i and s["size"]:
            raise Fail("relocations outside .text")
    return text, labels, relocs


def generate(src, asm):
    with open(src) as f:
        source = f.read()
    base = None
    directives = []
    for n, line in enumerate(source.splitlines(), 1):
        t = line.strip()
        if not t.startswith("//!"):
            continue
        body = t[3:].strip()
        m = re.match(r"^base\s*=\s*(0x[0-9a-fA-F]+)$", body)
        if m:
            if base is not None:
                raise Fail("%s:%d: a second base line" % (src, n))
            base = int(m.group(1), 16)
            if base % 16 or base >= CAVE_MAX:
                raise Fail("%s:%d: base must be 16-aligned and inside the cave" % (src, n))
        else:
            directives.append((n, body))
    if base is None:
        raise Fail("%s: no '//! base = 0x<offset>' line" % src)
    with tempfile.TemporaryDirectory() as tmp:
        obj_path = os.path.join(tmp, "cave.o")
        r = subprocess.run([asm, "-march=" + ARCH, "-o", obj_path, src],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise Fail("%s: the assembler refused it:\n%s" % (src, r.stderr.strip()))
        with open(obj_path, "rb") as f:
            obj = f.read()
    text, labels, relocs = elf_parts(obj)
    if not text or len(text) % 4:
        raise Fail("%s: .text is empty or not whole words" % src)
    if base + len(text) > CAVE_MAX:
        raise Fail("%s: the code runs past the cave (0x%x bytes at most)" % (src, CAVE_MAX))
    words = list(struct.unpack("<%dI" % (len(text) // 4), text))
    tokens = ["0x%08x" % w for w in words]
    for off, typ, name, shndx, addend in relocs:
        m = MODULE.match(name)
        if typ not in (R_AARCH64_JUMP26, R_AARCH64_CALL26) or shndx != 0 or not m or addend:
            raise Fail("%s: text+0x%x: only b/bl to <module>_<hex> may leave the code (%s, "
                       "type %d)" % (src, off, name, typ))
        if words[off // 4] & 0x03FFFFFF:
            raise Fail("%s: text+0x%x: a branch with a filled-in offset" % (src, off))
        kind = "b" if typ == R_AARCH64_JUMP26 else "bl"
        tokens[off // 4] = "%s:%s+0x%x" % (kind, m.group(1), int(m.group(2), 16))

    def subst(n, body):
        def label(m):
            if m.group(1) not in labels:
                raise Fail("%s:%d: no label %s in the code" % (src, n, m.group(1)))
            return "cave+0x%x" % (base + labels[m.group(1)])
        return re.sub(r"\{([A-Za-z_.$][A-Za-z0-9_.$]*)\}", label, body)

    rel = os.path.basename(src)
    out = ["# Generated by scripts/o2n_cave.py from asm/%s; edit the source and run" % rel,
           "# the script again. %d words at cave+0x%x..0x%x." % (
               len(words), base, base + len(text))]
    out += [subst(n, b) for n, b in directives]
    for i in range(0, len(tokens), WORDS_PER_LINE):
        out.append("code = cave+0x%x %s" % (base + i * 4, " ".join(tokens[i:i + WORDS_PER_LINE])))
    return "\n".join(out) + "\n"


def target(src):
    d, name = os.path.split(os.path.abspath(src))
    if os.path.basename(d) != "asm" or not name.endswith(".s"):
        raise Fail("%s: a source must be games/<folder>/asm/<name>.s (or "
                   "games/<folder>/versions/<version>/asm/<name>.s)" % src)
    return os.path.join(os.path.dirname(d), "patches", name[:-2] + ".ini")


def main(argv):
    check = "--check" in argv
    srcs = [a for a in argv if a != "--check"]
    if not srcs and check:
        # A shell without glob expansion (cmd.exe): check the checkout's own
        # cave sources, the same set the Makefile passes on Linux.
        import glob as _glob
        srcs = sorted(_glob.glob("games/*/asm/*.s") + _glob.glob("games/*/versions/*/asm/*.s"))
    if not srcs:
        print(__doc__.strip().splitlines()[2], file=sys.stderr)
        return 2
    asm = assembler()
    if asm is None:
        print("o2n_cave: devkitA64's aarch64-none-elf-as not found (set DEVKITPRO)",
              file=sys.stderr)
        return 2
    bad = 0
    for src in srcs:
        try:
            out = target(src)
            text = generate(src, asm)
        except Fail as e:
            print("o2n_cave: %s" % e, file=sys.stderr)
            bad += 1
            continue
        if check:
            try:
                with open(out) as f:
                    same = f.read() == text
            except OSError:
                same = False
            if not same:
                print("o2n_cave: %s is not what %s gives; run scripts/o2n_cave.py %s" % (
                    out, src, src), file=sys.stderr)
                bad += 1
            continue
        os.makedirs(os.path.dirname(out), exist_ok=True)  # a version's first patch file
        with open(out, "w") as f:
            f.write(text)
        print("%s: %d code line(s)" % (out, text.count("\ncode = ")))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
