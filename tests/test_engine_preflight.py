"""The shader build's preview (tools/engine/o2n_engine.py, preflight): what
a build would reuse before it starts, and the work folder it would use."""
import importlib.util
import json
import os
import re
import tempfile
import types
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_engine():
    spec = importlib.util.spec_from_file_location(
        "o2n_engine", os.path.join(ROOT, "tools", "engine", "o2n_engine.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


eng = load_engine()
TOOLS = {"uam": "uam-new", "uam_id": "id-new", "xlate": "xlate-new",
         "extract": {"extractor": "extract-new"}}


class FakeChanges:
    """What o2n_shbuild.UamChanges answers, without a real uam or changes.json."""

    def __init__(self, steps):
        self._steps = steps

    def steps(self, old_id):
        return self._steps

    def id_of(self, binary, source_id=None):
        return source_id or binary


class TestExtractVerdict(unittest.TestCase):
    def test_new_without_a_record(self):
        self.assertEqual(eng.extract_verdict(None, False, False, "h", False)[0], "new")

    def test_unchanged(self):
        state, text = eng.extract_verdict({"extractor": "h", "dump": {}},
                                          True, True, {"extractor": "h"}, True)
        self.assertEqual(state, "unchanged")
        self.assertIn("reused", text)

    def test_changed_extractor(self):
        state, text = eng.extract_verdict({"extractor": "old", "dump": {}},
                                          True, True, {"extractor": "new"}, True)
        self.assertEqual(state, "changed")
        self.assertIn("extractor changed", text)

    def test_changed_dump(self):
        state, text = eng.extract_verdict({"extractor": "h", "dump": {}},
                                          True, True, {"extractor": "h"}, False)
        self.assertEqual(state, "changed")
        self.assertIn("dump", text)

    def test_incomplete_is_unknown(self):
        # A record without the extractor's own outputs (summary.txt,
        # shaders.tsv) cannot promise reuse.
        state, _ = eng.extract_verdict({"extractor": "h"}, True, False, {"extractor": "h"}, True)
        self.assertEqual(state, "unknown")

    def test_unreadable_record_is_unknown(self):
        state, _ = eng.extract_verdict(None, True, True, {"extractor": "h"}, True)
        self.assertEqual(state, "unknown")

    def test_missing_extractor_is_unknown(self):
        state, _ = eng.extract_verdict({"extractor": "h"}, True, True, None, True)
        self.assertEqual(state, "unknown")


class TestTranslateVerdict(unittest.TestCase):
    def test_new_without_a_record(self):
        self.assertEqual(eng.translate_verdict(None, False, TOOLS)[0], "new")

    def test_unchanged(self):
        state, text = eng.translate_verdict({"xlate": "xlate-new"}, True, TOOLS)
        self.assertEqual(state, "unchanged")
        self.assertIn("reused", text)

    def test_changed_translator(self):
        state, text = eng.translate_verdict({"xlate": "xlate-old"}, True, TOOLS)
        self.assertEqual(state, "changed")
        self.assertIn("translated again", text)

    def test_unreadable_record_is_unknown(self):
        self.assertEqual(eng.translate_verdict(None, True, TOOLS)[0], "unknown")

    def test_missing_tools_is_unknown(self):
        self.assertEqual(eng.translate_verdict({"xlate": "x"}, True, None)[0], "unknown")

    def test_missing_record_after_a_build_is_unknown(self):
        # The work folder has a build, but its tools.json is gone: the next
        # build translates every shader, and nothing claims otherwise.
        state, text = eng.translate_verdict(None, False, TOOLS, started=True)
        self.assertEqual(state, "unknown")
        self.assertIn("translated again", text)


class TestCompileVerdict(unittest.TestCase):
    def test_new_without_a_record(self):
        self.assertEqual(eng.compile_verdict(None, False, TOOLS, None)[0], "new")

    def test_unchanged_compiler(self):
        state, text = eng.compile_verdict({"uam": "uam-new"}, True, TOOLS, None)
        self.assertEqual(state, "unchanged")
        self.assertIn("reused", text)

    def test_compatible_compiler(self):
        changes = FakeChanges([[("glsl", re.compile("x"))]])
        state, text = eng.compile_verdict({"uam": "uam-old"}, True, TOOLS, changes)
        self.assertEqual(state, "compatible")
        self.assertIn("only the shaders", text)

    def test_incompatible_compiler(self):
        state, text = eng.compile_verdict({"uam": "uam-old"}, True, TOOLS,
                                          FakeChanges(None))
        self.assertEqual(state, "incompatible")
        self.assertIn("every shader", text)

    def test_compiler_change_that_reaches_nothing(self):
        state, text = eng.compile_verdict({"uam": "uam-old"}, True, TOOLS,
                                          FakeChanges([[]]))
        self.assertEqual(state, "unchanged")
        self.assertIn("none of its changes", text)

    def test_unreadable_record_is_unknown(self):
        self.assertEqual(eng.compile_verdict(None, True, TOOLS, None)[0], "unknown")

    def test_record_without_a_compiler_is_unknown(self):
        self.assertEqual(eng.compile_verdict({}, True, TOOLS, None)[0], "unknown")

    def test_missing_tools_is_unknown(self):
        self.assertEqual(eng.compile_verdict({"uam": "u"}, True, None, None)[0], "unknown")

    def test_unreadable_changes_is_unknown(self):
        self.assertEqual(eng.compile_verdict({"uam": "uam-old"}, True, TOOLS, None)[0],
                         "unknown")

    def test_missing_record_after_a_build_is_unknown(self):
        state, text = eng.compile_verdict(None, False, TOOLS, None, started=True)
        self.assertEqual(state, "unknown")
        self.assertIn("records match", text)


class TestOverall(unittest.TestCase):
    def test_new(self):
        self.assertEqual(eng.preflight_state("new", "new", "new"), "new")

    def test_unchanged(self):
        self.assertEqual(eng.preflight_state("unchanged", "unchanged", "unchanged"),
                         "unchanged")

    def test_translator_changed(self):
        self.assertEqual(eng.preflight_state("unchanged", "changed", "unchanged"),
                         "translator_changed")

    def test_compiler_compatible(self):
        self.assertEqual(eng.preflight_state("unchanged", "unchanged", "compatible"),
                         "compiler_compatible")

    def test_compiler_incompatible(self):
        self.assertEqual(eng.preflight_state("unchanged", "unchanged", "incompatible"),
                         "compiler_incompatible")

    def test_extract_changed(self):
        self.assertEqual(eng.preflight_state("changed", "unchanged", "unchanged"),
                         "extract_changed")

    def test_unknown(self):
        self.assertEqual(eng.preflight_state("unknown", "unchanged", "unchanged"),
                         "unknown")


class TestLines(unittest.TestCase):
    def test_all_new(self):
        lines = eng.preflight_lines("new", "new", "new", ("a", "b", "c"))
        self.assertEqual(len(lines), 1)
        self.assertIn("Nothing is built here yet", lines[0])

    def test_all_unchanged(self):
        lines = eng.preflight_lines("unchanged", "unchanged", "unchanged", ("a", "b", "c"))
        self.assertEqual(len(lines), 1)
        self.assertIn("unchanged", lines[0])

    def test_changed_and_kept_says_the_rest_is_reused(self):
        lines = eng.preflight_lines("changed", "unchanged", "unchanged", ("a", "b", "c"))
        self.assertEqual(lines[0], "a")
        self.assertIn("reused", lines[-1])

    def test_only_changed_lines(self):
        lines = eng.preflight_lines("changed", "changed", "incompatible", ("a", "b", "c"))
        self.assertEqual(lines, ["a", "b", "c"])


class TestWorkPaths(unittest.TestCase):
    def test_relative_work_root_is_resolved(self):
        with tempfile.TemporaryDirectory(prefix="o2n preflight ") as tmp:
            old = os.getcwd()
            os.chdir(tmp)
            try:
                with mock.patch.dict(os.environ, {"O2N_WORK": os.path.join("rel", "work")}):
                    self.assertEqual(eng.work_root(), os.path.join(tmp, "rel", "work"))
            finally:
                os.chdir(old)

    def test_tilde_work_root_is_resolved(self):
        with mock.patch.dict(os.environ, {"O2N_WORK": "~/o2n-preflight-test"}):
            self.assertEqual(eng.work_root(),
                             os.path.join(os.path.expanduser("~"), "o2n-preflight-test"))

    def test_unicode_work_root_is_kept(self):
        with tempfile.TemporaryDirectory(prefix="o2n preflight ") as tmp:
            p = os.path.join(tmp, "wörk space")
            with mock.patch.dict(os.environ, {"O2N_WORK": p}):
                self.assertEqual(eng.work_root(), os.path.abspath(p))


class TestShaderPreflight(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2n preflight ")
        root = self.tmp.name
        self.repo = os.path.join(root, "repo")
        self.game = os.path.join(self.repo, "games", "test")
        os.makedirs(self.game)
        with open(os.path.join(self.game, "profile.ini"), "w", encoding="utf-8") as f:
            f.write("name = Test\nversion = 0\n")
        self.dump = os.path.join(root, "dump")
        os.makedirs(os.path.join(self.dump, "exefs"))
        for name in ("main", "main.npdm"):
            with open(os.path.join(self.dump, "exefs", name), "wb") as f:
                f.write(b"x")
        with open(os.path.join(self.game, "local.ini"), "w", encoding="utf-8") as f:
            f.write("exefs = %s\n" % os.path.join(self.dump, "exefs"))
        self.work = os.path.join(root, "work")
        self.env = mock.patch.dict(os.environ, {"O2N_WORK": self.work, "O2N_OUTPUT": ""})
        self.env.start()
        self.old_repo = eng.REPO
        eng.REPO = self.repo
        eng._hashes = None
        self.tools = mock.patch.object(eng, "shader_tools", return_value=dict(TOOLS))
        self.tools.start()
        self.same = mock.patch.object(eng, "same_dump", return_value=True)
        self.same.start()
        self.changes = FakeChanges([[("glsl", re.compile("x"))]])
        fake = types.SimpleNamespace(UamChanges=lambda uam, new_id: self.changes)
        self.shbuild = mock.patch.object(eng, "shbuild_mod", return_value=fake)
        self.shbuild.start()

    def tearDown(self):
        self.shbuild.stop()
        self.same.stop()
        self.tools.stop()
        eng.REPO = self.old_repo
        eng._hashes = None
        self.env.stop()
        self.tmp.cleanup()

    def write(self, rel, text):
        path = os.path.join(self.work, "test", rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)

    def test_new_work_uses_the_resolved_work_folder(self):
        data = eng.shader_preflight("test")
        self.assertEqual(data["state"], "new")
        self.assertEqual(data["work"], os.path.join(self.work, "test"))
        self.assertEqual(data["work_root"], os.path.abspath(self.work))
        self.assertEqual(data["pack_target"],
                         os.path.join(self.work, "test", "shaders.pack"))
        self.assertFalse(data["work_exists"])
        self.assertEqual(data["game"]["name"], "Test")
        self.assertIn("Nothing is built here yet", data["lines"][0])

    def test_unchanged_records_continue(self):
        self.write(os.path.join("extract", "stamp.json"),
                   json.dumps({"dump": {}, "extractor": "extract-new"}))
        self.write(os.path.join("extract", "summary.txt"), "")
        self.write(os.path.join("extract", "shaders.tsv"), "key\n")
        self.write(os.path.join("build", "tools.json"),
                   json.dumps({"xlate": "xlate-new", "uam": "uam-new"}))
        data = eng.shader_preflight("test")
        self.assertEqual(data["state"], "unchanged")
        self.assertTrue(data["work_exists"])
        self.assertEqual(data["extract"]["state"], "unchanged")
        self.assertEqual(data["translate"]["state"], "unchanged")
        self.assertEqual(data["compile"]["state"], "unchanged")
        self.assertIn("unchanged", data["lines"][0])

    def test_changed_translator_is_reported(self):
        self.write(os.path.join("extract", "stamp.json"),
                   json.dumps({"dump": {}, "extractor": "extract-new"}))
        self.write(os.path.join("extract", "summary.txt"), "")
        self.write(os.path.join("extract", "shaders.tsv"), "key\n")
        self.write(os.path.join("build", "tools.json"),
                   json.dumps({"xlate": "xlate-old", "uam": "uam-new"}))
        data = eng.shader_preflight("test")
        self.assertEqual(data["state"], "translator_changed")
        self.assertEqual(data["translate"]["state"], "changed")
        self.assertIn("translator changed", data["translate"]["text"])
        self.assertTrue(any("translated again" in line for line in data["lines"]))

    def test_compatible_compiler_is_reported(self):
        self.write(os.path.join("build", "tools.json"),
                   json.dumps({"xlate": "xlate-new", "uam": "uam-old",
                               "uam_id": "id-old"}))
        data = eng.shader_preflight("test")
        self.assertEqual(data["state"], "compiler_compatible")
        self.assertEqual(data["compile"]["state"], "compatible")
        self.assertTrue(any("only the shaders" in line for line in data["lines"]))

    def test_incompatible_compiler_is_reported(self):
        self.changes = FakeChanges(None)
        self.write(os.path.join("build", "tools.json"),
                   json.dumps({"xlate": "xlate-new", "uam": "uam-old"}))
        data = eng.shader_preflight("test")
        self.assertEqual(data["state"], "compiler_incompatible")
        self.assertEqual(data["compile"]["state"], "incompatible")
        self.assertTrue(any("every shader" in line for line in data["lines"]))

    def test_unreadable_record_is_unknown(self):
        self.write(os.path.join("build", "tools.json"), "{ not json")
        data = eng.shader_preflight("test")
        self.assertEqual(data["state"], "unknown")
        self.assertEqual(data["translate"]["state"], "unknown")
        self.assertEqual(data["compile"]["state"], "unknown")

    def test_no_dump_says_so(self):
        with open(os.path.join(self.game, "local.ini"), "w", encoding="utf-8") as f:
            f.write("exefs =\n")
        data = eng.shader_preflight("test")
        self.assertEqual(data["extract"]["state"], "new")
        self.assertIn("dump", data["extract"]["text"])


if __name__ == "__main__":
    unittest.main()
