@echo off
rem First setup on Windows: builds everything (the desktop app, the shader
rem tools, hacBrewPack, the USB MTP helper) into external\ and
rem build\gui-win\, and writes .env from .env.example. devkitPro is not
rem needed: the runtime and the settings app come with a release's prebuilt
rem tools (--switch-tools builds them from a devkitPro installation).
rem Only git and Python 3 must be on the PATH.
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo bootstrap: Python 3 is required on the PATH.
    exit /b 1
)
%PY% "%~dp0build-windows.py" --all --skip-switch-runtime %* || exit /b 1
if not exist "%~dp0..\.env" copy "%~dp0..\.env.example" "%~dp0..\.env" >nul
echo bootstrap: edit .env, then start build\gui\Ounce2NX.exe
