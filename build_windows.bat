@echo off
setlocal
cd /d "%~dp0"

REM Prefer 64-bit MinGW-w64 if installed in C:\mingw64\bin (avoids 32-bit C:\MinGW\bin conflicts)
if exist "C:\mingw64\bin\cmake.exe" (
    set "PATH=C:\mingw64\bin;%PATH%"
)

where cmake >nul 2>nul
if errorlevel 1 (
    echo [ERROR] CMake not found in PATH. Install CMake + MinGW-w64 ^(C:\mingw64\bin^) or Visual Studio Build Tools.
    exit /b 1
)

set "BUILD_DIR=build\win"
set "CMAKE_EXTRA_ARGS="

if exist "C:\mingw64\bin\ninja.exe" if exist "C:\mingw64\bin\g++.exe" (
    set "CMAKE_EXTRA_ARGS=-G Ninja -DCMAKE_MAKE_PROGRAM=C:/mingw64/bin/ninja.exe -DCMAKE_CXX_COMPILER=C:/mingw64/bin/g++.exe -DCMAKE_RC_COMPILER=C:/mingw64/bin/windres.exe"
)

echo Configuring Audio-Muxora for Windows ^(WASAPI + WebView2 standalone app^)...
cmake -S . -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=Release %CMAKE_EXTRA_ARGS%
if errorlevel 1 exit /b 1

echo Building...
cmake --build "%BUILD_DIR%" --config Release
if errorlevel 1 exit /b 1

echo Running C++20 DSP unit tests...
if exist "%BUILD_DIR%\Release\test_dsp.exe" (
    "%BUILD_DIR%\Release\test_dsp.exe"
    if errorlevel 1 exit /b 1
    echo Launching Audio-Muxora...
    start "" "%BUILD_DIR%\Release\Audio-Muxora.exe"
) else if exist "%BUILD_DIR%\test_dsp.exe" (
    "%BUILD_DIR%\test_dsp.exe"
    if errorlevel 1 exit /b 1
    echo Launching Audio-Muxora...
    start "" "%BUILD_DIR%\Audio-Muxora.exe"
) else (
    echo Build succeeded. Locate Audio-Muxora.exe inside %BUILD_DIR%\
)
