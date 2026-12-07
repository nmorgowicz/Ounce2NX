@echo off
rem Builds the offline shader tools under external\:
rem   external\bin\o2n-uam.exe    the shader compiler (needs a MinGW gcc on
rem                               the PATH: Strawberry Perl's C toolchain has
rem                               one)
rem   external\xlate\             the shader translator with its own .NET
rem                               runtime (needs the .NET 10 SDK)
rem   external\shader-venv\       the extractor's Python
rem Needs git and ninja on the PATH too. meson, mako and WinFlexBison are
rem fetched into external\.
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo build-shader-tools: Python 3 is required on the PATH.
    exit /b 1
)
%PY% "%~dp0build-windows.py" shader-tools %* || exit /b 1
