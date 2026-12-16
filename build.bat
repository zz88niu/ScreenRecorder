@echo off
chcp 65001 >nul
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist build mkdir build

cl /nologo /std:c++17 /utf-8 /EHsc /O2 /DUNICODE /D_UNICODE /DWIN32 /D_WINDOWS ^
   src\config.cpp src\audio.cpp src\region.cpp src\recorder.cpp src\gif_export.cpp src\update.cpp src\main.cpp ^
   /Fo:build\ /Fe:build\ScreenRecorder.exe ^
   /link ole32.lib user32.lib gdi32.lib comctl32.lib shell32.lib advapi32.lib comdlg32.lib urlmon.lib

if %errorlevel%==0 (
    echo.
    echo [OK] build\ScreenRecorder.exe
) else (
    echo.
    echo [FAIL] compile error
)
endlocal
