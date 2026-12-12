import concurrent.futures as cf
import contextlib
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "tools" / "shaders"
sys.path[:0] = [str(SHADERS), str(ROOT / "tools" / "engine")]
import o2n_engine as engine
import o2n_shbuild as build
import o2n_shextract as extract


def control(code_len):
    ctl = bytearray(0xC0)
    ctl[:4] = extract.CTL_MAGIC
    ctl[4] = extract.NVN2_VERSION
    struct.pack_into("<4I", ctl, 0x38, 8, 0, 8, code_len)
    return ctl


def archive_entry(value, variant=0):
    # The varying control word is omitted from the key, but kept in the part.
    code = struct.pack("<2I", 1 << 10, value)
    ctl = control(len(code))
    ctl[0x30] = variant
    data = bytearray(4 + 0x140) + ctl + code
    data[:4] = b"_S2G"
    data[4:8] = extract.GLSLC_MAGIC
    for off, number in ((0x30, 0xC9), (0x5C, len(data) - 4), (0x64, 1)):
        struct.pack_into("<I", data, 4 + off, number)
    struct.pack_into("<3I", data, 4 + 0xA8, len(ctl) + len(code), 0x140, 0)
    struct.pack_into("<4I", data, 4 + 0xD8, 0, len(ctl), len(code), len(ctl))
    header = bytearray(0x30)
    struct.pack_into("<8sQQ", header, 0, extract.IDRK, len(header) + len(data), len(data))
    return header + data


class ShaderPerformance(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        for sub in ("glsl", "dksh", "comp", "parts"):
            (self.work / sub).mkdir()
        self.opts = SimpleNamespace(
            work=str(self.work), extract=str(self.work), rows={}, gs_masks={}, maxregs={},
            j=3, tools={"uam": "compiler"}, mem=0, timeout=3600, uam="unused",
        )

    def test_ordered_archive_ranges_keep_first_copy(self):
        exefs, romfs = self.work / "exefs", self.work / "romfs"
        exefs.mkdir()
        romfs.mkdir()
        (exefs / "main").write_bytes(b"NSO0" + bytes(0xFC))
        entries = archive_entry(0, 17) + archive_entry(1) + archive_entry(0, 42) + archive_entry(2)
        (romfs / "archive").write_bytes(extract.PDRK + struct.pack("<Q", 16) + entries)
        (romfs / "second").write_bytes(archive_entry(0, 9))
        trees = []
        with patch.object(extract, "IDRK_SPLIT_MIN_BYTES", 0):
            ranges = extract.idrk_ranges(romfs / "archive", len(entries) + 16, 2)
            self.assertEqual(len(ranges), 2)
            for workers in (1, 2):
                out = self.work / str(workers)
                argv = ["extract", "-j", str(workers), str(exefs), str(romfs), str(out)]
                with patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()):
                    extract.main()
                trees.append({p.relative_to(out).as_posix(): p.read_bytes()
                              for p in out.rglob("*") if p.is_file()})
        self.assertEqual(*trees)
        self.assertEqual(trees[0]["parts/1.bin"][0x30], 17)
        self.assertEqual(len(trees[0]["shaders.tsv"].splitlines()), 4)

    def test_extractor_identity_and_jobs(self):
        want = engine.extractor_identity(str(SHADERS / "o2n_shextract.py"))
        self.assertEqual(want, {"extract_format": extract.EXTRACT_FORMAT})
        for digest in engine.EXTRACT_FORMAT_1:
            self.assertTrue(engine.same_extractor({"extractor": digest}, want))
        self.assertFalse(engine.same_extractor({"extract_format": -1}, want))
        with patch.dict(os.environ, O2N_SHADER_JOBS=" 4 "):
            self.assertEqual(engine.shader_job_options(), ["-j", "4"])
        with patch.dict(os.environ, O2N_SHADER_JOBS="invalid"):
            self.assertEqual(engine.shader_job_options(), [])



    def source(self, data, stage="ps", key="a"):
        key *= 16
        Path(build.glsl_gz(self.opts, key)).write_bytes(gzip.compress(data))
        return {"key": key, "stage": stage}

    @staticmethod
    def module(stage, content):
        return struct.pack("<4s6I", b"DKSH", 24, 0, 0, 24, 1, build.DKSH_PROGRAM_TYPE[stage]) + content



if __name__ == "__main__":
    unittest.main()
