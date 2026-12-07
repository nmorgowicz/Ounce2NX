import os
import sys
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "engine"))

import o2n_engine


class TestProgressParsing(unittest.TestCase):
    def test_old_compile_line_still_parses(self):
        # An older o2n_shbuild printed no outcome counts.
        self.assertEqual(o2n_engine.parse_progress("o2n_shbuild: compiled 3 of 10"),
                         ("compile", 3, 10, "sources", "Part 3 of 3, compiling"))

    def test_new_compile_line_carries_outcomes_in_text(self):
        got = o2n_engine.parse_progress(
            "o2n_shbuild: compiled 7 of 10 "
            "(new 3, reused 2, failed 2; 5 attempted)")
        self.assertEqual(got, ("compile", 7, 10, "sources",
                               "Part 3 of 3, compiling: 3 new, 2 reused, "
                               "2 failed (5 attempted)"))

    def test_second_version_old_and_new(self):
        self.assertEqual(
            o2n_engine.parse_progress("o2n_shbuild: second version: compiled 1 of 2"),
            ("compile", 1, 2, "sources",
             "Part 3 of 3, second version: compiling"))
        self.assertEqual(
            o2n_engine.parse_progress(
                "o2n_shbuild: second version: compiled 2 of 4 "
                "(new 1, reused 1, failed 0; 1 attempted)"),
            ("compile", 2, 4, "sources",
             "Part 3 of 3, second version: compiling: 1 new, 1 reused, "
             "0 failed (1 attempted)"))

    def test_other_progress_lines_unchanged(self):
        self.assertEqual(o2n_engine.parse_progress("o2n_shextract: 5/9 files"),
                         ("extract", 5, 9, "files", "Part 1 of 3, finding the shaders"))
        self.assertEqual(o2n_engine.parse_progress("o2n_shbuild: translated 2 of 9"),
                         ("translate", 2, 9, "shaders", "Part 2 of 3, translating"))

    def test_remaining_time_joins_the_text(self):
        got = o2n_engine.parse_progress(
            "o2n_shbuild: compiled 5 of 9 (new 5, reused 0, failed 0; 5 attempted) eta 3725 s")
        self.assertEqual(got[:4], ("compile", 5, 9, "sources"))
        self.assertTrue(got[4].endswith("(5 attempted), about 1 h 03 min left"), got[4])
        got = o2n_engine.parse_progress("o2n_shbuild: translated 600 of 1200 eta 20 s")
        self.assertEqual(got[1:3], (600, 1200))
        self.assertTrue(got[4].endswith(", about 1 min left"), got[4])

    def test_a_warning_is_not_progress(self):
        self.assertIsNone(o2n_engine.parse_progress(
            "o2n_shbuild: warning: 3 distinct shader sources failed the same way"))

    def test_run_tool_emits_counts_and_a_warned_warning(self):
        class Proc:
            def __init__(self, lines):
                self.stdout = iter(lines)

            def wait(self):
                return 0

        proc = Proc([
            "o2n_shbuild: warning: at least 3 distinct shader sources failed the same way\n",
            "o2n_shbuild: compiled 1 of 2 "
            "(new 1, reused 0, failed 0; 1 attempted)\n",
        ])
        events = []
        with mock.patch.object(o2n_engine, "write_job"), \
                mock.patch.object(o2n_engine.subprocess, "Popen", return_value=proc), \
                mock.patch.object(o2n_engine, "emit",
                                  side_effect=lambda kind, **kw: events.append((kind, kw))):
            o2n_engine.run_tool("folder", "shaders", ["python", "o2n_shbuild.py"])
        logs = [kw for kind, kw in events if kind == "log"]
        self.assertTrue(any(e.get("level") == "warn" and "failed the same way" in e["text"]
                            for e in logs))
        progress = [kw for kind, kw in events if kind == "progress"]
        self.assertEqual(progress[-1]["done"], 1)
        self.assertIn("1 new, 0 reused, 0 failed (1 attempted)", progress[-1]["text"])


if __name__ == "__main__":
    unittest.main()
