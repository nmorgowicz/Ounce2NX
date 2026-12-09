import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "host"))
sys.path.insert(0, os.path.join(ROOT, "tools", "shaders"))
sys.path.insert(0, os.path.join(ROOT, "tools", "engine"))

import o2n_engine
import o2n_shbuild
import o2n_shpack


class TestWindowsCompat(unittest.TestCase):
    def test_shpack_split_pair_windows_drive_letters_and_unicode(self):
        dk, meta = o2n_shpack.split_pair(
            r"D:\!Projects\Ounce2NX\work\Pokémon\dksh:D:\!Projects\Ounce2NX\work\Pokémon\glsl"
        )
        self.assertEqual(dk, r"D:\!Projects\Ounce2NX\work\Pokémon\dksh")
        self.assertEqual(meta, r"D:\!Projects\Ounce2NX\work\Pokémon\glsl")

    def test_shpack_split_pair_posix_and_relative(self):
        self.assertEqual(
            o2n_shpack.split_pair("/tmp/a/dksh:/tmp/a/glsl"),
            ("/tmp/a/dksh", "/tmp/a/glsl"),
        )
        self.assertEqual(
            o2n_shpack.split_pair("work/dksh:work/glsl"),
            ("work/dksh", "work/glsl"),
        )

    def test_shbuild_crash_returncode_windows(self):
        self.assertTrue(o2n_shbuild.is_crash_returncode(-1, is_nt=True))
        self.assertTrue(o2n_shbuild.is_crash_returncode(0xC0000005, is_nt=True))
        self.assertFalse(o2n_shbuild.is_crash_returncode(0, is_nt=True))
        self.assertFalse(o2n_shbuild.is_crash_returncode(1, is_nt=True))
        self.assertFalse(o2n_shbuild.is_crash_returncode(0xC0000005, is_nt=False))

    def test_shbuild_free_memory_nonzero_on_windows(self):
        if os.name == "nt":
            self.assertGreater(o2n_shbuild.free_memory(), 0)

    def test_shbuild_default_uam_has_exe_on_nt(self):
        p = o2n_shbuild.default_uam_path(is_nt=True)
        self.assertTrue(p.endswith("o2n-uam.exe"))

    def test_engine_write_job_retries_permission_error(self):
        os.makedirs(os.path.join(ROOT, ".tmp"), exist_ok=True)
        d = tempfile.mkdtemp(dir=os.path.join(ROOT, ".tmp"))
        try:
            real_replace = os.replace
            calls = {"n": 0}

            def flaky_replace(src, dst):
                calls["n"] += 1
                if calls["n"] < 3:
                    raise PermissionError("file in use")
                return real_replace(src, dst)

            with mock.patch.object(o2n_engine, "job_dir", return_value=d), mock.patch.object(
                os, "replace", side_effect=flaky_replace
            ):
                res = o2n_engine.write_job("dummy", state="running")
            self.assertEqual(res["state"], "running")
            self.assertEqual(calls["n"], 3)
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def test_engine_card_tmpdir_prefers_work_root(self):
        work = os.path.join(ROOT, ".tmp", "work-card-test")
        try:
            with mock.patch.dict(os.environ, {"O2N_WORK": work}):
                td = o2n_engine.card_tmpdir()
                self.assertTrue(td.startswith(os.path.abspath(work)))
                self.assertTrue(os.path.isdir(td))
        finally:
            shutil.rmtree(work, ignore_errors=True)


    def test_engine_scan_dump_accepts_merged_update_in_base(self):
        os.makedirs(os.path.join(ROOT, ".tmp"), exist_ok=True)
        d = tempfile.mkdtemp(dir=os.path.join(ROOT, ".tmp"))
        try:
            exefs = os.path.join(d, "base", "exefs")
            romfs = os.path.join(d, "base", "romfs")
            os.makedirs(exefs)
            os.makedirs(romfs)
            with open(os.path.join(exefs, "main.npdm"), "wb") as f:
                f.write(b"META")
            info = {"folder": "pokopia", "versions": [655360], "version": 655360,
                    "several_versions": False, "local": {}}
            with mock.patch.object(o2n_engine, "exefs_check", return_value=(True, "ok")):
                _root, cands, _named = o2n_engine.scan_dump(info, d)
            self.assertEqual(len(cands), 1)
            self.assertTrue(cands[0]["ok"])
            self.assertEqual(cands[0]["version"], 655360)
        finally:
            shutil.rmtree(d, ignore_errors=True)

    def test_engine_cmd_build_nsp_works_without_os_sync(self):
        os.makedirs(os.path.join(ROOT, ".tmp"), exist_ok=True)
        fake_nsp = os.path.join(ROOT, ".tmp", "fake_title.nsp")
        with open(fake_nsp, "wb") as f:
            f.write(b"PFS0")
        try:
            fake_pg = mock.Mock()
            info = {"folder": "pokopia", "movie_pack_required": False}
            with mock.patch.object(o2n_engine, "profile_dir", return_value="games/pokopia"), \
                 mock.patch.object(o2n_engine, "check_output"), \
                 mock.patch.object(o2n_engine, "game_info", return_value=info), \
                 mock.patch.object(o2n_engine, "refuse_wrong_dump"), \
                 mock.patch.object(o2n_engine, "emit"), \
                 mock.patch.object(o2n_engine, "script", return_value=fake_pg), \
                 mock.patch.object(o2n_engine, "nsp_path", return_value=fake_nsp):
                res = o2n_engine.cmd_build_nsp(["pokopia"])
            self.assertEqual(res["nsp"], fake_nsp)
            self.assertEqual(res["size"], 4)
        finally:
            if os.path.exists(fake_nsp):
                os.remove(fake_nsp)

    def test_pack_game_version_from_exefs_windows_backslashes(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location("pack_game", os.path.join(ROOT, "scripts", "pack-game.py"))
        pg = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(pg)
        self.assertEqual(pg.version_from_exefs(r"E:\sw2\Game\updates\655360\exefs"), 655360)
        self.assertEqual(pg.version_from_exefs("/mnt/game/updates/131072/exefs/"), 131072)
        self.assertEqual(pg.version_from_exefs(r"E:\sw2\Game\base\exefs"), 0)

    def test_engine_and_shbuild_pass_utf8_to_child_python(self):
        with open(os.path.join(ROOT, "tools", "engine", "o2n_engine.py"), encoding="utf-8") as f:
            eng_src = f.read()
        self.assertNotIn('[sys.executable, "-I", os.path.join(SCRIPTS, "pack-game.py")', eng_src)
        self.assertNotIn('[vpy, "-I", extract,', eng_src)
        self.assertNotIn('[sys.executable, "-I", build,', eng_src)
        with open(os.path.join(ROOT, "tools", "shaders", "o2n_shbuild.py"), encoding="utf-8") as f:
            sh_src = f.read()
        self.assertNotIn('[sys.executable, "-I", SHPACK]', sh_src)

    def test_engine_uam_changed_resolves_windows_exe(self):
        import importlib.util
        import types
        from unittest import mock
        spec = importlib.util.spec_from_file_location("o2n_engine", os.path.join(ROOT, "tools", "engine", "o2n_engine.py"))
        eng = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(eng)
        with tempfile.TemporaryDirectory() as td:
            uam_exe = os.path.join(td, "external", "bin", "o2n-uam.exe")
            os.makedirs(os.path.dirname(uam_exe), exist_ok=True)
            with open(uam_exe, "wb") as f:
                f.write(b"MZ")
            seen = []
            fake_sb = types.SimpleNamespace(
                uam_reaches=lambda uam, old, old_id: (seen.append((uam, old, old_id)), True)[1]
            )
            with mock.patch.object(eng, "REPO", td), \
                    mock.patch.object(eng, "shbuild_mod", return_value=fake_sb):
                self.assertTrue(eng.uam_changed("pokopia", {"uam": "0123456789abcdef"}))
            self.assertEqual(seen, [(uam_exe, "0123456789abcdef", None)])

    def test_uam_stamp_matches_changes_json_newest_id(self):
        import importlib.util
        import json
        spec = importlib.util.spec_from_file_location("build_windows", os.path.join(ROOT, "scripts", "build-windows.py"))
        bw = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bw)
        patch = os.path.join(ROOT, "tools", "shaders", "uam", "o2n-uam.patch")
        got = bw.stamp_of(bw.UAM_COMMIT, [patch])
        with open(os.path.join(ROOT, "tools", "shaders", "uam", "changes.json"), encoding="utf-8") as f:
            want = json.load(f)["changes"][-1]["id"]
        self.assertEqual(got, want)

    def test_shbuild_uam_source_id_uses_popen_kwargs(self):
        import types
        captured = {}
        def fake_run(cmd, **kw):
            captured["cmd"] = cmd
            captured["kw"] = kw
            return types.SimpleNamespace(returncode=0, stdout="6f5c8745a605bd60\n")
        with mock.patch.object(o2n_shbuild.subprocess, "run", side_effect=fake_run):
            self.assertEqual(o2n_shbuild.uam_source_id("o2n-uam.exe"), "6f5c8745a605bd60")
        self.assertEqual(captured["kw"].get("encoding"), "utf-8")
        if os.name == "nt":
            self.assertEqual(captured["kw"].get("creationflags"), o2n_shbuild.subprocess.CREATE_NO_WINDOW)


if __name__ == "__main__":
    unittest.main()
