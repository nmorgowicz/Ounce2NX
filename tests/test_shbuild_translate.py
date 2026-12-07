import gzip
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import threading
import time
import types
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))

import o2n_shbuild


class FakeXlate:
    """A translator stand-in: writes a GLSL and JSON per job (the GLSL names
    the key and the code it read, so equal inputs must give equal output),
    and FAIL lines for the keys in fail. on_key runs after a job's GLSL is
    written, inside the "process", so a test can make one chunk wait for
    another."""

    @staticmethod
    def read(job, field):
        """The job's field bytes: a blob segment when it names its offset
        (write_inputs writes one blob per chunk), else the whole file."""
        with open(job[field], "rb") as f:
            if field + "_off" not in job:
                return f.read()
            f.seek(job[field + "_off"])
            return f.read(job[field + "_len"])

    def __init__(self, fail=(), on_key=None, delay=0.0, protocol=2):
        self.fail = set(fail)
        self.on_key = on_key
        self.delay = delay
        self.protocol = protocol
        self.probes = 0
        self.calls = []
        self.blobs = []
        self.seen = []
        self.inputs = {}
        self.active = 0
        self.peak = 0
        self.lock = threading.Lock()

    def blob_count(self):
        with self.lock:
            return len(set(self.blobs))

    def __call__(self, cmd, **kw):
        if "--protocol" in cmd:
            with self.lock:
                self.probes += 1
            return subprocess.CompletedProcess(cmd, 0, stdout="%d\n" % self.protocol,
                                               stderr="")
        with self.lock:
            self.active += 1
            self.peak = max(self.peak, self.active)
        try:
            if self.delay:
                time.sleep(self.delay)
            i = cmd.index("glsl")
            with open(cmd[i + 1]) as f:
                jobs = json.load(f)
            gd = cmd[i + 2]
            with self.lock:
                self.calls.append([j["key"] for j in jobs])
                self.blobs.extend(j["code"] for j in jobs)
                self.seen.extend(jobs)
            err = []
            for j in jobs:
                key = j["key"]
                code = self.read(j, "code")
                c1 = self.read(j, "c1") if "c1" in j else b""
                self.inputs[key] = (code, c1)
                if self.on_key:
                    self.on_key(key)
                if key in self.fail:
                    err.append("FAIL\t%s\t%s\tboom\twhere" % (key, j["stage"]))
                    continue
                with open(os.path.join(gd, key + ".glsl"), "w") as f:
                    f.write("// %s %s\nvoid main() {}\n" % (key, hashlib.sha1(code).hexdigest()))
                with open(os.path.join(gd, key + ".json"), "w") as f:
                    json.dump({"key": key, "stage": j["stage"], "notes": []}, f)
            return subprocess.CompletedProcess(cmd, 1 if err else 0, stdout="",
                                               stderr="\n".join(err))
        finally:
            with self.lock:
                self.active -= 1


class ShbuildTranslateTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2n xlate ")
        self.root = self.tmp.name
        self.work = os.path.join(self.root, "work")
        self.extract = os.path.join(self.root, "extract")
        os.makedirs(os.path.join(self.work, "glsl"))
        os.makedirs(os.path.join(self.extract, "parts"))
        self.part = os.path.join(self.extract, "parts", "000")
        self.rows = {}
        self.jobs = []
        self.fake = FakeXlate()
        self.batch = mock.patch.object(o2n_shbuild, "BATCH", 1)
        self.batch.start()
        self.run = mock.patch.object(o2n_shbuild.subprocess, "run", side_effect=self.fake)
        self.run.start()

    def tearDown(self):
        self.run.stop()
        self.batch.stop()
        self.tmp.cleanup()

    def add(self, key, code=b"code", c1=None, stage="vs", work=None):
        """The extraction row and translator job of key; its c1 segment, when
        given, follows its instructions in the code area."""
        work = work or self.work
        os.makedirs(os.path.join(work, "in"), exist_ok=True)
        ctl = bytearray(0x80)
        blob = code + (c1 or b"")
        struct.pack_into("<I", ctl, 0x38, len(code))
        a = len(code) if c1 else 0
        struct.pack_into("<II", ctl, 0x40, a, len(blob))
        with open(self.part, "ab") as f:
            off = f.tell()
            f.write(ctl)
            f.write(blob)
        self.rows[key] = (stage, "000", off, 0x80, len(blob))
        job = {"key": key, "stage": stage,
               "code": os.path.join(work, "in", key + ".code")}
        if c1:
            job["c1"] = os.path.join(work, "in", key + ".c1")
        self.jobs.append(job)
        return job

    def opts(self, j=1, work=None):
        return types.SimpleNamespace(work=work or self.work, extract=self.extract,
                                     xlate="fake-xlate", host=None, j=j, label="",
                                     rows=self.rows, gs_masks={})

    def translate(self, opts=None, jobs=None, fails=None):
        fails = {} if fails is None else fails
        o2n_shbuild.translate(opts or self.opts(), self.jobs if jobs is None else jobs, fails)
        return fails

    def glsl(self, key, work=None):
        p = os.path.join(work or self.work, "glsl", key + ".glsl.gz")
        with open(p, "rb") as f:
            return gzip.decompress(f.read())

    def test_chunk_sizes_bound_and_balanced(self):
        with mock.patch.object(o2n_shbuild, "BATCH", 300):
            jobs = list(range(2400))
            chunks = o2n_shbuild.chunk_jobs(jobs, 8)
            self.assertEqual([len(c) for c in chunks], [300] * 8)
            self.assertEqual([k for c in chunks for k in c], jobs)

            # A partial last round is spread over every process, as the
            # striped wave was; no chunk passes BATCH.
            chunks = o2n_shbuild.chunk_jobs(list(range(2500)), 8)
            self.assertEqual(len(chunks), 16)
            self.assertEqual(sum(map(len, chunks)), 2500)
            self.assertLessEqual(max(map(len, chunks)), 300)
            self.assertLessEqual(max(map(len, chunks)) - min(map(len, chunks)), 1)

            self.assertEqual([len(c) for c in o2n_shbuild.chunk_jobs(list(range(3)), 8)],
                             [1, 1, 1])
            self.assertEqual(o2n_shbuild.chunk_jobs([], 8), [])

    def test_chunks_finish_independently(self):
        # BATCH is 1: a, b, c and d are four chunks on two processes. a's
        # process waits for c to start (its own input blob), which the other
        # process writes only after it finished b: under the wave barrier c's
        # inputs would wait for a's whole wave (a and b) to be translated and
        # compressed.
        keys = ["a", "b", "c", "d"]
        for key in keys:
            self.add(key, key.encode())
        started = threading.Event()
        seen = {}

        def on_key(key):
            if key == "a":
                started.set()
                deadline = time.time() + 5
                while time.time() < deadline and self.fake.blob_count() < 3:
                    time.sleep(0.005)
                seen["c"] = self.fake.blob_count() >= 3
            elif key == "c":
                self.assertTrue(started.wait(5), "a's process started")

        self.fake.on_key = on_key
        fails = self.translate(self.opts(j=2))
        self.assertEqual(fails, {})
        self.assertEqual(self.fake.probes, 1)
        self.assertTrue(seen.get("c"), "a's process saw c's inputs: chunks overlap")
        self.assertEqual(sorted(k for call in self.fake.calls for k in call), keys)
        for key in keys:
            self.assertTrue(self.glsl(key))
        self.assertEqual(os.listdir(os.path.join(self.work, "in")), [])

    def test_process_ceiling_is_j(self):
        keys = ["k%d" % i for i in range(6)]
        for key in keys:
            self.add(key, key.encode())
        self.fake.delay = 0.05
        self.translate(self.opts(j=2))
        self.assertLessEqual(self.fake.peak, 2)
        self.assertEqual(len(self.fake.calls), len(keys))  # one chunk each
        self.assertEqual(sorted(k for call in self.fake.calls for k in call), keys)

    def test_chunk_inputs_are_one_blob(self):
        # One blob for a chunk, not a file for each shader's code and c1:
        # the translator reads each segment at its offset.
        with mock.patch.object(o2n_shbuild, "BATCH", 3):
            for i in range(3):
                self.add("b%d" % i, b"code %d" % i, c1=b"c1 %d" % i)
            self.translate()
        self.assertEqual(len(set(self.fake.blobs)), 1)
        self.assertTrue(self.fake.blobs[0].endswith(".bin"))
        self.assertIn("code_off", self.fake.seen[0])
        self.assertEqual(self.fake.inputs["b1"], (b"code 1", b"c1 1"))
        self.assertEqual(os.listdir(os.path.join(self.work, "in")), [])

    def test_old_translator_gets_one_file_per_shader(self):
        # A translator that predates blobs cannot read offsets: asked once,
        # it gets in/<key>.code and in/<key>.c1 as before, never a blob it
        # would read whole (one shader's bytes for another's).
        self.fake.protocol = 1
        for key, code in (("o1", b"one"), ("o2", b"two")):
            self.add(key, code, c1=b"c1 " + code)
        fails = self.translate()
        self.assertEqual(fails, {})
        self.assertEqual(self.fake.probes, 1)
        self.assertFalse(any("code_off" in j for j in self.fake.seen))
        self.assertEqual(self.fake.inputs["o2"], (b"two", b"c1 two"))
        for key in ("o1", "o2"):
            self.assertTrue(self.glsl(key))
        self.assertEqual(os.listdir(os.path.join(self.work, "in")), [])

    def test_failures_are_merged_sorted_and_stale_entries_removed(self):
        for key in ("b1", "b2", "ok"):
            self.add(key, key.encode())
        self.fake.fail = {"b2"}
        fails = {"old": ("gone", "nowhere")}
        self.translate(self.opts(), fails=fails)
        self.assertEqual(fails["b2"], ("boom", "where"))
        self.assertEqual(fails["old"], ("gone", "nowhere"))
        self.assertNotIn("ok", fails)
        path = os.path.join(self.work, "xlate_fails.tsv")
        with open(path) as f:
            lines = [ln.rstrip("\n").split("\t") for ln in f]
        self.assertEqual([ln[0] for ln in lines], ["b2", "old"])

        # Translated again and now succeeds: its failure goes, the unrelated
        # one stays (translate is called again by the retry steps too).
        self.fake.fail.clear()
        self.translate(self.opts(), jobs=[self.jobs[1]], fails=fails)
        self.assertNotIn("b2", fails)
        self.assertEqual(fails["old"], ("gone", "nowhere"))
        with open(path) as f:
            self.assertEqual([ln.split("\t")[0] for ln in f], ["old"])

    def test_same_inputs_give_identical_glsl_and_metadata(self):
        jobs = [self.add("s1", b"one", c1=b"c1 one"),
                self.add("s2", b"two", stage="ps")]
        self.translate(self.opts())
        work2 = os.path.join(self.root, "work2")
        os.makedirs(os.path.join(work2, "glsl"))
        jobs2 = [self.add(j["key"], {"s1": b"one", "s2": b"two"}[j["key"]],
                          c1=b"c1 one" if j["key"] == "s1" else None,
                          stage=j["stage"], work=work2) for j in jobs]
        self.fake.inputs.clear()
        self.translate(self.opts(work=work2), jobs=jobs2)
        for key in ("s1", "s2"):
            self.assertEqual(self.glsl(key), self.glsl(key, work2))
            meta = []
            for w in (self.work, work2):
                with open(os.path.join(w, "glsl", key + ".json"), "rb") as f:
                    meta.append(f.read())
            self.assertEqual(meta[0], meta[1])
            self.assertEqual(json.loads(meta[0])["key"], key)
            self.assertEqual(self.fake.inputs[key],
                             ({"s1": b"one", "s2": b"two"}[key],
                              b"c1 one" if key == "s1" else b""))
        self.assertEqual(os.listdir(os.path.join(self.work, "in")), [])
        self.assertEqual(os.listdir(os.path.join(work2, "in")), [])

    def test_stopped_pass_resumes_with_its_failures(self):
        # A pass of a new translator that stops part way: what it finished,
        # failures included, is kept; only the rest is translated again.
        for k in ("a", "b", "c", "d"):
            self.add(k)
        self.fake.fail = {"b"}
        tr = o2n_shbuild.translation_plan
        new, fails, resumed = tr(self.work, self.jobs, "x2", "x1", {}, lambda j: True)
        self.assertEqual((len(new), resumed), (4, 0))

        def stop_at_c(key):
            if key == "c":
                raise KeyboardInterrupt
        self.fake.on_key = stop_at_c
        with self.assertRaises(KeyboardInterrupt):
            o2n_shbuild.translate(self.opts(), new, fails, log=True)
        saved = o2n_shbuild.load_fails(self.opts())
        new, fails, resumed = tr(self.work, self.jobs, "x2", "x1", saved, lambda j: True)
        self.assertEqual(sorted(j["key"] for j in new), ["c", "d"])
        self.assertEqual((resumed, sorted(fails)), (2, ["b"]))


class EtaTest(unittest.TestCase):
    def test_eta_waits_then_scales_remaining_work(self):
        eta = o2n_shbuild.eta_suffix
        self.assertEqual(eta(0, 10, 100, now=29), "")  # too early to say
        self.assertEqual(eta(0, 0, 100, now=600), "")  # nothing done yet
        self.assertEqual(eta(0, 100, 100, now=600), "")  # finished
        self.assertEqual(eta(0, 25, 100, now=60), " eta 180 s")

    def test_compile_eta_weights_size_and_skips_reuse(self):
        # One large new source took the time; a reused one costs nothing:
        # the rest (one source half the large one's size) takes half as long.
        line = o2n_shbuild.compiled_line("", 2, 3, {"new": 1, "reused": 1, "failed": 0,
                                                    "attempted": 1},
                                          o2n_shbuild.eta_suffix(0, 200, 300, now=100))
        self.assertTrue(line.endswith("1 attempted) eta 50 s"), line)


if __name__ == "__main__":
    unittest.main()
