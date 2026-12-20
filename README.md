# KRTDLRecomp

![CI](https://github.com/star-recomp-switch/KRTDLRecomp/workflows/CI/badge.svg)
![Release](https://github.com/star-recomp-switch/KRTDLRecomp/workflows/Release%20Package/badge.svg)
![License](https://img.shields.io/badge/License-MIT%20%2F%20GPL--3.0-blue.svg)
![C++ Standard](https://img.shields.io/badge/C%2B%2B-20-blue.svg)
![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux-lightgrey.svg)
![Version](https://img.shields.io/badge/Version-0.2.0-brightgreen.svg)

Static recompilation pipeline for **Kirby's Return to Dream Land Deluxe** (Nintendo Switch) → native Windows x86-64 / Linux x86-64.

## 🎉 **NEW in v0.2.0: Complete Windows Distribution!**

**Please refer to Prerequisites below before downloading**

### 📦 Download: [KRTDLRecomp v0.2.0 - Complete Windows Distribution](https://github.com/star-recomp-switch/KRTDLRecomp/releases/tag/v0.2.0)

**Download:** `krdtlrecomp-windows-v0.1.0-full.zip` (3.3 MB)

### ✅ What's in the Distribution Package
- **Generator**: `bin/krdtl_gen.exe` - Ready to run
- **Pre-built Static Libraries (20+)**: All runtime libraries pre-compiled (KRTDL + SwitchRecomp core)
- **Public Headers**: `include/krdtl/` - All public APIs
- **Pre-translated Shaders**: 30 SPIR-V shaders + pipeline cache
- **Build System**: `CMakeLists.txt` template + comprehensive `README.md`

### 🚀 Quick Start with Distribution Package
```cmd
# 1. Extract
unzip krdtlrecomp-windows-v0.1.0-full.zip

# 2. Generate native code from your legal game dump
bin\krdtl_gen.exe --exefs "C:\ExeFS" --romfs "C:\RomFS" --keys "C:\prod.keys" --out "C:\output\krdtl"

# 3. Build the native game
cd C:\output\krdtl
mkdir build && cd build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DKRTDL_RUNTIME_DIR=..\..\krdtlrecomp-windows ..
ninja

# 4. Play!
.\bin\krdtl_game.exe
```

**No compilation of runtime libraries required!** Everything is pre-built.

---

## Status
**Milestone 6 Complete** — ARM64→IR→C pipeline, shader translation (NVN→SPIR-V), NVN command translation, KFL module loader stub.

### Recent Progress (Nov 2026)
- ✅ **Build dependencies fixed** — CMake package names, MSYS2 paths, removed `-nostdinc++`, replaced `std::filesystem` with custom C path utils
- ✅ **BFRES parser module** — BNTX/BRTI/_STR section parsing, CMP decompression (Zstd with custom Kirby header)
- ✅ **ASTC decoder + BC7 encoder** — Pure C++ ASTC LDR decoder (all 2D block sizes 4×4 through 12×12), BC7 Mode 6 encoder for transcoding
- ✅ **NVN resource manager BFRES integration** — Automatic `.cmp` decompression, texture loading with ASTC→BC7 transcoding at upload time
- ✅ **E2E test temp file fix** — Resolved "Cannot create temporary file in C:\WINDOWS" by setting TMP/TEMP to build directory
- ✅ **Decoder unit tests** — 5 tests validating AArch64 instruction decoding against canonical encodings
- ✅ **v0.2.0 Release** — Complete Windows distribution package (3.3 MB) with all pre-built libraries
- ✅ **CI/CD Pipeline** — Windows + Linux CI with automated testing

## Objective
Translate the game's AArch64 executable code to native x86-64 ahead of time, reimplement required Horizon OS services (NVN graphics, audio, filesystem, input) atop Windows/Vulkan/SDL2, and allow users to build the game locally from their **own legally obtained** game files.

## ⚖️ Legal — **Read First**
**This repository contains ZERO Nintendo copyrighted material.**

- ❌ No game ROMs, NSPs, XCIs, firmware, or encryption keys
- ❌ No game assets (models, textures, audio, shaders)
- ❌ No prod.keys, title keys, or master keys

**All game files must be user-supplied from their own legally owned copy.**

📖 **Full policy: [LEGAL.md](LEGAL.md)** — Read before building.

**TL;DR:** We ship code/tools only. You bring your own legally owned game. No Nintendo IP leaves your machine.

## Architecture Overview
```
User Game Files (ExeFS/RomFS + prod.keys)
         │
         ▼
┌─────────────────────────────────────┐
│  Intake & Validation                │
└─────────────────────────────────────┘
         │
         ▼
┌─────────────────────────────────────┐
│  AArch64 → IR Translator            │
│  (Capstone + Unicorn + SwitchRecomp)│
└─────────────────────────────────────┘
         │
         ▼
┌─────────────────────────────────────┐
│  C Code Generation                  │
│  (SwitchRecomp IR → C + numeric.h)  │
└─────────────────────────────────────┘
         │
         ▼
┌─────────────────────────────────────┐
│  Shader Translation                 │
│  (Maxwell bytecode → SPIR-V)        │
└─────────────────────────────────────┘
         │
         ▼
┌─────────────────────────────────────┐
│  Host Compilation                   │
│  (Zig cc / Clang / MSVC)            │
└─────────────────────────────────────┘
         │
         ▼
┌─────────────────────────────────────┐
│  Runtime (KRTDLRecomp)              │
│  - HLE Services (sm, fs, am, nvn,   │
│    hid, audren, time, set, etc.)    │
│  - NVN → Vulkan 1.3 Layer           │
│    - BFRES texture loading          │
│    - ASTC→BC7 transcoding           │
│  - Audio (SDL2 + Opus)              │
│  - Memory Manager (W^X, 4GB)        │
└─────────────────────────────────────┘
```

## Key Technologies
- **Translator**: SwitchRecomp (GPL-3.0) - IR, codegen, numeric layer
- **Shader Translation**: Ryujinx nxnative (MIT) + envytools
- **NVN Runtime**: LASRecomp reference (MIT)
- **Build**: CMake + Zig cc (Clang/LLD) or MSVC/Clang
- **Runtime**: C++20, SDL3, Vulkan 1.3, VMA, libopus/FFmpeg
- **Texture**: BFRES parser (BNTX/BRTI/_STR), ASTC decoder, BC7 encoder
- **Testing**: GoogleTest, CTest, custom decoder/E2E test suites

## Documentation
- [RESEARCH.md](RESEARCH.md) - Comprehensive feasibility report
- [ROADMAP.md](ROADMAP.md) - Milestone-based development plan
- [TODO.md](TODO.md) - Granular task tracker
- [ARCHITECTURE.md](ARCHITECTURE.md) - Technical architecture (WIP)
- [LEGAL.md](LEGAL.md) - Legal policy and provenance requirements

## Building

### Quick Start (Recommended)
```bash
# Linux/macOS/WSL
./build.sh

# Windows (in MSYS2 UCRT64 terminal)
build.bat
```

### Troubleshooting
See [TROUBLESHOOTING.md](TROUBLESHOOTING.md) for common build and runtime issues.

### Manual Build
```bash
# Initialize submodules
git submodule update --init --recursive

# Configure
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release

# Build
ninja -C build
```

### Prerequisites

**Windows (MSYS2 UCRT64):**
```bash
# Run in MSYS2 UCRT64 terminal (download at: https://msys2.org) (NOT regular cmd/PowerShell)
pacman -S --needed \
  mingw-w64-ucrt-x86_64-clang \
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

**Linux (Ubuntu/Debian):**
```bash
sudo apt-get update && sudo apt-get install -y \
  build-essential cmake ninja-build clang \
  libsdl3-dev libvulkan-dev \
  libopus-dev \
  libavcodec-dev libavformat-dev libavfilter-dev libavutil-dev \
  libswresample-dev libswscale-dev \
  libzstd-dev libcapstone-dev nlohmann-json3-dev \
  libssl-dev liblz4-dev \
  git python3 pkg-config
```

### Runtime Requirements (for running the compiled game)
- **Windows**: Windows 10/11 x64, Vulkan 1.3+ GPU, AVX2/FMA CPU, 8GB+ RAM
- **Linux**: Modern distro, Vulkan 1.3+ GPU, AVX2/FMA CPU, 8GB+ RAM
- **GPU**: NVIDIA 470+, AMD 21.5+, Intel Arc drivers
- **CPU**: Intel Haswell (2013+), AMD Zen (2017+) or newer

## Usage

### 1. Run the Generator
```bash
# Generic game directory with ExeFS/ and RomFS/ (or an NSP/XCI package)
./build/bin/krdtl_gen \
    --game /path/to/game \
    --profile profiles/krtdl.json \
    --keys /path/to/prod.keys \
    --out /path/to/output

# Or use already extracted ExeFS and RomFS directories
./build/bin/krdtl_gen \
    --exefs /path/to/ExeFS \
    --romfs /path/to/RomFS \
    --keys /path/to/prod.keys \
    --out /path/to/output
```

### Game Profiles and Packages

Each game is described by a JSON profile in `profiles/`. The generator uses
the built-in KRTDL profile when `--profile` is not given.

| Field | Description |
| --- | --- |
| `title_id` | 16 hex digit title id (required; must match `main.npdm` and the NCA) |
| `title_name` | Display name written to provenance |
| `platform` | `switch1` or `switch2` |
| `region` | Region string (default `ALL`) |
| `graphics` | `auto`, `maxwell` (NVN) or `ampere` (NVN2) |
| `entry_point` | Optional main entry point override as hex string or number; when omitted, the generator detects it from the main NSO `.text` segment |
| `modules` | ExeFS module names to translate; must include `main` |
| `patches` | Optional string map for per-game settings |

`--game` accepts a directory (`ExeFS/` + `RomFS/`, or a directory that
contains `main`), an NSP (PFS0) file, or an XCI (HFS0) file. Packages must be
your own dump and are unpacked with `--keys` (user-supplied `prod.keys`).
Unpacked files go to `--extract <dir>` (default `<out>/extracted`). Keys and
game files are never stored in this repository.

### 2. Build the Generated Code
```bash
cd /path/to/output
mkdir build && cd build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DKRTDL_RUNTIME_DIR=../../krdtl-runtime ..
ninja
```

This produces `krdtl_game.exe` (Windows) or `krdtl_game` (Linux).

## References
- [SwitchRecomp](https://github.com/kaiyao7/SwitchRecomp) - Core recompilation framework
- [LASRecomp](https://github.com/peiikai/LASRecomp) - Link's Awakening recompilation (working commercial game)
- [Super Kirby Clash Recomp](https://github.com/xtamqispeak/KRTDLRecomp) - Same engine family, alpha
- [Nintendo Switch Decompilation Wiki](https://initialrise.github.io/REWiki/04-recomp/switch-decomp/)

## License
- Project code: MIT (unless incorporating GPL-3.0 SwitchRecomp components)
- SwitchRecomp components: GPL-3.0 (keeps derivatives open)
- No game files covered by source license

## Big Thanks
Many thanks to Claude for the assistance. Without Fable 5.2, this wouldn't have been possible!!
