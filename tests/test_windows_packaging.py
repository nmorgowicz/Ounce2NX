import importlib.util
import os
import sys
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_script(name, filename):
    spec = importlib.util.spec_from_file_location(name, os.path.join(ROOT, "scripts", filename))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


bt = load_script("build_toolkit", "build-toolkit.py")
cl = load_script("collect_licenses", "collect-licenses.py")


class TestWindowsPackaging(unittest.TestCase):
    def test_pe_imports_reads_real_windows_exe(self):
        if os.name == "nt":
            imps = bt.pe_imports(sys.executable)
            lower = {i.lower() for i in imps}
            self.assertIn("kernel32.dll", lower)

    def test_check_win_libs_rejects_msys_and_unbundled_dll(self):
        with mock.patch.object(bt, "pe_imports", return_value=["KERNEL32.dll", "msys-2.0.dll"]):
            with self.assertRaises(SystemExit) as ctx:
                bt.check_win_libs([("external/bin/o2n-uam.exe", __file__)])
            self.assertIn("msys-2.0.dll", str(ctx.exception))

    def test_check_win_libs_allows_system_and_beside_dlls(self):
        with mock.patch.object(
            bt,
            "pe_imports",
            return_value=["KERNEL32.dll", "ole32.dll", "api-ms-win-crt-runtime-l1-1-0.dll"],
        ):
            bt.check_win_libs([("external/bin/o2n-mtp.exe", __file__)])

    def test_collect_licenses_has_winbundle_and_windows_dotnet_dlls(self):
        self.assertIn("winbundle", cl.BUILDS)
        for dll in (
            "coreclr.dll",
            "clrjit.dll",
            "hostfxr.dll",
            "api-ms-win-core-heap-l1-1-0.dll",
            "ucrtbase.dll",
            "clretwrc.dll",
        ):
            self.assertRegex(dll, cl.XLATE_DOTNET)


if __name__ == "__main__":
    unittest.main()
