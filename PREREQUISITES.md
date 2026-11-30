# KRTDLRecomp - Prerequisites

## System Requirements

### Build Machine (where you compile the project)

| Component | Minimum | Recommended |
|-----------|---------|-------------|
| OS | Windows 10 64-bit / Ubuntu 22.04+ / macOS 13+ (Apple Silicon) | Windows 11 / Ubuntu 24.04 / macOS 14+ |
| CPU | x86-64 with AVX2 + FMA (Intel Haswell 4th gen / AMD Zen 1) | Intel 12th gen / AMD Zen 4 / Apple M2+ |
| RAM | 16 GB | 32 GB+ |
| Disk | 20 GB free (for deps, build, generated code) | 50 GB+ SSD |
| GPU | Vulkan 1.3 capable (for runtime testing) | NVIDIA RTX 3060+ / AMD RX 6600+ / Intel Arc |

### Runtime Machine (where you play the game)

| Component | Minimum | Recommended |
|-----------|---------|-------------|
| OS | Windows 10 64-bit / Linux kernel 5.15+ / macOS 13+ (Apple Silicon) | Windows 11 / Linux 6.x / macOS 14+ |
| CPU | x86-64 with AVX2 + FMA | Intel 10th gen+ / AMD Zen 3+ / Apple M1+ |
| RAM | 8 GB | 16 GB+ |
| GPU | Vulkan 1.3, ~Switch performance (GTX 960 / RX 470 / Iris Xe) | RTX 3060 / RX 6600 / M1 Pro+ |
| Disk | 12 GB free (game assets + generated code) | 20 GB+ SSD |

---

## Required Software (Build Machine)

### Windows (MSYS2 UCRT64 - Required)

```powershell
# 1. Install MSYS2 from https://www.msys2.org/
# 2. Open "MSYS2 UCRT64" terminal (NOT MSYS2 MinGW64)
# 3. Run:
pacman -Syu
pacman -S \
    mingw-w64-ucrt-x86_64-clang \
    mingw-w64-ucrt-x86_64-cmake \
    mingw-w64-ucrt-x86_64-ninja \
    mingw-w64-ucrt-x86_64-SDL3 \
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
    mingw-w64-ucrt-x86_64-python3 \
    git unzip tar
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
    git python3 python3-venv python3-pip \
    vulkan-tools mesa-vulkan-drivers
```

### macOS (Apple Silicon)

```bash
# Homebrew required: https://brew.sh/
brew install cmake ninja llvm sdl3 ffmpeg opus zstd capstone nlohmann-json openssl lz4 python3 git
# Vulkan via MoltenVK:
brew install moltenvk vulkan-headers vulkan-loader vulkan-tools
```

---

## User Game Files (Required to Play)

You MUST provide these from your own legally owned copy:

### 1. Game Dump (ExeFS + RomFS)

**Structure expected:**
```
MyKirbyDump/
├── exefs/
│   ├── main
│   ├── main.npdm
│   ├── rtld
│   ├── sdk
│   ├── subsdk0
│   ├── subsdk1
│   ├── subsdk2
│   ├── dynsys
│   ├── dynaudio
│   ├── dyngfx
│   ├── dynnvn
│   └── ... (other NSO modules)
└── romfs/
    ├── gfx/
    ├── map/
    ├── mint/
    ├── msg/
    ├── snd/
    ├── movie/
    └── ... (all game assets)
```

**How to obtain:** Use homebrew tools on your own Switch console (we provide NO tools or instructions).

### 2. Encryption Keys (prod.keys)

**File:** `prod.keys` (or `keys.txt`)

**Format:**
```
master_key_00 = AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
master_key_01 = BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB
...
title_key_0100B6701432C000 = CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
...
```

**How to obtain:** Dump from your own Switch console using homebrew (we provide NO tools or instructions).

---

## Vulkan Driver Requirements

### NVIDIA
- Driver 550+ (Vulkan 1.3 support)
- RTX 20 series or newer recommended

### AMD
- Mesa 23.3+ (Linux) / Adrenalin 24.1+ (Windows)
- RX 5000 series or newer recommended

### Intel
- Mesa 24.0+ (Linux) / Arc Graphics Driver 101.5382+ (Windows)
- Arc Alchemist / Iris Xe or newer

### Apple Silicon
- macOS 13+ (Metal via MoltenVK)
- M1 or newer

---

## Verification Checklist

Before building, verify:

- [ ] MSYS2 UCRT64 / Linux / macOS toolchain installed
- [ ] `clang --version` shows 15+ (or MSVC 19.35+)
- [ ] `cmake --version` shows 3.25+
- [ ] `ninja --version` shows 1.11+
- [ ] `python3 --version` shows 3.11+
- [ ] `vulkaninfo` runs and shows Vulkan 1.3
- [ ] Game dump: `exefs/main` exists and is ~20-50 MB
- [ ] Game dump: `romfs/` has gfx/, map/, msg/, snd/ directories
- [ ] `prod.keys` contains master_key_00, title_key for 0100B6701432C000

---

## Troubleshooting Prerequisites

### "clang: command not found" (Windows)
- Ensure you're in **MSYS2 UCRT64** terminal, not regular cmd/PowerShell
- Check `/ucrt64/bin` is in PATH

### "Vulkan 1.3 not supported"
- Update GPU drivers
- On Linux: `mesa-vulkan-drivers` package
- On Windows: Latest NVIDIA/AMD/Intel driver

### "SDL3 not found"
- Windows: `pacman -S mingw-w64-ucrt-x86_64-SDL3`
- Linux: `libsdl3-dev` package
- macOS: `brew install sdl3`

### "Python module not found"
- Use virtual environment: `python3 -m venv .venv && source .venv/bin/activate`
- Install: `pip install -r requirements-build.txt`

---

## Disk Space Breakdown

| Component | Approximate Size |
|-----------|-----------------|
| Toolchain (MSYS2/LLVM/SDKs) | 4-8 GB |
| Dependencies (vulkan, SDL3, FFmpeg, etc.) | 2-4 GB |
| Build artifacts (object files, libs) | 3-6 GB |
| Generated game C code | 1-3 GB |
| Compiled game executable + assets | 2-4 GB |
| **Total recommended free space** | **20+ GB** |

---

## Next Steps

Once prerequisites are met:

1. Clone the repository
2. Run the build script (`./build.sh` or `build.bat`)
3. Follow the generator prompts for your game files
4. Build and play!

See [BUILD.md](BUILD.md) for detailed build instructions.