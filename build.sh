#!/usr/bin/env bash
# KRTDLRecomp Build Script
# Simple build script for end users

set -e

echo "======================================="
echo "KRTDLRecomp Build Script"
echo "======================================="
echo ""

# Check prerequisites
echo "Checking prerequisites..."

# Check for clang
if ! command -v clang &> /dev/null; then
    echo "ERROR: clang not found. Please install clang."
    exit 1
fi

# Check for ninja
if ! command -v ninja &> /dev/null; then
    echo "ERROR: ninja not found. Please install ninja."
    exit 1
fi

# Check for cmake
if ! command -v cmake &> /dev/null; then
    echo "ERROR: cmake not found. Please install cmake (>=3.25)."
    exit 1
fi

# Check for git
if ! command -v git &> /dev/null; then
    echo "ERROR: git not found. Please install git."
    exit 1
fi

echo "All prerequisites found."
echo ""

# Initialize submodules
echo "Initializing submodules..."
git submodule update --init --recursive
echo ""

# Configure
echo "Configuring with CMake..."
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
echo ""

# Build
echo "Building..."
ninja -C build
echo ""

# Check if generator built
if [ -f "build/bin/krdtl_gen.exe" ] || [ -f "build/bin/krdtl_gen" ]; then
    echo ""
    echo "======================================="
    echo "Build successful!"
    echo "======================================="
    echo ""
    echo "Generator: build/bin/krdtl_gen"
    echo ""
    echo "Usage:"
    echo "  ./build/bin/krdtl_gen --exefs <path> --romfs <path> --keys <path> --output <path>"
    echo ""
else
    echo ""
    echo "ERROR: Generator not found after build"
    exit 1
fi