@echo off
REM Build KeyMouse Counter with MinGW-w64 (https://www.mingw-w64.org/)
set CXX=x86_64-w64-mingw32-g++
%CXX% -O2 -std=c++17 -DUNICODE -D_UNICODE -mwindows -o KeyMouseCounter.exe src\main.cpp src\ui.cpp src\overlay.cpp src\storage.cpp src\tracker.cpp src\hud.cpp src\updater.cpp -lgdiplus -lgdi32 -luser32 -lshell32 -ldwmapi -lcomctl32 -lwinmm -lshlwapi -lole32 -lwinhttp -lcomdlg32
if %errorlevel%==0 (echo Build OK: KeyMouseCounter.exe) else (echo Build FAILED)
pause
