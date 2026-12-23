@echo off
rem Build build\nastran.exe. Run from an MSYS2 UCRT64 installation in PATH, e.g.
rem   set PATH=C:\msys64\ucrt64\bin;%PATH%
cd /d "%~dp0"
cmake -S . -B build -G Ninja %* || exit /b 1
cmake --build build || exit /b 1
build\nastran.exe --version
