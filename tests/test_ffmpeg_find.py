"""o2n_ffmpeg.find(): the installed ffmpeg with a VP9 encoder, O2N_FFMPEG and
O2N_FFPROBE overrides, and the ffprobe beside the chosen ffmpeg. The search
order and the encoder check are pinned; the install folders are not (they
differ per platform)."""
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "host"))

import o2n_ffmpeg


def fake_run(vp9=True):
    def run(cmd, **kw):
        return subprocess.CompletedProcess(cmd, 0,
                                           stdout="libvpx-vp9" if vp9 else "h264", stderr="")
    return run


class FFmpegFindTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = self.tmp.name
        self.bin = os.path.join(self.root, "bin")
        os.makedirs(self.bin)
        self.ffmpeg = os.path.join(self.bin, "ffmpeg")
        self.ffprobe = os.path.join(self.bin, "ffprobe")
        for p in (self.ffmpeg, self.ffprobe):
            with open(p, "w") as f:
                f.write("")
            os.chmod(p, 0o755)
        # Only the folder named by the test: the real install folders differ
        # per platform and would join the search.
        self.dirs = mock.patch.object(o2n_ffmpeg, "_dirs", return_value=[])
        self.dirs.start()

    def tearDown(self):
        self.dirs.stop()
        self.tmp.cleanup()

    def test_find_on_path(self):
        with mock.patch("shutil.which", side_effect=lambda n: os.path.join(self.bin, n)), \
                mock.patch.object(o2n_ffmpeg.subprocess, "run", side_effect=fake_run()):
            ff, fp, why = o2n_ffmpeg.find()
        self.assertEqual((ff, fp, why), (self.ffmpeg, self.ffprobe, None))

    def test_skips_ffmpeg_without_vp9(self):
        other = os.path.join(self.root, "other")
        os.makedirs(other)
        good = os.path.join(other, "ffmpeg" + (".exe" if os.name == "nt" else ""))
        with open(good, "w") as f:
            f.write("")
        os.chmod(good, 0o755)

        def run(cmd, **kw):
            return subprocess.CompletedProcess(cmd, 0,
                                               stdout="libvpx-vp9" if cmd[0] == good else "h264",
                                               stderr="")
        with mock.patch("shutil.which", side_effect=lambda n: self.ffmpeg), \
                mock.patch.object(o2n_ffmpeg, "_dirs", return_value=[other]), \
                mock.patch.object(o2n_ffmpeg.subprocess, "run", side_effect=run):
            ff, fp, why = o2n_ffmpeg.find()
        self.assertEqual((ff, why), (good, None))

    def test_O2N_FFMPEG_forced(self):
        with mock.patch.dict(os.environ, O2N_FFMPEG=self.ffmpeg, O2N_FFPROBE=self.ffprobe), \
                mock.patch.object(o2n_ffmpeg.subprocess, "run", side_effect=fake_run()):
            ff, fp, why = o2n_ffmpeg.find()
        self.assertEqual((ff, fp, why), (self.ffmpeg, self.ffprobe, None))

    def test_missing(self):
        with mock.patch("shutil.which", return_value=None), \
                mock.patch.object(o2n_ffmpeg, "_dirs", return_value=[]):
            ff, fp, why = o2n_ffmpeg.find()
        self.assertEqual((ff, fp), (None, None))
        self.assertEqual(why, "not found")

    def test_ffprobe_beside_forced_ffmpeg(self):
        snap = os.path.join(self.root, "snap")
        os.makedirs(snap)
        ff = os.path.join(snap, "ffmpeg")
        probe = os.path.join(snap, "ffmpeg.ffprobe")
        for p in (ff, probe):
            with open(p, "w") as f:
                f.write("")
            os.chmod(p, 0o755)
        with mock.patch.dict(os.environ, O2N_FFMPEG=ff, O2N_FFPROBE=probe), \
                mock.patch.object(o2n_ffmpeg.subprocess, "run", side_effect=fake_run()):
            got, fp, why = o2n_ffmpeg.find()
        self.assertEqual((got, fp, why), (ff, probe, None))


if __name__ == "__main__":
    unittest.main()
