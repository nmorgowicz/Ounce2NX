"""Generic PAC vectors and instruction transport, without game code."""
import ctypes as c
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

try:
    import unicorn as u
    import unicorn.arm64_const as arm
except ImportError:
    u = None
ROOT = Path(__file__).resolve().parents[1]


class Options(c.Structure):
    _fields_ = [('scale_ticks', c.c_bool), ('gate_entry', c.c_uint64), ('pacga_entry', c.c_uint64)]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class GenericPac(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        library = Path(cls.temp.name) / 'pacga.so'
        subprocess.run(['cc', '-O2', '-shared', '-fPIC', '-I', str(ROOT / 'include'),
                        str(ROOT / 'src/runtime/rewrite.c'), str(ROOT / 'src/runtime/pacga.c'),
                        str(ROOT / 'src/common/util.c'), '-o', str(library)], check=True)
        cls.lib = c.CDLL(str(library))
        cls.lib.o2n_pacga_with_key.argtypes = [c.c_uint64] * 4
        cls.lib.o2n_pacga_with_key.restype = c.c_uint64
        cls.lib.o2n_pacga_set_key.argtypes = [c.c_uint64] * 2
        cls.lib.o2n_pacga.argtypes = [c.c_uint64] * 2
        cls.lib.o2n_pacga.restype = c.c_uint64
        cls.lib.o2n_rewrite_emit.argtypes = [c.c_uint32, c.c_uint64, c.c_uint64, c.c_void_p,
                                           c.POINTER(c.c_uint32), c.c_size_t, c.POINTER(c.c_size_t)]
        cls.lib.o2n_rewrite_emit.restype = c.c_long
        cls.lib.o2n_rewrite_classify.argtypes = [c.c_uint32, c.c_void_p]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_known_siphash_16_byte_vector(self):
        # SipHash's published vector for message bytes 00..0f with key bytes 00..0f.
        lo, hi = 0x0706050403020100, 0x0f0e0d0c0b0a0908
        result = self.lib.o2n_pacga_with_key(lo, hi, lo, hi)
        self.assertEqual(result, 0x3f2acc7f00000000)

    def test_context_integrity_and_key_consistency(self):
        self.lib.o2n_pacga_set_key(1234, 5678)
        result = self.lib.o2n_pacga(0x123456789, 0x987654321)
        self.assertEqual(result, self.lib.o2n_pacga(0x123456789, 0x987654321))
        self.assertEqual(result & 0xffffffff, 0)
        self.assertNotEqual(result, self.lib.o2n_pacga(0x123456788, 0x987654321))
        self.assertNotEqual(result, self.lib.o2n_pacga(0x123456789, 0x987654320))
        self.lib.o2n_pacga_set_key(1235, 5678)
        self.assertNotEqual(result, self.lib.o2n_pacga(0x123456789, 0x987654321))

    def test_missing_helper_is_rejected(self):
        self.assertEqual(self.lib.o2n_rewrite_classify(0x9ac13000, None), -2)
        opt = Options(False, 0, 0)
        self.assertEqual(self.lib.o2n_rewrite_classify(0x9ac13000, c.byref(opt)), -2)

    @unittest.skipIf(u is None, 'Unicorn required')
    def test_every_source_modifier_destination_and_stub_alignment(self):
        vm = u.Uc(u.UC_ARCH_ARM64, u.UC_MODE_ARM)
        base, stack, helper = 0x100000, 0x200000, 0x300000
        vm.mem_map(base, 0x1000)
        vm.mem_map(stack, 0x10000)
        vm.mem_map(helper, 0x1000)
        vm.mem_write(helper, bytes.fromhex('c0035fd6'))  # ret, replaced by the hook
        regs = [getattr(arm, 'UC_ARM64_REG_X%d' % i) for i in range(31)]
        observed = []
        def value(data, modifier):
            return ((data * 0x123456789 ^ modifier * 0x987654321) & 0xffffffff00000000)
        def helper_call(engine, address, size, user_data):
            if address != helper:
                return
            data, modifier = engine.reg_read(regs[0]), engine.reg_read(regs[1])
            observed.append((data, modifier))
            ret = engine.reg_read(regs[30])
            # Exercise the full AAPCS volatile set. PACGA's helper must not touch SIMD.
            for reg in regs[:19] + [regs[30]]:
                engine.reg_write(reg, 0xbadcafedeadbeef)
            engine.reg_write(arm.UC_ARM64_REG_NZCV, 0xf0000000)
            engine.reg_write(regs[0], value(data, modifier))
            engine.reg_write(arm.UC_ARM64_REG_PC, ret)
        vm.hook_add(u.UC_HOOK_CODE, helper_call, begin=helper, end=helper)
        opt = Options(False, 0, helper)
        count = 0
        for source in range(32):
            for modifier in range(32):
                for dest in range(32):
                    insn = 0x9ac03000 | (source << 5) | (modifier << 16) | dest
                    code = base + 0x100 + (count % 2) * 4
                    words = (c.c_uint32 * 64)()
                    used = c.c_size_t()
                    entry = self.lib.o2n_rewrite_emit(insn, base, code, c.byref(opt), words, 64, c.byref(used))
                    self.assertGreaterEqual(entry, 0)
                    self.assertLessEqual(used.value, 44)
                    vm.mem_write(code, bytes(words)[:used.value * 4])
                    vm.ctl_remove_cache(base, base + 0x1000)
                    original = [0x123456789abcdef0 ^ (i * 0x1020304050607) for i in range(31)]
                    sp = stack + 0x8000
                    for r, v in zip(regs, original):
                        vm.reg_write(r, v)
                    vm.reg_write(arm.UC_ARM64_REG_SP, sp)
                    flags = (count & 15) << 28
                    vm.reg_write(arm.UC_ARM64_REG_NZCV, flags)
                    observed.clear()
                    vm.emu_start(code + entry * 4, base + 4, count=128)
                    self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_PC), base + 4)
                    args = (original[source] if source < 31 else 0,
                            original[modifier] if modifier < 31 else sp)
                    self.assertEqual(observed, [args])
                    wanted = original[:]
                    if dest < 31:
                        wanted[dest] = value(*args)
                    self.assertEqual([vm.reg_read(r) for r in regs], wanted, (source, modifier, dest))
                    self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_SP), sp)
                    self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_NZCV), flags)
                    count += 1
        print('PACGA register/stack/flag execution cases:', count)


if __name__ == '__main__':
    unittest.main()
