# Troubleshooting Guide

## Build Issues

### CMake Configuration Errors

#### "Could NOT find Vulkan"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-vulkan-loader

# Linux
sudo apt-get install libvulkan-dev vulkan-tools
```

#### "Could NOT find OpenSSL"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-openssl

# Linux
sudo apt-get install libssl-dev
```

#### "Could NOT find FFmpeg"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-ffmpeg

# Linux
sudo apt-get install libavcodec-dev libavformat-dev libavfilter-dev libavutil-dev libswresample-dev libswscale-dev
```

#### "Could NOT find Capstone"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-capstone

# Linux
sudo apt-get install libcapstone-dev
```

#### "Could NOT find SDL2/SDL3"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-SDL2

# Linux
sudo apt-get install libsdl3-dev
```

#### "Could NOT find VMA (Vulkan Memory Allocator)"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-vulkan-memory-allocator

# Linux - use FetchContent (automatic)
# Or install manually:
# git clone https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
# cd VulkanMemoryAllocator && cmake -B build && cmake --build build --target install
```

#### "FindVulkanWrapper.cmake not found"
Ensure the `cmake/` directory is in `CMAKE_MODULE_PATH`:
```cmake
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FindVulkanWrapper)
```

### Compilation Errors

#### "mingw64 include paths not fully detected"
This warning is usually harmless. The build should still succeed. If it fails, ensure MSYS2 is properly installed:
```bash
pacman -S mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

#### "std::filesystem not found"
Use C++20 with libstdc++:
```bash
# Add to CMakeLists.txt
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
```

#### Multiple definition of `strtod`
This happens when linking ucrtbase statically. Link ucrtbase dynamically:
```cmake
target_link_libraries(your_target PRIVATE ucrtbase)
```

#### Multiple definition of `strtod` / `sr_thread_get_cpu_state`
Don't link both `krdtl_rt` and `sr_runtime` - they contain duplicate symbols. Only link one.

### Runtime Errors

#### "Could not find Vulkan ICD"
```bash
# Windows
set VK_ICD_FILENAMES=C:\VulkanSDK\1.4.363.0\Bin\vulkan_icd.json

# Linux
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/nvidia_icd.json  # or amd/intel
```

#### "vkCreateInstance failed: VK_ERROR_INCOMPATIBLE_DRIVER"
Update your GPU drivers. Ensure Vulkan SDK is installed and `VK_ICD_FILENAMES` points to a valid ICD.

#### "spirv-val not found"
```bash
# Windows (MSYS2)
pacman -S mingw-w64-ucrt-x86_64-spirv-tools

# Linux
sudo apt-get install spirv-tools
```

#### "gen_shaders.py failed"
The script `scripts/gen_shaders.py` is missing. This is a warning, not an error. The build should continue.

#### "Could not create temporary file in C:\WINDOWS"
Set TMP/TEMP environment variables to a writable directory:
```bash
# Windows (cmd)
set TMP=%USERPROFILE%\AppData\Local\Temp
set TEMP=%USERPROFILE%\AppData\Local\Temp

# Windows (PowerShell)
$env:TMP = "$env:USERPROFILE\AppData\Local\Temp"
$env:TEMP = "$env:USERPROFILE\AppData\Local\Temp"
```

### Generator Errors

#### "Failed to parse prod.keys"
Ensure you're using a valid `prod.keys` file dumped from your own Switch console. The file should contain key=value pairs.

#### "No NSO modules found in ExeFS"
Ensure your ExeFS path is correct and contains the NSO files (main, rtld, sdk, subsdk0).

#### "Failed to parse NSO"
The NSO file might be corrupted or encrypted. Ensure you're using decrypted NSO files.

#### "Failed to translate shaders"
Ensure you have `spirv-val` installed for SPIR-V validation:
```bash
# Windows
pacman -S mingw-w64-ucrt-x86_64-spirv-tools

# Linux
sudo apt-get install spirv-tools
```

#### "Failed to parse NVN commands"
The NVN command file might be corrupted or in an unexpected format.

### Test Failures

#### "sr_tests_NOT_BUILT"
The SwitchRecomp tests weren't built. Enable tests in CMake:
```bash
cmake -B build -G Ninja -DBUILD_TESTS=ON
```

#### "krdtl_hle_all Failed"
This is a known issue with the HLE file system test - it requires specific test files that aren't included in the repo.

### Performance Issues

#### Slow Compilation of Generated Code
The generated C code can be very large (200K+ lines). Use:
```bash
# Use more parallel jobs
ninja -C build -j$(nproc)

# Or use ccache
ccache -M 10G
ninja -C build -j$(nproc)
```

#### Slow Generator Runtime
The generator processes large NSO files. This is expected for large games like Kirby.

### Getting Help

If you're still having issues:

1. Check the [GitHub Issues](https://github.com/star-recomp-switch/KRTDLRecomp/issues) for similar problems
2. Search the [Discussions](https://github.com/star-recomp-switch/KRTDLRecomp/discussions)
3. Create a new issue with:
   - Your OS and environment
   - Full error message
   - Steps to reproduce
   - Build logs