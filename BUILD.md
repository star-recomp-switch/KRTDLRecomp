# Building KRTDLRecomp

## Prerequisites

### Windows (MSYS2 UCRT64)
```bash
# Install MSYS2 from https://www.msys2.org/
# Then in MSYS2 UCRT64 terminal:
pacman -S mingw-w64-ucrt-x86_64-clang \
          mingw-w64-ucrt-x86_64-cmake \
          mingw-w64-ucrt-x86_64-ninja \
          mingw-w64-ucrt-x86_64-SDL2 \
          mingw-w64-ucrt-x86_64-vulkan-headers \
          mingw-w64-ucrt-x86_64-vulkan-loader \
          mingw-w64-ucrt-x86_64-vulkan-memory-allocator \
          mingw-w64-ucrt-x86_64-opus \
          mingw-w64-ucrt-x86_64-ffmpeg \
          mingw-w64-ucrt-x86_64-zstd \
          mingw-w64-ucrt-x86_64-capstone \
          mingw-w64-ucrt-x86_64-nlohmann-json \
          mingw-w64-ucrt-x86_64-openssl \
          mingw-w64-ucrt-x86_64-lz4 \
          git python3 unzip
```

### Linux (Ubuntu/Debian)
```bash
sudo apt-get update
sudo apt-get install -y \
    build-essential cmake ninja-build clang \
    libsdl3-dev libvulkan-dev \
    libopus-dev \
    libavcodec-dev libavformat-dev libavfilter-dev libavutil-dev \
    libswresample-dev libswscale-dev \
    libzstd-dev libcapstone-dev nlohmann-json3-dev \
    libssl-dev liblz4-dev \
    git python3
```

## Building

### Quick Build (Recommended)
```bash
# Linux/macOS
./build.sh

# Windows (in MSYS2 UCRT64 terminal)
./build.bat
```

### Manual Build
```bash
# Initialize submodules
git submodule update --init --recursive

# Configure
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release

# Build
ninja -C build
```

## Output
After building, the generator executable will be at:
- `build/bin/krdtl_gen.exe` (Windows)
- `build/bin/krdtl_gen` (Linux)

## Running the Generator
```bash
# Auto-detect common paths
./build/bin/krdtl_gen --auto

# Or specify paths manually
./build/bin/krdtl_gen \
    --exefs /path/to/ExeFS \
    --romfs /path/to/RomFS \
    --keys /path/to/prod.keys \
    --output /path/to/output
```

## Building Generated Code
The generator outputs a `CMakeLists.txt` in the output directory. To compile the generated code:

```bash
cd /path/to/output
mkdir build && cd build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DKRTDL_RUNTIME_DIR=/path/to/krdtl-runtime ..
ninja
```

This produces `krdtl_game.exe` (Windows) or `krdtl_game` (Linux).

## Release Package
Pre-built release packages are available on the [Releases](https://github.com/star-recomp-switch/KRTDLRecomp/releases) page. These include:
- `krdtl_gen.exe` - Generator CLI
- Static libraries (*.a) and headers for linking generated code
- `build_generated.bat` / `CMakeLists.txt.template` for building generated code