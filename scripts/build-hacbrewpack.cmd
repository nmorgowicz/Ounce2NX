@echo off
rem Builds external\bin\hacbrewpack.exe: hacBrewPack (GPL-2.0) at a pinned
rem commit against Mbed TLS 2.16.12. Everything the build needs is fetched
rem into this repository.
setlocal
set "PY="
where python >nul 2>nul && set "PY=python"
if not defined PY where py >nul 2>nul && set "PY=py -3"
if not defined PY (
    echo build-hacbrewpack: Python 3 is required on the PATH.
    exit /b 1
)
%PY% "%~dp0build-windows.py" --hacbrewpack %* || exit /b 1
