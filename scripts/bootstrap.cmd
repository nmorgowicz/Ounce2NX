@echo off
rem First setup on Windows: fetches the dependencies (borealis with the o2n
rem patch, portable-file-dialogs, the IBM Plex fonts), then builds the
rem desktop app, the shader tools and hacBrewPack. Writes .env from
rem .env.example. devkitPro is not needed: the runtime and the settings app
rem come with a release's prebuilt tools (the app downloads them).
rem What the PATH needs: git, cmake, ninja, a MinGW gcc and a make
rem (mingw32-make or gmake), and the .NET 10 SDK.
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo bootstrap: Python 3 is required on the PATH.
    exit /b 1
)
%PY% "%~dp0build-windows.py" all %* || exit /b 1
if not exist "%~dp0..\.env" copy "%~dp0..\.env.example" "%~dp0..\.env" >nul
echo bootstrap: edit .env, then start build\gui-win\src\Release\ounce2nx-gui.exe
