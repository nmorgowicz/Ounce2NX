#!/usr/bin/env python3
"""Verify a portable Ounce2NX-windows-x86_64.zip bundle in an isolated
environment (no system Python, .NET, devkitPro, or MinGW on PATH) and verify
zero writes escape to %APPDATA% / %LOCALAPPDATA% / %TEMP%.

usage: python scripts/test-win-bundle.py <Ounce2NX-windows-x86_64.zip> [--no-gui]
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def fail(msg):
    sys.exit("test-win-bundle: FAIL: " + msg)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bundle_zip")
    ap.add_argument("--no-gui", action="store_true", help="skip launching Ounce2NX.exe (headless CI)")
    a = ap.parse_args()

    zip_path = os.path.abspath(a.bundle_zip)
    if not os.path.isfile(zip_path):
        fail(f"{zip_path} does not exist")

    tmp_base = os.path.join(ROOT, ".tmp")
    os.makedirs(tmp_base, exist_ok=True)
    work = tempfile.mkdtemp(prefix="test-win-bundle-", dir=tmp_base)
    try:
        with zipfile.ZipFile(zip_path) as zf:
            zf.extractall(work)
        app = os.path.join(work, "Ounce2NX-windows-x86_64")
        if not os.path.isdir(app):
            fail("zip did not unpack Ounce2NX-windows-x86_64/")

        # 1. Required files and licences.
        lic = os.path.join("resources", "licenses")
        required = [
            "Ounce2NX.exe",
            "portable.txt",
            os.path.join("engine", "o2n_fetch.py"),
            os.path.join("python", "python.exe"),
            os.path.join("checkout", "tools", "engine", "o2n_engine.py"),
            os.path.join("checkout", "build", "o2n-game.nso"),
            os.path.join("checkout", "build", "Ounce2NX.nro"),
            os.path.join("checkout", "external", "bin", "o2n-uam.exe"),
            os.path.join("checkout", "external", "bin", "hacbrewpack.exe"),
            os.path.join("checkout", "external", "bin", "npdmtool.exe"),
            os.path.join("checkout", "external", "bin", "nacptool.exe"),
            os.path.join("checkout", "external", "bin", "o2n-mtp.exe"),
            os.path.join("checkout", "external", "xlate", "o2n_xlate.exe"),
            os.path.join(lic, "README.txt"),
            os.path.join(lic, "Ounce2NX.txt"),
            os.path.join(lic, "borealis-NOTICE.txt"),
            os.path.join(lic, "SDL2.txt"),
            os.path.join(lic, "python", "LICENSE.cpython.txt"),
            os.path.join(lic, "python", "LICENSE.openssl-3.txt"),
            os.path.join(lic, "lz4-library.txt"),
        ]
        for rel in required:
            if not os.path.isfile(os.path.join(app, rel)):
                fail(f"missing {rel}")
        if not glob.glob(os.path.join(app, "source", "hacbrewpack-source-*.zip")):
            fail("missing source/hacbrewpack-source-*.zip")
        for f in ("README.txt", "libnx.txt", "newlib.txt", "libvpx-PATENTS.txt",
                  "hacBrewPack.txt", "mbedtls.txt", "uam.txt", "switch-tools.txt",
                  "Ryujinx.txt", "MsgPack-Cli.txt", "dotnet.txt"):
            if not os.path.isfile(os.path.join(app, "checkout", "build", "licenses", f)):
                fail(f"missing checkout/build/licenses/{f}")

        # 2. Bundled Python has no tkinter/Tcl/Tk.
        for dp, _, fns in os.walk(os.path.join(app, "python")):
            for fn in fns:
                low = fn.lower()
                if low.startswith(("_tkinter", "tcl", "tk")) and low.endswith((".pyd", ".dll")):
                    fail(f"bundled Python still holds {fn}")

        # 3. PE import check on GUI and all toolkit binaries.
        pe_files = [os.path.join(app, "Ounce2NX.exe")]
        pe_files += glob.glob(os.path.join(app, "checkout", "external", "bin", "*.exe"))
        pe_files += glob.glob(os.path.join(app, "checkout", "external", "xlate", "*.exe"))
        pe_files += glob.glob(os.path.join(app, "checkout", "external", "xlate", "*.dll"))
        r = subprocess.run(
            [sys.executable, "-I", os.path.join(ROOT, "scripts", "build-toolkit.py"), "--check", *pe_files],
            capture_output=True, text=True,
        )
        if r.returncode != 0:
            fail("PE import check failed:\n" + r.stdout + r.stderr)
        print("  pe-check:  ok (%d binaries)" % len(pe_files))

        # 4. Isolated environment: stripped PATH + canary APPDATA/LOCALAPPDATA.
        canary = os.path.join(work, "canary")
        os.makedirs(canary, exist_ok=True)
        iso_env = {
            "SYSTEMROOT": os.environ.get("SYSTEMROOT", r"C:\Windows"),
            "WINDIR": os.environ.get("WINDIR", r"C:\Windows"),
            "COMSPEC": os.environ.get("COMSPEC", r"C:\Windows\System32\cmd.exe"),
            "PATH": r"C:\Windows\System32;C:\Windows",
            "USERPROFILE": canary,
            "APPDATA": os.path.join(canary, "AppData", "Roaming"),
            "LOCALAPPDATA": os.path.join(canary, "AppData", "Local"),
            "TEMP": os.path.join(work, "iso-tmp"),
            "TMP": os.path.join(work, "iso-tmp"),
        }
        os.makedirs(iso_env["TEMP"], exist_ok=True)
        py = os.path.join(app, "python", "python.exe")
        co = os.path.join(app, "checkout")

        # 5. Doctor check under isolated environment.
        doc = subprocess.run(
            [py, "-I", "-X", "utf8", os.path.join(co, "tools", "engine", "o2n_engine.py"),
             "--repo", co, "doctor"],
            env=iso_env, capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
        checks = {}
        for line in doc.stdout.splitlines():
            try:
                d = json.loads(line)
            except ValueError:
                continue
            if d.get("t") == "result":
                checks = {c["id"]: c for c in d["data"]["checks"]}
        need = ("python", "runtime", "settings_app", "hacbrewpack", "switch_tools",
                "shader_tools", "shader_python", "usb")
        bad = [f"{n}: {checks.get(n, {}).get('status')} ({checks.get(n, {}).get('detail')})"
               for n in need if checks.get(n, {}).get("status") != "ok"]
        dn = checks.get("dotnet", {})
        if dn.get("status") != "ok" or dn.get("detail") != "bundled":
            bad.append(f"dotnet: {dn.get('status')} ({dn.get('detail')}), not bundled")
        for n in sorted(checks):
            print("  %-14s %-8s %s" % (n, checks[n]["status"], checks[n].get("detail", "")[:80]))
        if bad:
            fail("doctor not ready: " + "; ".join(bad))

        # 6. Extractor packages, xlate selftest, uam compute shader compile, o2n-mtp storages.
        r = subprocess.run(
            [py, "-I", "-c",
             "import lz4.block\ntry:\n from compression import zstd\nexcept ImportError:\n from backports import zstd"],
            env=iso_env, capture_output=True, text=True,
        )
        if r.returncode != 0:
            fail("extractor packages failed: " + r.stderr)

        r = subprocess.run([os.path.join(co, "external", "xlate", "o2n_xlate.exe"), "selftest"],
                           env=iso_env, capture_output=True, text=True)
        if r.returncode != 0:
            fail("o2n_xlate.exe selftest failed: " + r.stdout + r.stderr)
        print("  xlate:     selftest ok")

        comp_src = os.path.join(work, "t.comp")
        comp_out = os.path.join(work, "t.dksh")
        with open(comp_src, "w", encoding="utf-8") as f:
            f.write(
                "#version 460\n"
                "layout(local_size_x = 64) in;\n"
                "layout(std430, binding = 0) buffer B { float v[]; };\n"
                "void main() { v[gl_GlobalInvocationID.x] *= 2.0; }\n"
            )
        r = subprocess.run(
            [os.path.join(co, "external", "bin", "o2n-uam.exe"), "-s", "comp", "-o", comp_out, comp_src],
            env=iso_env, capture_output=True, text=True,
        )
        if r.returncode != 0 or not os.path.isfile(comp_out) or os.path.getsize(comp_out) == 0:
            fail("o2n-uam.exe failed: " + r.stdout + r.stderr)
        changes_path = os.path.join(co, "tools", "shaders", "uam", "changes.json")
        if not os.path.isfile(changes_path):
            fail("bundled checkout is missing tools/shaders/uam/changes.json")
        want_id = json.load(open(changes_path, encoding="utf-8"))["changes"][-1]["id"]
        r_id = subprocess.run(
            [os.path.join(co, "external", "bin", "o2n-uam.exe"), "--o2n-id"],
            env=iso_env, capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
        got_id = r_id.stdout.strip() if r_id.returncode == 0 else ""
        if got_id != want_id:
            fail(f"o2n-uam.exe --o2n-id printed '{got_id}', changes.json newest is '{want_id}'")
        print("  uam:       compute shader compiled (%d bytes, id %s)" % (os.path.getsize(comp_out), got_id))

        r = subprocess.run([os.path.join(co, "external", "bin", "o2n-mtp.exe"), "storages"],
                           env=iso_env, capture_output=True, text=True)
        if r.returncode != 0:
            fail("o2n-mtp.exe storages failed: " + r.stderr)
        print("  mtp:       o2n-mtp.exe storages ok")

        # 7. GUI launch + portable isolation + folder relocation test.
        if not a.no_gui:
            script_path = os.path.join(work, "smoke.txt")
            with open(script_path, "w", encoding="utf-8") as f:
                f.write("wait 500\nquit\n")
            gui_env = dict(iso_env, O2N_UI_SCRIPT=script_path)
            r = subprocess.run([os.path.join(app, "Ounce2NX.exe")], env=gui_env,
                               capture_output=True, text=True, timeout=30)
            if r.returncode != 0:
                fail(f"Ounce2NX.exe exited {r.returncode}: {r.stdout} {r.stderr}")
            ini = os.path.join(app, "data", "desktop.ini")
            if not os.path.isfile(ini):
                fail("Ounce2NX.exe did not create portable data/desktop.ini")
            if os.path.exists(os.path.join(canary, "AppData")):
                fail("Ounce2NX.exe wrote into canary AppData despite portable.txt")
            # Relocate portable folder to a path with spaces and '!' and relaunch.
            moved = os.path.join(work, "Moved ! App Dir")
            shutil.move(app, moved)
            r2 = subprocess.run([os.path.join(moved, "Ounce2NX.exe")], env=gui_env,
                                capture_output=True, text=True, timeout=30)
            if r2.returncode != 0:
                fail(f"relocated Ounce2NX.exe exited {r2.returncode}")
            ini2 = open(os.path.join(moved, "data", "desktop.ini"), encoding="utf-8").read()
            expected_co = os.path.join(moved, "checkout")
            if expected_co not in ini2:
                fail(f"relocated desktop.ini did not update repo to {expected_co}:\n{ini2}")
            print("  gui:       launch + portable isolation + relocation ok")

        print("test-win-bundle: PASS")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
