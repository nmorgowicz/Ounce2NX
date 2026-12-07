@echo off
rem Builds the offline shader tools under external\:
rem   external\bin\o2n-uam.exe    the shader compiler
rem   external\xlate\             the shader translator with its own .NET
rem                               runtime
rem   external\shader-venv\       the extractor's Python
rem Everything the build needs is fetched into this repository.
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo build-shader-tools: Python 3 is required on the PATH.
    exit /b 1
)
%PY% "%~dp0build-windows.py" --uam --xlate %* || exit /b 1
