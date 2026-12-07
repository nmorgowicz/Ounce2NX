import importlib.util
import os
import struct
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("pack_game", os.path.join(ROOT, "scripts",
                                                                        "pack-game.py"))
pack_game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack_game)


def seg(marker, body):
    return bytes([0xFF, marker]) + struct.pack(">H", len(body) + 2) + body


def jpeg(*extra, bits=8, size=256, comps=((1, 0x22), (2, 0x11), (3, 0x11)), frame=0xC0):
    """A JPEG's headers as an icon's would be (the scan's data is not read):
    JFIF, then extra segments, a frame header and the scan."""
    sof = struct.pack(">BHHB", bits, size, size, len(comps)) + b"".join(
        bytes([cid, samp, 0]) for cid, samp in comps)
    return (b"\xff\xd8" + seg(0xE0, b"JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00") +
            b"".join(extra) + seg(0xDB, bytes(65)) + seg(frame, sof) +
            seg(0xDA, bytes(10)) + b"scan-data\xff\xd9")


class IconTest(unittest.TestCase):
    def test_nintendo_style_icon_is_accepted_and_unchanged(self):
        data = jpeg()
        self.assertIsNone(pack_game.icon_problem(data))
        self.assertEqual(pack_game.strip_icon(data), data)

    def test_metadata_is_stripped_and_image_kept(self):
        exif = seg(0xE1, b"Exif\x00\x00" + bytes(40))
        icc = seg(0xE2, b"ICC_PROFILE\x00" + bytes(40))
        com = seg(0xFE, b"made with a phone")
        adobe = seg(0xEE, b"Adobe" + bytes(7))
        data = jpeg(exif, icc, com, adobe)
        self.assertIsNone(pack_game.icon_problem(data))
        self.assertEqual(pack_game.strip_icon(data), jpeg(adobe))

    def test_formats_the_console_may_not_show_are_refused(self):
        cases = {
            "grayscale": jpeg(comps=((1, 0x11),)),
            "12-bit": jpeg(bits=12),
            "sampling": jpeg(comps=((1, 0x22), (2, 0x22), (3, 0x11))),
            "progressive": jpeg(frame=0xC2),
            "512x512": jpeg(size=512),
        }
        for word, data in cases.items():
            why = pack_game.icon_problem(data)
            self.assertIsNotNone(why, word)
            self.assertIn(word, why)


if __name__ == "__main__":
    unittest.main()
