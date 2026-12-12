import gzip
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import time
import types
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))

import o2n_shbuild

UAM_HASH = "0123456789abcdef"
UAM_ID = "fedcba9876543210"
OTHER_HASH = "aaaaaaaaaaaaaaaa"
OTHER_ID = "bbbbbbbbbbbbbbbb"


class FakeUam:
    """A uam stand-in: writes a module per entry and the batch markers."""

    def __init__(self, stats=True, fail=(), no_output=(), stop=()):
        self.stats = stats
        self.fail = set(fail)
        self.no_output = set(no_output)
        self.stop = set(stop)
        self.delay = 0.0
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
            if key in self.stop:
                break
            self.submitted.append(("batch", key))
            if self.delay:
                time.sleep(self.delay)
            ok = key not in self.fail
            if ok and key not in self.no_output:
                with open(dst, "wb") as f:
                    f.write(b"module:" + key.encode())
            out.append("==O2N-BEGIN " + src)
            if not ok:
                out.append("error: boom")
            if self.stats:
                out.append("==O2N-STATS 1500000 7")
            out.append("==O2N-END %s %d" % (src, 0 if ok else 1))
        return subprocess.CompletedProcess(
            cmd, 0, stdout=("\n".join(out) + "\n") if out else "", stderr=None)

    def single(self, cmd):
        dst = cmd[cmd.index("-o") + 1]
        src = cmd[-1]
        key = self.key(src)
        self.submitted.append(("single", key))
        ok = key not in self.fail
        if ok and key not in self.no_output:
            with open(dst, "wb") as f:
                f.write(b"module:" + key.encode())
        return subprocess.CompletedProcess(
            cmd, 0 if ok else 1, stdout="", stderr="" if ok else "error: boom")


class ShbuildCacheTest(unittest.TestCase):
    def setUp(self):
        # A work dir with a space in it: batch list paths are tab-separated,
        # and the END marker is split from the right.
        self.tmp = tempfile.TemporaryDirectory(prefix="o2n shbuild ")
        self.work = os.path.join(self.tmp.name, "work dir")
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

    def run_all(self, jobs, opts=None):
        comp = {}
        o2n_shbuild.compile_all(opts or self.opts(), comp, jobs)
        return comp

    def memo(self, key):
        with open(os.path.join(self.work, "comp", key + ".json")) as f:
            return json.load(f)

    def dksh(self, key):
        return os.path.join(self.work, "dksh", key + ".dksh")

    def test_warm_run_submits_nothing(self):
        jobs = [self.add("a", "same source"), self.add("b", "same source"),
                self.add("c", "another source", "ps")]
        self.run_all(jobs)
        self.assertEqual(sorted(self.uam.submitted), [("batch", "a"), ("batch", "c")])
        for key in ("a", "b", "c"):
            self.assertTrue(o2n_shbuild.nonempty(self.dksh(key)))

        self.uam.submitted.clear()
        comp = self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [])
        self.assertEqual(comp["a"][0], 0)
        self.assertEqual(comp["b"][0], 0)

    def test_deleted_or_empty_output_rebuilds_only_its_representative(self):
        jobs = [self.add("a", "same source"), self.add("b", "same source"),
                self.add("c", "another source", "ps")]
        self.run_all(jobs)

        # The representative's module is gone: it alone is compiled again.
        os.unlink(self.dksh("a"))
        self.uam.submitted.clear()
        self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [("batch", "a")])
        self.assertTrue(o2n_shbuild.nonempty(self.dksh("a")))
        self.assertTrue(o2n_shbuild.nonempty(self.dksh("b")))

        # A copy's module is empty: it is restored from the representative,
        # without compiling anything.
        with open(self.dksh("b"), "wb"):
            pass
        self.uam.submitted.clear()
        self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [])
        self.assertTrue(o2n_shbuild.nonempty(self.dksh("b")))

        # The representative's module is empty: only it is compiled again.
        with open(self.dksh("a"), "wb"):
            pass
        self.uam.submitted.clear()
        self.run_all(jobs)
        self.assertEqual(self.uam.submitted, [("batch", "a")])
        self.assertTrue(o2n_shbuild.nonempty(self.dksh("a")))
        self.assertTrue(o2n_shbuild.nonempty(self.dksh("b")))

    def test_single_compile_path_uses_same_cache(self):
        jobs = [self.add("q", "same source")]
        opts = self.opts(batch_jobs=0)  # one uam process per shader
        self.run_all(jobs, opts)
        self.assertEqual(self.uam.submitted, [("single", "q")])
        self.assertIn("secs", self.memo("q"))
        self.uam.submitted.clear()
        self.run_all(jobs, opts)
        self.assertEqual(self.uam.submitted, [])
        os.unlink(self.dksh("q"))
        self.uam.submitted.clear()
        self.run_all(jobs, opts)
        self.assertEqual(self.uam.submitted, [("single", "q")])

    def test_mixed_batch_submits_only_misses_without_rehashing(self):
        j1, j2 = self.add("m1", "cached source"), self.add("m2", "new source")
        data1 = b"cached source"
        h1 = hashlib.sha1(data1).hexdigest()
        h2 = hashlib.sha1(b"new source").hexdigest()
        with open(os.path.join(self.work, "comp", "m1.json"), "w") as f:
            json.dump({"glsl": h1, "uam": UAM_HASH, "uam_id": UAM_ID, "rc": 0,
                       "err": "", "secs": 0.5, "note": ""}, f)
        with open(self.dksh("m1"), "wb") as f:
            f.write(b"module:m1")
        chunk = [dict(j1, glsl_hash=h1, glsl_size=len(data1)),
                 dict(j2, glsl_hash=h2, glsl_size=len(b"new source"))]
        c = o2n_shbuild.Compiler(self.opts())
        with mock.patch.object(o2n_shbuild.hashlib, "sha1",
                               wraps=hashlib.sha1) as sha:
            res = c.compile_batch(chunk)
        self.assertEqual(sha.call_count, 0)
        self.assertEqual(self.uam.submitted, [("batch", "m2")])
        self.assertEqual({k: (rc, secs) for k, rc, _e, secs, _n in res},
                         {"m1": (0, 0.5), "m2": (0, 1.5)})
        self.assertEqual(self.memo("m2")["secs"], 1.5)
        self.assertEqual(self.memo("m2")["rounds"], 7)

    def test_dedupe_hashes_each_source_once(self):
        jobs = [self.add("x", "same source"), self.add("y", "same source"),
                self.add("z", "another source", "ps")]
        with mock.patch.object(o2n_shbuild.hashlib, "sha1",
                               wraps=hashlib.sha1) as sha:
            self.run_all(jobs)
        self.assertEqual(sha.call_count, len(jobs))

    def test_stats_line_sets_true_time_and_rounds(self):
        self.run_all([self.add("d", "stats source")])
        self.assertEqual(self.memo("d")["secs"], 1.5)
        self.assertEqual(self.memo("d")["rounds"], 7)

    def test_older_batch_has_no_invented_time(self):
        self.uam.stats = False
        self.uam.delay = 0.05  # the batch takes measurable wall time
        jobs = [self.add("e1", "first source"), self.add("e2", "second source")]
        comp = self.run_all(jobs)
        for key in ("e1", "e2"):
            memo = self.memo(key)
            self.assertNotIn("secs", memo)
            self.assertNotIn("rounds", memo)
            self.assertEqual(comp[key][2], 0.0)

    def test_parse_markers_spaces_and_older_batches(self):
        text = "\n".join([
            "==O2N-BEGIN /tmp/a b/x.glsl",
            "some error",
            "==O2N-STATS 250000 3",
            "==O2N-END /tmp/a b/x.glsl 1",
            "==O2N-BEGIN /tmp/c.glsl",
            "==O2N-STATS not-a-number 4",
            "==O2N-END /tmp/c.glsl 0",
            "==O2N-BEGIN /tmp/old.glsl",
            "==O2N-END /tmp/old.glsl 0",
        ])
        got = o2n_shbuild.parse_batch_output(text)
        self.assertEqual(got["/tmp/a b/x.glsl"], (1, "some error", 0.25, 3))
        self.assertEqual(got["/tmp/c.glsl"], (0, "", None, None))
        self.assertEqual(got["/tmp/old.glsl"], (0, "", None, None))

    def test_failed_entry_removes_stale_output(self):
        self.add("f", "fails")
        with open(self.dksh("f"), "wb") as f:
            f.write(b"stale module")
        self.uam.fail = {"f"}
        comp = self.run_all([{"key": "f", "stage": "vs"}])
        self.assertNotEqual(comp["f"][0], 0)
        self.assertFalse(os.path.exists(self.dksh("f")))
        self.assertIn("boom", self.memo("f")["err"])

        # A stale module beside a cached failure is not left for the pack.
        with open(self.dksh("f"), "wb") as f:
            f.write(b"stale module")
        self.uam.submitted.clear()
        comp = self.run_all([{"key": "f", "stage": "vs"}])
        self.assertNotEqual(comp["f"][0], 0)
        self.assertEqual(self.uam.submitted, [])
        self.assertFalse(os.path.exists(self.dksh("f")))

    def test_failed_group_clears_stale_copy_modules(self):
        jobs = [self.add("f1", "same failing source"),
                self.add("f2", "same failing source")]
        for key in ("f1", "f2"):
            with open(self.dksh(key), "wb") as f:
                f.write(b"stale module")
        self.uam.fail = {"f1"}
        comp = self.run_all(jobs)
        self.assertNotEqual(comp["f1"][0], 0)
        self.assertNotEqual(comp["f2"][0], 0)
        self.assertFalse(os.path.exists(self.dksh("f1")))
        self.assertFalse(os.path.exists(self.dksh("f2")))

    def test_success_without_output_is_a_failure(self):
        self.add("n", "no output")
        with open(self.dksh("n"), "wb") as f:
            f.write(b"stale module")
        self.uam.no_output = {"n"}
        comp = self.run_all([{"key": "n", "stage": "vs"}])
        self.assertNotEqual(comp["n"][0], 0)
        self.assertFalse(os.path.exists(self.dksh("n")))
        self.assertIn("wrote no output", self.memo("n")["err"])

    def test_batch_stop_falls_back_to_single(self):
        jobs = [{"key": "s1", "stage": "vs"}, {"key": "s2", "stage": "vs"}]
        self.add("s1", "first source")
        self.add("s2", "second sourc")  # equal size: s1 stays the first rep
        self.uam.stop = {"s2"}  # the process dies before s2's END
        comp = self.run_all(jobs)
        self.assertEqual(sorted(comp), ["s1", "s2"])
        self.assertTrue(all(comp[k][0] == 0 for k in comp))
        self.assertIn(("batch", "s1"), self.uam.submitted)
        self.assertIn(("single", "s2"), self.uam.submitted)

    def test_new_uam_recompiles_when_changes_are_unknown(self):
        jobs = [self.add("u", "same source")]
        self.run_all(jobs)
        self.uam.submitted.clear()
        self.run_all(jobs, self.opts(tools={"uam": OTHER_HASH, "uam_id": OTHER_ID}))
        self.assertEqual(self.uam.submitted, [("batch", "u")])

    def test_register_cap_change_recompiles(self):
        jobs = [self.add("r", "same source")]
        self.run_all(jobs)
        self.uam.submitted.clear()
        self.run_all(jobs, self.opts(maxregs={"r": 64}))
        self.assertEqual(self.uam.submitted, [("batch", "r")])
        self.assertEqual(self.memo("r")["maxreg"], 64)

    def test_cache_entry_is_an_independent_copy(self):
        # put stores the module; truncating the producer's dksh file must
        # not touch the cache, and a later get must still place the original.
        cache = os.path.join(self.tmp.name, "cache")
        opts = self.opts(cache=cache)
        jobs = [self.add("k", "shared source")]
        self.run_all(jobs, opts)
        base = o2n_shbuild.CompileCache(cache, UAM_HASH, {"UAM_RA_RETRIES": "16"})._base(
            hashlib.sha1(b"shared source").hexdigest(), "vs", 0)
        entry = base + ".dksh"
        self.assertTrue(os.path.isfile(entry))
        with open(entry, "rb") as f:
            stored = f.read()
        with open(self.dksh("k"), "wb"):
            pass  # the supported recovery path: an emptied output
        with open(entry, "rb") as f:
            self.assertEqual(f.read(), stored)  # the cache is untouched
        # A fresh work dir gets the original module back from the cache.
        work2 = os.path.join(self.tmp.name, "work2")
        for sub in ("glsl", "dksh", "comp", "tmp"):
            os.makedirs(os.path.join(work2, sub))
        with open(os.path.join(work2, "glsl", "k.json"), "w") as f:
            json.dump({"stage": "vs"}, f)
        with open(os.path.join(work2, "glsl", "k.glsl.gz"), "wb") as f:
            f.write(gzip.compress(b"shared source", 6, mtime=0))
        o2 = types.SimpleNamespace(work=work2, uam="fake-uam",
                                   tools={"uam": UAM_HASH, "uam_id": UAM_ID},
                                   maxregs={}, mem=8 << 30, timeout=60, batch_jobs=8,
                                   j=1, label="", extract="", cache=cache)
        self.uam.submitted.clear()
        comp = {}
        o2n_shbuild.compile_all(o2, comp, [{"key": "k", "stage": "vs"}])
        self.assertEqual(self.uam.submitted, [])  # served from the cache
        with open(os.path.join(work2, "dksh", "k.dksh"), "rb") as f:
            self.assertEqual(f.read(), stored)

    def test_cache_get_does_not_share_with_the_consumer(self):
        # get places an independent copy: truncating the consumer's module
        # must not touch the cache, and the next get still places the original.
        cache = os.path.join(self.tmp.name, "cache2")
        cc = o2n_shbuild.CompileCache(cache, UAM_HASH, {})
        data = b"module bytes"
        dst = os.path.join(self.tmp.name, "out.dksh")
        with open(dst, "wb") as f:
            f.write(data)
        cc.put(hashlib.sha1(data).hexdigest(), "vs", 0, dst, {"rc": 0, "err": "", "secs": 0, "note": ""})
        base = cc._base(hashlib.sha1(data).hexdigest(), "vs", 0)
        with open(dst, "rb") as f:
            self.assertEqual(f.read(), data)
        with open(dst, "wb"):
            pass  # truncate the consumer's copy
        with open(base + ".dksh", "rb") as f:
            self.assertEqual(f.read(), data)  # the cache is untouched
        again = os.path.join(self.tmp.name, "out2.dksh")
        self.assertIsNotNone(cc.get(hashlib.sha1(data).hexdigest(), "vs", 0, again))
        with open(again, "rb") as f:
            self.assertEqual(f.read(), data)


if __name__ == "__main__":
    unittest.main()
