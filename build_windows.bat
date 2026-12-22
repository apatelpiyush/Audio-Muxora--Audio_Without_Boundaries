@echo off
setlocal
cd /d "%~dp0"

where cmake >nul 2>nul
if errorlevel 1 (
    echo [ERROR] CMake not found in PATH. Install CMake + Visual Studio Build Tools ^(or MinGW-w64^).
    exit /b 1
)

echo Configuring Audio-Muxora for Windows ^(WASAPI + C++20 DSP^)...
cmake -B build -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1

echo Building...
cmake --build build --config Release
if errorlevel 1 exit /b 1

echo Running C++20 DSP unit tests...
if exist "build\Release\test_dsp.exe" (
    "build\Release\test_dsp.exe"
    if errorlevel 1 exit /b 1
    echo Launching Audio-Muxora Web UI...
    "build\Release\multiaudio_engine.exe" --open
) else if exist "build\test_dsp.exe" (
    "build\test_dsp.exe"
    if errorlevel 1 exit /b 1
    echo Launching Audio-Muxora Web UI...
    "build\multiaudio_engine.exe" --open
) else (
    echo Build succeeded, locate multiaudio_engine.exe inside build\
)
