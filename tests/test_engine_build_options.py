"""build_options(): the compile cache and the job count the front end passes
to o2n_shbuild.py, from O2N_SHADER_CACHE and O2N_SHADER_JOBS."""
import os
import sys
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "engine"))

import o2n_engine


class BuildOptionsTest(unittest.TestCase):
    def test_cache_default_is_the_work_folder(self):
        with mock.patch.dict(os.environ, {}, clear=True), \
                mock.patch.object(o2n_engine, "work_root", return_value="/work"):
            self.assertIn("--cache", o2n_engine.build_options())
            self.assertTrue(o2n_engine.build_options()[-1].endswith("uam-cache"))

    def test_cache_folder_and_off(self):
        with mock.patch.dict(os.environ, O2N_SHADER_CACHE="/elsewhere", clear=True):
            self.assertIn("/elsewhere", o2n_engine.build_options())
        with mock.patch.dict(os.environ, O2N_SHADER_CACHE="off", clear=True):
            self.assertIn("--no-cache", o2n_engine.build_options())
            self.assertNotIn("--cache", o2n_engine.build_options())

    def test_jobs(self):
        with mock.patch.dict(os.environ, O2N_SHADER_JOBS=" 4 ", clear=True):
            self.assertIn("-j", o2n_engine.build_options())
            self.assertIn("4", o2n_engine.build_options())
        with mock.patch.dict(os.environ, O2N_SHADER_JOBS="x", clear=True):
            self.assertNotIn("-j", o2n_engine.build_options())


if __name__ == "__main__":
    unittest.main()
