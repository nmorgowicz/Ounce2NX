@echo off
rem Checks that each game profile's cave code (games/*/asm/*.s, and the
rem versions' under games/*/versions/*/asm/) still matches the .ini files
rem generated from it. Needs devkitA64's aarch64-none-elf-as: set DEVKITPRO
rem or install devkitPro for Windows (default C:\devkitPro).
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo check-cave: Python 3 is required on the PATH.
    exit /b 1
)
%PY% -I "%~dp0o2n_cave.py" --check %* || exit /b 1
