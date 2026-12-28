@echo off
rem Builds Notepad++-inline-images-setup.exe around the MinGW build of Notepad++ (build it first in PowerEditor\gcc).
setlocal
cd /d "%~dp0"
copy /y "..\PowerEditor\gcc\bin.gcc.x86_64\notepad++.exe" payload.exe >nul || exit /b 1
copy /y "..\PowerEditor\src\icons\npp.ico" npp.ico >nul || exit /b 1
windres --codepage=65001 setup.rc -O coff -o setup.res || exit /b 1
g++ -std=c++20 -O2 -Wall -Wextra -municode -mwindows -static -s -o Notepad++-inline-images-setup.exe setup.cpp setup.res -ladvapi32 -lshell32 || exit /b 1
del setup.res payload.exe npp.ico
echo Built %~dp0Notepad++-inline-images-setup.exe
