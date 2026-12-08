"""Execute generated CASP stubs over register aliases and SP using Unicorn.

The separate qemu AArch64 test checks native exclusive-pair execution and contention.
"""
import ctypes as c
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

try:
    import unicorn as u
    import unicorn.arm64_const as arm
except ImportError:
    u = None

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(u is not None and shutil.which('cc'), 'Unicorn and a host C compiler required')
class CaspRegisters(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        library = Path(cls.temp.name) / 'rewrite.so'
        subprocess.run(['cc', '-O2', '-shared', '-fPIC', '-I', str(ROOT / 'include'),
                        str(ROOT / 'src/runtime/rewrite.c'), str(ROOT / 'src/common/util.c'),
                        '-o', str(library)], check=True)
        cls.lib = c.CDLL(str(library))
        cls.lib.o2n_rewrite_emit.argtypes = [c.c_uint32, c.c_uint64, c.c_uint64, c.c_void_p,
                                           c.POINTER(c.c_uint32), c.c_size_t, c.POINTER(c.c_size_t)]
        cls.lib.o2n_rewrite_emit.restype = c.c_long
        cls.regs = [getattr(arm, 'UC_ARM64_REG_X%d' % i) for i in range(31)]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_aliases_zero_register_sp_and_flags(self):
        vm = u.Uc(u.UC_ARCH_ARM64, u.UC_MODE_ARM)
        code, stack, memory = 0x100000, 0x200000, 0x300000
        vm.mem_map(code, 0x1000)
        vm.mem_map(stack, 0x10000)
        vm.mem_map(memory, 0x1000)
        count = 0
        for wide in (False, True):
            mask = (1 << (64 if wide else 32)) - 1
            for order in range(4):
                for rs in range(0, 32, 2):
                    for rt in range(0, 32, 2):
                        for rn in sorted({rs, rs + 1, rt, rt + 1, 9, 10, 11, 12, 31}):
                            insn = 0x08207c00 | (wide << 30) | ((order & 1) << 22) | ((order >> 1) << 15) | (rs << 16) | (rn << 5) | rt
                            output = (c.c_uint32 * 64)()
                            used = c.c_size_t()
                            entry = self.lib.o2n_rewrite_emit(insn, code, code + 0x100, None, output, 64, c.byref(used))
                            self.assertGreaterEqual(entry, 0)
                            self.assertLessEqual(used.value, 32)
                            vm.mem_write(code + 0x100, bytes(output)[:used.value * 4])
                            vm.ctl_remove_cache(code, code + 0x1000)
                            original = [(0x8123456789abcdef ^ (i * 0x123456789a)) & ((1 << 64) - 1) for i in range(31)]
                            sp = stack + 0x8000
                            address = sp if rn == 31 else memory
                            if rn != 31:
                                original[rn] = address
                            def reg(i):
                                return original[i] if i < 31 else 0
                            expected = (reg(rs) & mask, reg(rs + 1) & mask)
                            desired = (reg(rt) & mask, reg(rt + 1) & mask)
                            old = list(expected)
                            mode = count % 3
                            if mode:
                                old[mode - 1] ^= 1
                            fmt = '<QQ' if wide else '<II'
                            vm.mem_write(address, struct.pack(fmt, *old))
                            for r, value in zip(self.regs, original):
                                vm.reg_write(r, value)
                            vm.reg_write(arm.UC_ARM64_REG_SP, sp)
                            flags = (count & 15) << 28
                            vm.reg_write(arm.UC_ARM64_REG_NZCV, flags)
                            try:
                                vm.emu_start(code + 0x100 + entry * 4, code + 4, count=128)
                            except u.UcError as error:
                                self.fail('emulation %r at pc=%x: %s' % ((wide, order, rs, rt, rn, mode), vm.reg_read(arm.UC_ARM64_REG_PC), error))
                            self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_PC), code + 4)
                            wanted = original[:]
                            wanted[rs] = old[0]
                            if rs + 1 < 31:
                                wanted[rs + 1] = old[1]
                            got = [vm.reg_read(r) for r in self.regs]
                            self.assertEqual(got, wanted, (wide, order, rs, rt, rn, mode))
                            self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_SP), sp)
                            self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_NZCV), flags)
                            after = struct.unpack(fmt, vm.mem_read(address, struct.calcsize(fmt)))
                            self.assertEqual(after, desired if mode == 0 else tuple(old))
                            count += 1
        print('CASP register alias execution cases:', count)

    def test_emitter_reports_insufficient_capacity(self):
        output = (c.c_uint32 * 3)(0x12345678, 0x87654321, 0xdeadbeef)
        used = c.c_size_t()
        result = self.lib.o2n_rewrite_emit(0x48207c82, 0x100000, 0x100100, None, output, 2, c.byref(used))
        self.assertEqual(result, -1)
        self.assertGreater(used.value, 2)
        self.assertEqual(output[2], 0xdeadbeef)


if __name__ == '__main__':
    unittest.main()
