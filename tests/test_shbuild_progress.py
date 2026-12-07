import contextlib
import gzip
import io
import json
import os
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))

import o2n_shbuild

UAM_HASH = "0123456789abcdef"
UAM_ID = "fedcba9876543210"


class FakeUam:
    """A uam stand-in: writes a module per entry and the batch markers.

    errors maps a key to the error line its compile reports; a key without
    one compiles."""

    def __init__(self, errors=None, stats=True):
        self.errors = dict(errors or {})
        self.stats = stats
        self.submitted = []  # (mode, key)

    @staticmethod
    def key(src):
        base = os.path.basename(src)
        return base[:-5] if base.endswith(".glsl") else base

    def __call__(self, cmd, **kw):
        batch = next((a for a in cmd if a.startswith("--batch=")), None)
        if batch is not None:
            return self.batch(cmd, batch.split("=", 1)[1])
        return self.single(cmd)

    def batch(self, cmd, list_path):
        with open(list_path, encoding="utf-8") as f:
            lines = [ln.rstrip("\n") for ln in f if ln.strip() and not ln.startswith("#")]
        out = []
        for line in lines:
            _stage, _cap, src, dst = line.split("\t")
            key = self.key(src)
            self.submitted.append(("batch", key))
            err = self.errors.get(key)
            if err is None:
                with open(dst, "wb") as f:
                    f.write(b"module:" + key.encode())
            out.append("==O2N-BEGIN " + src)
            if err is not None:
                out.append(err)
            if self.stats:
                out.append("==O2N-STATS 1500000 7")
            out.append("==O2N-END %s %d" % (src, 0 if err is None else 1))
        return subprocess.CompletedProcess(
            cmd, 0, stdout=("\n".join(out) + "\n") if out else "", stderr=None)

    def single(self, cmd):
        dst = cmd[cmd.index("-o") + 1]
        src = cmd[-1]
        key = self.key(src)
        self.submitted.append(("single", key))
        err = self.errors.get(key)
        if err is None:
            with open(dst, "wb") as f:
                f.write(b"module:" + key.encode())
        return subprocess.CompletedProcess(
            cmd, 0 if err is None else 1, stdout="", stderr="" if err is None else err)


class ShbuildProgressTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2n shbuild progress ")
        self.work = os.path.join(self.tmp.name, "work")
        for sub in ("glsl", "dksh", "comp", "tmp"):
            os.makedirs(os.path.join(self.work, sub))
        self.uam = FakeUam()
        self.patches = [
            mock.patch.object(o2n_shbuild.subprocess, "run", side_effect=self.uam),
            mock.patch.object(o2n_shbuild.shutil, "which", return_value=None),
            mock.patch.object(o2n_shbuild, "free_memory", return_value=16 << 30),
        ]
        for p in self.patches:
            p.start()

    def tearDown(self):
        for p in reversed(self.patches):
            p.stop()
        self.tmp.cleanup()

    def opts(self, **kw):
        o = types.SimpleNamespace(
            work=self.work, uam="fake-uam", tools={"uam": UAM_HASH, "uam_id": UAM_ID},
            maxregs={}, mem=8 << 30, timeout=60, batch_jobs=8, j=1, label="", extract="")
        o.__dict__.update(kw)
        return o

    def add(self, key, text, stage="vs"):
        with open(os.path.join(self.work, "glsl", key + ".json"), "w") as f:
            json.dump({"stage": stage}, f)
        with open(o2n_shbuild.glsl_gz(self.opts(), key), "wb") as f:
            f.write(gzip.compress(text.encode(), 6, mtime=0))
        return {"key": key, "stage": stage}

    def run_all(self, jobs):
        comp = {}
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            o2n_shbuild.compile_all(self.opts(), comp, jobs)
        return comp, out.getvalue().splitlines()

    def compiled_lines(self, lines):
        return [ln for ln in lines if ln.startswith("o2n_shbuild: compiled ")]

    def warning_lines(self, lines):
        return [ln for ln in lines if "failed the same way" in ln]

    def test_progress_separates_new_reused_and_failed(self):
        jobs = [self.add("a", "alpha source"),
                self.add("b", "beta source", "ps"),
                self.add("c", "gamma source")]
        self.uam.errors["b"] = "error: unsupported op 12"

        comp, lines = self.run_all(jobs)
        self.assertEqual(self.compiled_lines(lines)[-1],
                         "o2n_shbuild: compiled 3 of 3 "
                         "(new 2, reused 0, failed 1; 3 attempted)")
        self.assertEqual(sorted(comp), ["a", "b", "c"])
        self.assertEqual(comp["a"][0], 0)
        self.assertNotEqual(comp["b"][0], 0)

        # A warm run reuses the successes and the failure. The cached
        # failure is one failure: it is neither an attempt nor a reuse.
        self.uam.submitted.clear()
        comp, lines = self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [])
        self.assertEqual(self.compiled_lines(lines)[-1],
                         "o2n_shbuild: compiled 3 of 3 "
                         "(new 0, reused 2, failed 1; 0 attempted)")

        # A mixed run keeps the same accounting: one new success, two
        # reused successes and the one cached failure.
        jobs.append(self.add("d", "delta source"))
        self.uam.submitted.clear()
        comp, lines = self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [("batch", "d")])
        self.assertEqual(self.compiled_lines(lines)[-1],
                         "o2n_shbuild: compiled 4 of 4 "
                         "(new 1, reused 2, failed 1; 1 attempted)")

    def test_repeated_diagnostic_warns_once_and_continues(self):
        jobs = [self.add("f1", "one", "vs"), self.add("f2", "two", "ps"),
                self.add("f3", "three", "cs"), self.add("f4", "four", "gs"),
                self.add("ok", "fine")]
        for key, n in (("f1", 12), ("f2", 34), ("f3", 56), ("f4", 78)):
            self.uam.errors[key] = "error: unsupported op %d" % n

        comp, lines = self.run_all(jobs)
        warnings = self.warning_lines(lines)
        self.assertEqual(len(warnings), 1)
        self.assertIn("at least 3 distinct shader sources", warnings[0])
        # One stage each: only the diagnostic can group them.
        self.assertIn("error: unsupported op N", warnings[0])
        self.assertIn("continues", warnings[0])
        # The unsupported shaders do not stop the others.
        self.assertEqual(comp["ok"][0], 0)
        self.assertEqual(sorted(self.uam.submitted),
                         [("batch", "f1"), ("batch", "f2"), ("batch", "f3"),
                          ("batch", "f4"), ("batch", "ok")])

    def test_two_repeated_failures_do_not_warn(self):
        jobs = [self.add("f1", "one"), self.add("f2", "two")]
        self.uam.errors["f1"] = "error: unsupported op 12"
        self.uam.errors["f2"] = "error: unsupported op 34"

        _comp, lines = self.run_all(jobs)
        self.assertEqual(self.warning_lines(lines), [])

    def test_one_warning_for_the_common_diagnostic(self):
        jobs = [self.add("a1", "a one"), self.add("a2", "a two"),
                self.add("a3", "a three"), self.add("b1", "b one"),
                self.add("b2", "b two")]
        for key in ("a1", "a2", "a3"):
            self.uam.errors[key] = "error: bad type %d" % len(key)
        for key in ("b1", "b2"):
            self.uam.errors[key] = "error: other reason"

        _comp, lines = self.run_all(jobs)
        warnings = self.warning_lines(lines)
        self.assertEqual(len(warnings), 1)
        self.assertIn("at least 3 distinct shader sources", warnings[0])
        self.assertIn("bad type N", warnings[0])

    def test_cached_failures_do_not_warn_again(self):
        jobs = [self.add("f1", "one"), self.add("f2", "two"),
                self.add("f3", "three")]
        for key in ("f1", "f2", "f3"):
            self.uam.errors[key] = "error: unsupported op 12"

        _comp, lines = self.run_all(jobs)
        self.assertEqual(len(self.warning_lines(lines)), 1)

        self.uam.submitted.clear()
        _comp, lines = self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [])
        self.assertEqual(self.warning_lines(lines), [])
        self.assertEqual(self.compiled_lines(lines)[-1],
                         "o2n_shbuild: compiled 3 of 3 "
                         "(new 0, reused 0, failed 3; 0 attempted)")


if __name__ == "__main__":
    unittest.main()
