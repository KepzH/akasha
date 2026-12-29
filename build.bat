@echo off
setlocal
cd /d "%~dp0"

set "KIT=C:\Program Files (x86)\Windows Kits"
set "VER=10.0.26100.0"

where cl >nul 2>nul
if errorlevel 1 goto no_cl
if not exist "%KIT%\Lib\%VER%\ucrt\x64\ucrt.lib" goto no_ucrt

set "PATH=%KIT%\bin\%VER%\x64;%PATH%"
set "INCLUDE=%KIT%\Include\%VER%\ucrt;%KIT%\Include\%VER%\um;%KIT%\Include\%VER%\shared;%KIT%\Include\%VER%\winrt;%KIT%\Include\%VER%\cppwinrt;%INCLUDE%"
set "LIB=%KIT%\Lib\%VER%\ucrt\x64;%KIT%\Lib\%VER%\um\x64;%LIB%"

taskkill /im MyIsland.exe /f >nul 2>nul
if exist build-x64 rmdir /s /q build-x64
cmake -S . -B build-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1
cmake --build build-x64
if errorlevel 1 exit /b 1
start "" "build-x64\MyIsland.exe"
exit /b 0

:no_cl
echo cl tidak ketemu. Jalankan dari "x64 Native Tools Command Prompt for VS".
exit /b 1

:no_ucrt
echo ucrt.lib tidak ketemu di lokasi SDK. Kirim pesan ini ke chat.
exit /b 1