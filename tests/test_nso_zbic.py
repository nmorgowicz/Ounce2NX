import hashlib
import os
import struct
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))

import o2n_profile  # noqa: E402
import o2n_shextract  # noqa: E402
import sdftp  # noqa: E402

SEGS = [b"\x1f\x20\x03\xd5" * 40, b"rodata!" * 30, bytes(range(200))]


def zbic_frame(data):
    """One ZBIC frame of a single raw block (frame size in one byte)."""
    assert len(data) < 256
    return b"ZBIC" + bytes([0x20, len(data)]) + ((len(data) << 3) | 1).to_bytes(3, "little") + data


def zbic_nso(segs=SEGS, name=b"main\0"):
    head = bytearray(0x100)
    head[:4] = b"NSO0"
    struct.pack_into("<I", head, 0xC, 0xBF)
    head[0x40:0x60] = bytes(range(32))
    body, mem = bytearray(), 0
    for i, s in enumerate(segs):
        z = zbic_frame(s)
        struct.pack_into("<III", head, 0x10 + 0x10 * i, 0x100 + len(name) + len(body), mem, len(s))
        struct.pack_into("<I", head, 0x60 + 4 * i, len(z))
        head[0xA0 + 0x20 * i:0xC0 + 0x20 * i] = hashlib.sha256(s).digest()
        body += z
        mem += 0x1000
    return bytes(head) + name + bytes(body)


def have_zstd():
    """o2n_zbic hands the transcoded frames to a stock zstd decoder."""
    for mod in ("backports.zstd", "compression.zstd", "zstandard"):
        try:
            __import__(mod)
            return True
        except ImportError:
            pass
    return False


@unittest.skipUnless(have_zstd(), "no zstd decoder (Python 3.14, backports.zstd or zstandard)")
class ZbicNsoTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.path = os.path.join(self.dir, "main")
        with open(self.path, "wb") as f:
            f.write(zbic_nso())

    def tearDown(self):
        for n in os.listdir(self.dir):
            os.remove(os.path.join(self.dir, n))
        os.rmdir(self.dir)

    def test_plain_keeps_segments_hashes_and_id(self):
        self.assertTrue(o2n_profile.nso_is_zbic(self.path))
        d = o2n_profile.nso_plain(self.path)
        self.assertEqual(struct.unpack_from("<I", d, 0xC)[0], 0x38)  # stored, hashes on
        self.assertEqual(d[0x40:0x60], bytes(range(32)))
        self.assertEqual(d[0x100:0x105], b"main\0")
        for i, s in enumerate(SEGS):
            foff, _, size = struct.unpack_from("<III", d, 0x10 + 0x10 * i)
            self.assertEqual(struct.unpack_from("<I", d, 0x60 + 4 * i)[0], size)
            self.assertEqual(d[foff:foff + size], s)
        plain = os.path.join(self.dir, "plain")
        with open(plain, "wb") as f:
            f.write(d)
        self.assertFalse(o2n_profile.nso_is_zbic(plain))
        self.assertEqual(o2n_shextract.nso_image(plain), o2n_shextract.nso_image(self.path))

    def test_damaged_segment_is_refused(self):
        bad = bytearray(zbic_nso())
        bad[0xA0] ^= 1
        with open(self.path, "wb") as f:
            f.write(bad)
        with self.assertRaisesRegex(ValueError, "does not match"):
            o2n_profile.nso_plain(self.path)
        with self.assertRaisesRegex(ValueError, "does not match"):
            o2n_shextract.nso_image(self.path)

    def test_push_sends_zbic_modules_uncompressed(self):
        with open(os.path.join(self.dir, "main.npdm"), "wb") as f:
            f.write(b"META")
        sent = {}

        class Card:
            def put(self, local, path, full=False):
                with open(local, "rb") as f:
                    sent[path.rsplit("/", 1)[1]] = f.read()

        sdftp.push_exefs(Card(), self.dir, "game", 131072)
        self.assertEqual(sent["main.npdm"], b"META")
        self.assertEqual(sent["main"], o2n_profile.nso_plain(self.path))


if __name__ == "__main__":
    unittest.main()
