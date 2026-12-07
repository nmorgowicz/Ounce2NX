import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))

import o2n_shbuild


class TestBatchLine(unittest.TestCase):
    def test_stage_is_the_uam_name(self):
        # One o2n_shbuild regression: the internal names went into the batch
        # list unmapped, and every entry failed in 0.03 s ("Unrecognized
        # pipeline stage").
        self.assertEqual(o2n_shbuild.batch_line("vs", 0, "a.glsl", "a.dksh"),
                         "vert\t0\ta.glsl\ta.dksh")
        self.assertEqual(o2n_shbuild.batch_line("ps", 0, "b.glsl", "b.dksh"),
                         "frag\t0\tb.glsl\tb.dksh")
        self.assertEqual(o2n_shbuild.batch_line("cs", 16, "c.glsl", "c.dksh"),
                         "comp\t16\tc.glsl\tc.dksh")

    def test_every_internal_stage_maps(self):
        for st in ("vs", "ps", "cs", "gs", "hs", "ds"):
            self.assertIn(st, o2n_shbuild.UAM_STAGE)
            line = o2n_shbuild.batch_line(st, 0, "x.glsl", "x.dksh")
            self.assertNotEqual(line.split("\t")[0], st)


if __name__ == "__main__":
    unittest.main()
