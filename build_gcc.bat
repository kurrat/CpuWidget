@echo off
setlocal EnableExtensions
REM ===========================================================================
REM  Build CpuWidget and CpuWidgetAgent (MinGW-w64 / UCRT64, GCC) as standalone exes.
REM  Output: build\mingw-x64\bin\CpuWidget.exe and CpuWidgetAgent.exe
REM
REM  A running CpuWidget locks its exe: exit it (tray menu > Exit) first,
REM  or the link step fails with "Permission denied".
REM ===========================================================================

set "MSYS_BIN=C:\msys64\ucrt64\bin"
if not exist "%MSYS_BIN%\g++.exe" (
  echo ERROR: MinGW-w64 UCRT64 toolchain not found at "%MSYS_BIN%".
  echo Install MSYS2 + mingw-w64-ucrt-x86_64-{gcc,cmake,ninja} or edit MSYS_BIN.
  exit /b 1
)
set "PATH=%MSYS_BIN%;%PATH%"

REM Run from this script's own folder so the relative build dir resolves.
pushd "%~dp0"

echo === Configuring (CMake preset: mingw-x64) ===
cmake --preset mingw-x64
if errorlevel 1 (
  echo.
  echo CONFIGURE FAILED.
  popd & exit /b 1
)

echo.
echo === Building CpuWidget and CpuWidgetAgent ===
cmake --build build/mingw-x64
if errorlevel 1 (
  echo.
  echo BUILD FAILED. If the linker reports "Permission denied", exit the running CpuWidget.
  popd & exit /b 1
)

echo.
echo === SUCCESS: build\mingw-x64\bin\CpuWidget.exe and CpuWidgetAgent.exe ===

popd
endlocal
exit /b 0
