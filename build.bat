@echo off
setlocal
rem Build spectrum analyzer. x86_64-w64-mingw32-gcc must be available in PATH.
set "CC=x86_64-w64-mingw32-gcc"
set "WINDRES=x86_64-w64-mingw32-windres"
where %WINDRES% >nul 2>nul || set "WINDRES=windres"

rem Embed the multi-size application icon first.
%WINDRES% -O coff -i spectrum.rc -o spectrum_res.o
if errorlevel 1 goto build_failed

%CC% spectrum.c spectrum_res.o -O2 -static -mwindows -lgdi32 -lwinmm -lole32 -o spectrum.exe
if errorlevel 1 goto build_failed

del /q spectrum_res.o
echo Build OK: spectrum.exe
exit /b 0

:build_failed
if exist spectrum_res.o del /q spectrum_res.o
echo Build FAILED: spectrum.exe
exit /b 1
