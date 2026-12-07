@echo off
rem Builds the desktop app into build\gui-win\ (ounce2nx-gui.exe and its
rem resources). Needs git, cmake and Python 3 on the PATH; the Visual Studio
rem 2022 Build Tools with the C++ workload.
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo build-gui: Python 3 is required on the PATH.
    exit /b 1
)
%PY% "%~dp0build-windows.py" deps || exit /b 1
%PY% "%~dp0build-windows.py" gui %* || exit /b 1
