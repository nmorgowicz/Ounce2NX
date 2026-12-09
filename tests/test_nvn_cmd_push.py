"""NVN2 push-constant records: bounds, inline snapshot, record layout.

The recording layer is freestanding C, so it compiles and runs on the host.
nvn.c itself needs deko3d and the console toolchain; this covers the shared
record helper it calls and the record format nvn_dk.c replays.
"""
import ctypes as c
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def _compiler():
    # The repo's Windows toolchain first: a stray gcc on PATH may lack its
    # compiler driver. Elsewhere the system cc.
    if os.name == "nt":
        bundled = ROOT / ".tools" / "w64devkit" / "w64devkit" / "bin" / "gcc.exe"
        if bundled.is_file():
            return str(bundled)
    for name in ("cc", "gcc"):
        found = shutil.which(name)
        if found:
            return found
    return None


CC = _compiler()


class Walk(c.Structure):
    _fields_ = [("records", c.c_uint32), ("pieces", c.c_uint32), ("links", c.c_uint32),
                ("bad", c.c_int), ("bad_at", c.c_uint64)]


REC_FN = c.CFUNCTYPE(None, c.c_void_p, c.c_uint32, c.c_void_p, c.c_uint32)


@unittest.skipUnless(CC, "host C compiler required")
class PushConstantRecordTest(unittest.TestCase):
    OP = 0x5A5A  # the helper carries the op, as OP_PUSH_CONSTANTS does in nvn.c

    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        suffix = ".dll" if os.name == "nt" else ".so"
        lib_path = Path(cls.temp.name) / ("nvn_cmd" + suffix)
        subprocess.run([CC, "-O2", "-shared", "-fPIC", "-I", str(ROOT / "include"),
                        str(ROOT / "src/common/nvn_cmd.c"),
                        str(ROOT / "src/common/util.c"), "-o", str(lib_path)], check=True)
        cls.lib = c.CDLL(str(lib_path))
        cls.lib.o2n_nvn_cmd_init.argtypes = [c.c_void_p, c.c_void_p]
        cls.lib.o2n_nvn_cmd_add_command.argtypes = [c.c_void_p, c.c_void_p, c.c_size_t]
        cls.lib.o2n_nvn_cmd_add_control.argtypes = [c.c_void_p, c.c_void_p, c.c_size_t]
        cls.lib.o2n_nvn_cmd_begin.argtypes = [c.c_void_p]
        cls.lib.o2n_nvn_cmd_end.argtypes = [c.c_void_p]
        cls.lib.o2n_nvn_cmd_end.restype = c.c_uint64
        cls.lib.o2n_nvn_cmd_walk.argtypes = [c.c_uint64, REC_FN, c.c_void_p, c.POINTER(Walk)]
        cls.lib.o2n_nvn_cmd_push.argtypes = [c.c_void_p, c.c_uint32, c.c_uint32,
                                            c.c_uint64, c.c_uint64, c.c_uint64, c.c_void_p]
        cls.lib.o2n_nvn_cmd_push.restype = c.c_int

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        # O2nNvnCmd is 0xA0 bytes; it lives in the game's command buffer.
        self.cmd = c.create_string_buffer(0xA0)
        self.command = c.create_string_buffer(0x4000)
        self.control = c.create_string_buffer(0x4000)
        self.lib.o2n_nvn_cmd_init(self.cmd, None)
        self.lib.o2n_nvn_cmd_add_command(self.cmd, self.command, len(self.command))
        self.lib.o2n_nvn_cmd_add_control(self.cmd, self.control, len(self.control))
        self.lib.o2n_nvn_cmd_begin(self.cmd)

    def tearDown(self):
        self.lib.o2n_nvn_cmd_end(self.cmd)

    def push(self, domain, block, off, size, data):
        return self.lib.o2n_nvn_cmd_push(self.cmd, self.OP, domain, block, off, size, data)

    def finish_records(self):
        handle = self.lib.o2n_nvn_cmd_end(self.cmd)
        self.assertNotEqual(handle, 0)
        # The walk nvn_dk.c's replay_list uses sees the same records.
        seen = []
        def record(_ctx, op, payload, size):
            seen.append((op, c.string_at(payload, size)))
        callback = REC_FN(record)
        walked = Walk()
        self.lib.o2n_nvn_cmd_walk(handle, callback, None, c.byref(walked))
        self.assertEqual(walked.bad, 0, "the record walk rejected the list")
        self.assertEqual(walked.records, len(seen))
        return seen

    def test_graphics_blocks_snapshot_bytes_inline(self):
        payload = bytes((i * 7 + 3) & 0xFF for i in range(0x80))
        source = c.create_string_buffer(payload, len(payload))
        self.assertEqual(self.push(0, 5, 0x80, 0x80, source), 0)
        # The record keeps the bytes at record time, not the caller's pointer.
        source[0] = b"\xFF"
        small = bytes(range(16))
        small_buf = c.create_string_buffer(small, len(small))
        self.assertEqual(self.push(0, 0, 0, 16, small_buf), 0)

        records = self.finish_records()
        self.assertEqual([op for op, _ in records], [self.OP, self.OP])
        domain, block, off, size = c.c_uint32.from_buffer_copy(records[0][1]).value, \
            c.c_uint32.from_buffer_copy(records[0][1], 4).value, \
            c.c_uint32.from_buffer_copy(records[0][1], 8).value, \
            c.c_uint32.from_buffer_copy(records[0][1], 12).value
        self.assertEqual((domain, block, off, size), (0, 5, 0x80, 0x80))
        self.assertEqual(records[0][1][16:16 + size], payload)
        self.assertEqual((c.c_uint32.from_buffer_copy(records[1][1]).value,
                          c.c_uint32.from_buffer_copy(records[1][1], 4).value,
                          c.c_uint32.from_buffer_copy(records[1][1], 8).value,
                          c.c_uint32.from_buffer_copy(records[1][1], 12).value),
                         (0, 0, 0, 16))
        self.assertEqual(records[1][1][16:32], small)

    def test_compute_blocks_and_full_block_edge(self):
        data = c.create_string_buffer(0x100)
        self.assertEqual(self.push(1, 0, 0, 0x100, data), 0)
        self.assertEqual(self.push(1, 1, 0x100, 0, data), 0)
        self.assertEqual(self.push(1, 1, 4, 0xFC, data), 0)
        records = self.finish_records()
        self.assertEqual(len(records), 3)
        self.assertEqual(c.c_uint32.from_buffer_copy(records[0][1]).value, 1)
        self.assertEqual(c.c_uint32.from_buffer_copy(records[0][1], 4).value, 0)
        self.assertEqual(records[0][1][16:16 + 0x100], bytes(0x100))
        self.assertEqual(c.c_uint32.from_buffer_copy(records[1][1], 4).value, 1)
        self.assertEqual(c.c_uint32.from_buffer_copy(records[1][1], 8).value, 0x100)
        self.assertEqual(c.c_uint32.from_buffer_copy(records[1][1], 12).value, 0)
        self.assertEqual(c.c_uint32.from_buffer_copy(records[2][1], 8).value, 4)
        self.assertEqual(c.c_uint32.from_buffer_copy(records[2][1], 12).value, 0xFC)

    def test_invalid_calls_are_dropped_without_records(self):
        data = c.create_string_buffer(16)
        self.assertEqual(self.push(2, 0, 0, 1, data), 1)       # bad domain
        self.assertEqual(self.push(0, 6, 0, 1, data), 2)       # graphics has 6 blocks
        self.assertEqual(self.push(1, 2, 0, 1, data), 2)       # compute has 2 blocks
        self.assertEqual(self.push(0, 0, 0x101, 0, data), 3)   # offset past the block
        self.assertEqual(self.push(0, 5, 0xF0, 0x11, data), 3)  # range past the block
        self.assertEqual(self.push(0, 0, 2, 4, data), 3)       # unaligned offset
        self.assertEqual(self.push(0, 0, 0, 2, data), 3)       # unaligned size
        self.assertEqual(self.push(0, 0, 0, 1, None), 3)       # no source bytes
        self.assertEqual(self.finish_records(), [])

    def test_not_recording_is_dropped(self):
        data = c.create_string_buffer(16)
        self.lib.o2n_nvn_cmd_end(self.cmd)
        self.assertEqual(self.push(0, 0, 0, 4, data), 4)
