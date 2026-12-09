"""The shader pack's bank 24 (NVN2 push constants) and the physical uniform
buffer slots (tools/host/o2n_shpack.py, include/o2n/nvn_pack.h)."""
import importlib.util
import os
import struct
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("o2n_shpack", os.path.join(ROOT, "tools", "host",
                                                                        "o2n_shpack.py"))
o2n_shpack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(o2n_shpack)


def dksh():
    """A one-program module entry_dksh/scratch_of can read (the code is not
    run)."""
    return struct.pack("<6I", o2n_shpack.DKSH_MAGIC, 24, 0, 4, 24, 1) + b"\0" * 24


def pair(meta):
    body, _skipped, _dropped = o2n_shpack.entry(meta, dksh())
    st, ncb, ntx, nimg, nsb, _flags, nc2 = struct.unpack_from("<7B", body)
    assert (st, ntx, nimg, nsb, nc2) == (o2n_shpack.DK_STAGE[meta["stage"]], 0, 0, 0, 0)
    return [tuple(body[8 + 2 * i:10 + 2 * i]) for i in range(ncb)]


class PushBankTest(unittest.TestCase):
    def test_exactly_bank_24_is_bindable_past_the_game_slots(self):
        pairs = [(1, 0), (2, 18), (3, 24), (4, 19), (5, 23), (6, 25), (7, 255)]
        lst = [{"binding": b, "slot": s} for b, s in pairs]
        ok, dropped = o2n_shpack.buffers(lst)
        self.assertEqual(ok, [(1, 0), (2, 18), (3, 24)])
        self.assertEqual(dropped, 4)

    def test_push_bank_keeps_its_reflected_binding(self):
        self.assertEqual(pair({"stage": "cs", "cbufs": [{"binding": 2, "slot": 24}]}),
                         [(2, 24)])
        self.assertEqual(pair({"stage": "ps", "cbufs": [{"binding": 12, "slot": 24},
                                                        {"binding": 1, "slot": 12}]}),
                         [(12, 24), (1, 12)])

    def test_push_bank_keys_need_a_physical_slot(self):
        body, _skipped, dropped = o2n_shpack.entry(
            {"stage": "cs", "cbufs": [{"binding": o2n_shpack.UBO_BINDINGS, "slot": 24}]},
            dksh())
        self.assertEqual(struct.unpack_from("<B", body, 1)[0], 0)
        self.assertEqual(dropped, 1)

    def test_six_graphics_blocks_do_not_multiply_the_binding(self):
        # One pair binds the whole 0x600-byte graphics region; the record's
        # block selects a 0x100 window of it.
        body, _s, _d = o2n_shpack.entry(
            {"stage": "vs", "cbufs": [{"binding": 1, "slot": 24}]}, dksh())
        self.assertEqual(struct.unpack_from("<B", body, 1)[0], 1)

    def test_physical_uniform_buffer_slots(self):
        # Binding 0 is the support block; bank 24 takes one of the other 15.
        full = [{"binding": b, "slot": 3} for b in range(1, 15)]
        full.append({"binding": 15, "slot": 24})
        ok, dropped = o2n_shpack.buffers(full)
        self.assertEqual(len(ok), o2n_shpack.UBO_BINDINGS - 1)
        self.assertEqual(ok[-1], (15, 24))
        self.assertEqual(dropped, 0)

        over = full + [
            {"binding": o2n_shpack.UBO_BINDINGS, "slot": 4},
            {"binding": 0, "slot": 5},
            {"binding": 15, "slot": 6},  # the same physical slot twice
        ]
        ok, dropped = o2n_shpack.buffers(over)
        self.assertEqual(ok, [(b, 3) for b in range(1, 15)] + [(15, 24)])
        self.assertEqual(dropped, 3)

    def test_written_pack_keeps_the_push_pair(self):
        blob, _s, _d = o2n_shpack.entry(
            {"stage": "cs", "cbufs": [{"binding": 3, "slot": 24}]}, dksh())
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "shaders.pack")
            o2n_shpack.write_part(path, ["0123456789abcdef"], [blob])
            entries, _words = o2n_shpack.read_pack(path)
        raw = entries["0123456789abcdef"]
        ncb = struct.unpack_from("<B", raw, 1)[0]
        self.assertEqual(ncb, 1)
        self.assertEqual(tuple(raw[8:10]), (3, 24))


if __name__ == "__main__":
    unittest.main()
