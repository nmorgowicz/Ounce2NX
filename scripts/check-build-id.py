"""check-build-id.py <o2n-game.elf> <o2n-game.nso>

The runtime logs its build ID (src/runtime/boot.c, own_build_id): it searches
back from __relro_start, at most 0x1000 bytes, in steps of 4, for the GNU
build-id note. This checks the linked runtime has the note where that search
looks, and that the note's first 8 bytes are the start of the NSO's module ID
(what scripts/runtime-build-id.sh lists)."""
import os
import subprocess
import sys

NOTE_HEAD = bytes([4, 0, 0, 0, 20, 0, 0, 0, 3, 0, 0, 0]) + b"GNU\0"


def tool(name):
    base = os.environ.get("DEVKITPRO") or "/opt/devkitpro"
    return os.path.join(base, "devkitA64", "bin", "aarch64-none-elf-" + name)


def fail(text):
    sys.exit("check-build-id: " + text)


def main():
    elf, nso = sys.argv[1], sys.argv[2]

    relro = None
    nm = subprocess.run([tool("nm"), elf], capture_output=True, text=True, check=True)
    for line in nm.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == "__relro_start":
            relro = int(parts[0], 16)
    if relro is None:
        fail("no __relro_start in %s" % elf)

    # The note section's address and file offset (readelf -S -W columns:
    # [Nr] Name Type Address Off Size ...).
    addr = off = None
    sections = subprocess.run([tool("readelf"), "-S", "-W", elf], capture_output=True,
                              text=True, check=True)
    for line in sections.stdout.splitlines():
        if ".note.gnu.build-id" in line:
            cols = line.split("]", 1)[1].split()
            addr, off = int(cols[2], 16), int(cols[3], 16)
    if addr is None:
        fail("no .note.gnu.build-id section in %s" % elf)

    lowest = relro - 0x1000 - 36
    highest = relro - 36
    if addr % 4 or not lowest <= addr <= highest:
        fail("the note is at 0x%x, __relro_start at 0x%x: outside the runtime's search"
             % (addr, relro))

    with open(elf, "rb") as f:
        f.seek(off)
        note = f.read(36)
    if note[:16] != NOTE_HEAD:
        fail("the note does not start with a 20-byte GNU build ID")
    with open(nso, "rb") as f:
        header = f.read(0x48)
    if note[16:24] != header[0x40:0x48]:
        fail("the note's ID %s is not the NSO's module ID %s"
             % (note[16:24].hex(), header[0x40:0x48].hex()))
    print("check-build-id: runtime build %s found where the log reads it" % note[16:24].hex())


if __name__ == "__main__":
    main()
