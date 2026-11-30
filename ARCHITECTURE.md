# KRTDLRecomp - Technical Architecture

## Overview

This document describes the technical architecture for the static recompilation of Kirby's Return to Dream Land Deluxe (Title ID: 0100B6701432C000) from Nintendo Switch (ARM64) to native Windows/Linux/macOS (x86-64/ARM64).

The architecture is heavily based on **Super Kirby Clash Recomp** (xtamqispeak/KRTDLRecomp) which vendors **LASRecomp** (peiikai/LASRecomp), and incorporates **SwitchRecomp** (kaiyao7/SwitchRecomp) for the IR/codegen/numeric layer.

## High-Level Pipeline

```
┌─────────────────────────────────────────────────────────────────────────────┐
│                        USER'S MACHINE (BUILD TIME)                          │
├─────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│  ┌──────────────┐    ┌──────────────┐    ┌──────────────┐    ┌──────────┐  │
│  │  User Game   │───▶│  Intake &    │───▶│  AArch64 →   │───▶│  C Code  │  │
│  │  Files       │    │  Validation  │    │  IR Translator│    │  Gen     │  │
│  │  (ExeFS/     │    │  - prod.keys │    │  - Capstone  │    │  -       │  │
│  │   RomFS +    │    │  - NCA/NSO   │    │  - SwitchRecomp│   │  Switch- │  │
│  │   prod.keys) │    │    extract   │    │    IR        │    │  Recomp  │  │
│  └──────────────┘    └──────────────┘    │  - Unicorn   │    │  codegen │  │
│                                          │    CFG       │    │  - numeric.h│ │
│                                          └──────────────┘    └──────────┘  │
│                                                 │                  │        │
│                                                 ▼                  ▼        │
│                                          ┌──────────────┐    ┌──────────┐  │
│                                          │  Shader      │    │  Host    │  │
│                                          │  Translation │    │  Compile │  │
│                                          │  - Maxwell   │    │  - Zig cc│  │
│                                          │    → SPIR-V  │    │  - Clang │  │
│                                          │  - Ryujinx   │    │  - MSVC  │  │
│                                          │    nxnative  │    │  - LLD   │  │
│                                          └──────────────┘    └──────────┘  │
│                                                 │                  │        │
│                                                 └──────────┬───────┘        │
│                                                            ▼                │
│                                          ┌──────────────────────────────┐  │
│                                          │   Generated Native Build     │  │
│                                          │   (CMake → Ninja → Executable)│ │
│                                          └──────────────────────────────┘  │
│                                                                             │
└─────────────────────────────────────────────────────────────────────────────┘
                                                    │
                                                    ▼
┌─────────────────────────────────────────────────────────────────────────────┐
│                        USER'S MACHINE (RUNTIME)                             │
├─────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│  ┌──────────────────────────────────────────────────────────────────────┐  │
│  │                      KRTDLRecomp Runtime                             │  │
│  │  ┌─────────────┐ ┌─────────────┐ ┌─────────────┐ ┌───────────────┐  │  │
│  │  │ HLE Service │ │  NVN →      │ │   Audio     │ │  Filesystem   │  │  │
│  │  │  Registry   │ │  Vulkan     │ │   HLE       │ │  (RomFS/ExeFS)│  │  │
│  │  │  - sm       │ │  - CmdBuf   │ │  - audren:u │ │               │  │  │
│  │  │  - fs       │ │  - Resources│ │  - audout:u │ │               │  │  │
│  │  │  - am       │ │  - PSOs     │ │  - hwopus   │ │               │  │  │
│  │  │  - hid      │ │  - Sync     │ │             │ │               │  │  │
│  │  │  - time/set │ │  - Compute  │ │             │ │               │  │  │
│  │  └─────────────┘ └─────────────┘ └─────────────┘ └───────────────┘  │  │
│  │  ┌─────────────┐ ┌─────────────┐ ┌─────────────┐                     │  │
│  │  │  Memory     │ │   Input     │ │  Windowing  │                     │  │
│  │  │  Manager    │ │  (SDL3)     │ │  (SDL3)     │                     │  │
│  │  │  - 4GB UMA  │ │             │ │             │                     │  │
│  │  │  - W^X      │ │             │ │             │                     │  │
│  │  │  - Relocs   │ │             │ │             │                     │  │
│  │  └─────────────┘ └─────────────┘ └─────────────┘                     │  │
│  └──────────────────────────────────────────────────────────────────────┘  │
│                                                                             │
└─────────────────────────────────────────────────────────────────────────────┘
```

## Component Details

### 1. Intake & Validation

**Input:** User-provided ExeFS directory, RomFS directory, prod.keys file

**Process:**
- Validate prod.keys format (AES-XTS keys for NCA decryption)
- Parse NCA containers from ExeFS (if packed) or read NSO modules directly
- Verify Title ID matches 0100B6701432C000
- Verify Build ID against known good builds (future: allowlist)
- Extract NSO modules: main, rtld, sdk, subsdk0, subsdk1, subsdk2, dynsys, dynaudio, dyngfx, dynnvn
- Parse NSO headers: magic, version, offsets, sizes, BSS size, build ID

**Output:** Validated NSO module list with metadata, RomFS mount path

### 2. AArch64 → IR Translator

**Technology:** Capstone (disassembly) + SwitchRecomp IR (SSA-like) + Unicorn (emulation for CFG)

**Process:**
1. **Disassembly:** Capstone decodes ARM64 instructions from NSO .text sections
2. **Basic Block Formation:** Identify block boundaries (branches, calls, returns)
3. **Control Flow Graph:** Build CFG with edges for all control flow
4. **Indirect Branch Resolution:** Use Unicorn to emulate small code snippets to resolve:
   - Jump tables (switch statements)
   - Virtual function calls (vtables)
   - Function pointers
   - BLR/BR indirect calls
5. **IR Lowering:** Convert each instruction to SwitchRecomp IR ops:
   - Integer ops (ADD, SUB, MUL, DIV, bitwise, shifts, compares)
   - FP32/FP64 ops (FADD, FSUB, FMUL, FDIV, FSQRT, FCMP, FCVT, FRINT)
   - AdvSimd/NEON ops (vector arithmetic, loads/stores, permutations) - subset
   - Memory ops (LD/ST with addressing modes)
   - Control flow (B, BL, BLR, BR, CBZ, CBNZ, TBZ, TBNZ, RET)
   - System ops (SVC, HVC, SMC, MSR, MRS)
6. **SSA Construction:** phi-nodes at merge points, register allocation prep
7. **Optimization Passes:** Constant folding, dead code elimination, common subexpression elimination

**Output:** Per-function IR (JSON serializable), CFG metadata, relocation info

### 3. C Code Generation

**Technology:** SwitchRecomp codegen + numeric.h

**Process:**
1. **Register Allocation:** Linear scan or graph coloring for virtual registers
2. **Instruction Selection:** Map IR ops to C expressions using numeric.h intrinsics
3. **Function Generation:** Emit one .c file per function with:
   - Function signature matching original (calling convention adapted)
   - Local variable declarations for SSA values
   - numeric.h calls for bit-exact AArch64 semantics
   - Explicit control flow (goto/labels for irreducible CFGs)
4. **Module Assembly:** Generate module-level files:
   - Module entry points (main, init, fini)
   - Global data sections (.data, .bss, .rodata)
   - Relocation tables for dynamic linking
5. **Runtime Stubs:** Generate HLE service call thunks

**Key numeric.h Semantics:**
- Integer: Wrapping arithmetic, defined shifts, bit-exact division
- FP32/FP64: IEEE-754 with AArch64 rounding modes, flush-to-zero, NaN handling
- AdvSimd: Lane-wise operations, saturating arithmetic, pairwise ops

**Output:** Directory of .c/.h files ready for host compilation

### 4. Shader Translation

**Technology:** Ryujinx nxnative (MIT) + envytools Maxwell ISA docs

**Process:**
1. **Extraction:** Parse NVN shader bytecode from RomFS (shader archives)
2. **Decoding:** Maxwell ISA → intermediate representation
3. **Translation:** IR → SPIR-V via nxnative adaptation
4. **Reflection:** Extract resource bindings, push constants, vertex attributes
5. **Variant Generation:** Compile shader variants for all pipeline states
6. **Pipeline Cache:** Serialize VkPipelineCache for install-time loading

**Shader Features Required (validated by SKC):**
- Vertex shaders: Position, UV, color, skinning
- Fragment shaders: Texture sampling, color LUT, lighting
- Compute shaders: Particle simulation (if used)
- Depth clamp (SKC fix implemented)
- 3D texture color LUT layout (SKC fix implemented)

### 5. NVN → Vulkan Runtime

**Architecture:** Command buffer parser → Vulkan command recording

**Key Components:**

#### Command Buffer Parser
- Parse Maxwell FIFO format (GPFIFO)
- Decode opcodes: SET_OBJECT, SET_DATA, CALL, JUMP, etc.
- Handle subroutines, conditionals, synchronization

#### Resource Management
- **Textures:** NVN texture → VkImage + VkImageView + VkSampler
  - ASTC → BC7 transcoding at upload (SKC/LASRecomp)
  - Mipmap generation
  - Format translation (NVN formats → VkFormat)
- **Buffers:** NVN buffer → VkBuffer + VmaAllocation
  - Vertex/index/uniform/storage buffers
  - Persistent mapping for dynamic buffers
- **Shaders:** SPIR-V modules → VkShaderModule
- **Samplers:** NVN sampler state → VkSampler

#### Pipeline State Objects
- Map NVN pipeline state → VkGraphicsPipelineCreateInfo / VkComputePipelineCreateInfo
- Dynamic state: viewport, scissor, blend constants, stencil ref
- Shader specialization constants for push constants
- Pipeline cache for fast recreation

#### Synchronization
- Fences: NVN fence → VkFence
- Events: NVN event → VkEvent
- Semaphores: NVN semaphore → VkSemaphore
- Barriers: Memory barriers, image layout transitions

#### Memory Management
- VMA (Vulkan Memory Allocator) for all allocations
- 4GB unified memory space mapping (guest → host)
- Dedicated allocations for images, buffers
- Suballocation for small buffers

### 6. HLE Service Framework

**Architecture:** Service registry with CMIF protocol implementation

#### Service Manager (sm:)
- Service registration: `RegisterService(name, service_obj)`
- Service lookup: `GetService(name) → session_handle`
- Domain multiplexing: Multiple objects per session
- MITM support for debugging

#### Filesystem (fs:)
- **RomFS:** Read-only, hierarchical, IVFC hashing verification
- **ExeFS:** Read-only, NSO module access
- **Save Data:** DISF/DPFS format, AES-CMAC integrity
- **IPC:** OpenFile, ReadFile, GetFileSize, CreateDirectory, etc.

#### Application Manager (am:)
- App lifecycle: Launch, terminate, suspend, resume
- Title ID reporting
- Version reporting

#### NVN (nvn:)
- Device creation
- Command queue submission
- Resource creation (textures, buffers, shaders, samplers)
- Synchronization primitives
- **All commands validated by SKC**

#### Audio (audren:, audout:, hwopus:)
- **audren:u:** Audio renderer mixing, voice management
- **audout:u:** Output buffer streaming, SDL3 backend
- **hwopus:** Opus frame decode (libopus software implementation)

#### Input (hid:)
- SDL3 gamepad/keyboard/mouse → Switch HID state
- Player 1-4 controller mapping
- Touch screen (not needed for this game)

#### Time/Settings (time:, set:)
- System time (UTC + offset)
- Language, region, timezone settings

### 7. Memory Manager

**Design:** Guest page table with W^X enforcement

- **Address Space:** 4GB (0x00000000 - 0xFFFFFFFF) unified
- **Page Size:** 4KB (matches Switch)
- **Permissions:** Per-page R/W/X tracking
- **NSO Loading:** Map .text (RX), .rodata (R), .data/.bss (RW)
- **Relocations:** Apply at load time, update page permissions
- **Heap:** Custom allocator for game allocations (mimic Switch heap)
- **Stack:** Guard pages, fixed size per thread

### 8. Threading Model

**Switch SVCs Implemented:**
- `CreateThread` / `ExitThread`
- `WaitSynchronization` / `SignalSynchronization`
- `CreateEvent` / `SignalEvent` / `ClearEvent` / `WaitEvent`
- `CreateMutex` / `LockMutex` / `UnlockMutex`
- `CreateConditionVariable` / `WaitConditionVariable` / `SignalConditionVariable`
- `SleepThread` / `GetCurrentThread` / `GetThreadPriority`

**Host Mapping:** std::thread + std::mutex + std::condition_variable + semaphore

### 9. Build System

**Primary:** CMake + Ninja + Zig cc (Clang/LLD)
- Zig cc provides cross-platform Clang/LLD with consistent behavior
- Falls back to MSVC on Windows, Clang on Linux/macOS

**Generator:** Python + PyInstaller (like LASRecomp/SKC)
- Standalone executable for end-users
- Bundles Capstone, Unicorn, python-lz4, PyYAML, nlohmann-json

**Dependencies (vended or system):**
- SDL3 (windowing, input, audio)
- Vulkan 1.3 headers/loader
- VMA (Vulkan Memory Allocator)
- libopus (Opus decoding)
- FFmpeg (video decoding - movies)
- Dear ImGui (debug overlay)
- FSR 1 + SMAA (upscaling/AA)
- zstd (compression)
- capstone (disassembly - build-time only)
- nlohmann-json (config)

## Platform-Specific Considerations

### Windows (Primary)
- MSYS2 UCRT64 toolchain for building
- Zig cc for game code compilation
- Vulkan ICD from GPU vendor
- SDL3 DLLs bundled

### Linux
- Native toolchain (clang/gcc)
- AppImage distribution
- Vulkan ICD from Mesa/NVIDIA
- Wayland/X11 via SDL3

### macOS (Future)
- Metal backend via MoltenVK or native Metal
- Apple Silicon only (ARM64 host)
- Code signing for distribution

## Testing Strategy

### Unit Tests (CI)
- numeric.h bit-exactness vs Unicorn
- IR → C round-trip for instruction subsets
- NSO parser against known samples
- Shader translator against fixture shaders
- Service HLE mocks

### Integration Tests (CI)
- SKC NSO modules → C → compile → function count verification
- Shader translation → SPIR-V validation (spirv-val)
- NVN command parsing → Vulkan command recording (headless)

### End-to-End Tests (Manual)
- SKC: Title screen → village → first battle
- KRTDL: Title screen → first level → boss → Magolor Epilogue
- 4-player local multiplayer
- Save/load cycles
- 120 FPS mode

## Licensing Architecture

```
KRTDLRecomp Repository
├── src/ (MIT) - Runtime, HLE services, NVN→Vulkan, build system
├── tools/ (MIT) - Generator, build scripts, installer
├── vendor/
│   ├── lasrecomp/ (MIT) - LASRecomp runtime (vendored, as in SKC)
│   └── switchrecomp/ (GPL-3.0) - SwitchRecomp IR/codegen/numeric (submodule)
├── third_party/ - Bundled deps with license notices
└── generated/ (USER MACHINE) - Game-specific C code (not in repo)
```

**Key Principle:** Zero Nintendo copyrighted material in repository. All game code generated on user's machine from their files.

## Future Extensibility

This architecture supports other HAL Laboratory Switch games:
- Kirby Star Allies (same engine family)
- Kirby's Return to Dream Land Deluxe (same engine, more complex 3D)
- Future Kirby titles

Shared components: IR, numeric.h, NVN→Vulkan, HLE services, audio, filesystem

Game-specific: NSO module layout, shader archives, save data quirks, game-specific NVN commands

## Footer

© 2026 - KRTDLRecomp Project
Architecture based on LASRecomp (peiikai) and Super Kirby Clash Recomp (xtamqispeak)