@echo off
rem Double-click to build. Needs devkitPro from https://devkitpro.org/wiki/Getting_Started
set SH=C:\devkitPro\msys2\usr\bin\bash.exe
if not exist "%SH%" (
  echo devkitPro was not found in C:\devkitPro.
  echo Install it first: https://devkitpro.org/wiki/Getting_Started
  pause
  exit /b 1
)
set CHERE_INVOKING=1
cd /d "%~dp0"
"%SH%" -lc "pacman -Sy --needed --noconfirm 3ds-dev git python cmake make && python build.py"
if errorlevel 1 (echo. & echo The build failed. The lines above say why.) else (echo. & echo Done: out\parasite-eve.3dsx)
pause
