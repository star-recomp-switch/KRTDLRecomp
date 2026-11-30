@echo off
REM KRTDLRecomp Build Script (Windows)
REM Simple build script for end users

echo ========================================
echo KRTDLRecomp Build Script
echo ========================================
echo.

REM Check prerequisites
echo Checking prerequisites...

where clang >nul 2>nul
if errorlevel 1 (
    echo ERROR: clang not found. Please install clang (from MSYS2 or LLVM).
    exit /b 1
)

where ninja >nul 2>nul
if errorlevel 1 (
    echo ERROR: ninja not found. Please install ninja.
    exit /b 1
)

where cmake >nul 2>nul
if errorlevel 1 (
    echo ERROR: cmake not found. Please install cmake (>=3.25).
    exit /b 1
)

where git >nul 2>nul
if errorlevel 1 (
    echo ERROR: git not found. Please install git.
    exit /b 1
)

echo All prerequisites found.
echo.

REM Initialize submodules
echo Initializing submodules...
git submodule update --init --recursive
if errorlevel 1 (
    echo ERROR: Failed to initialize submodules
    exit /b 1
)
echo.

REM Configure
echo Configuring with CMake...
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 (
    echo ERROR: CMake configuration failed
    exit /b 1
)
echo.

REM Build
echo Building...
ninja -C build
if errorlevel 1 (
    echo ERROR: Build failed
    exit /b 1
)
echo.

REM Check if generator built
if exist build\bin\krdtl_gen.exe (
    echo.
    echo ========================================
    echo Build successful!
    echo ========================================
    echo.
    echo Generator: build\bin\krdtl_gen.exe
    echo.
    echo Usage:
    echo   build\bin\krdtl_gen.exe --exefs ^<path^> --romfs ^<path^> --keys ^<path^> --output ^<path^>
    echo.
) else (
    echo.
    echo ERROR: Generator not found after build
    exit /b 1
)