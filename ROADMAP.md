# KRTDLRecomp - Development Roadmap

## Vision

Create a static recompilation pipeline for Kirby's Return to Dream Land Deluxe (Nintendo Switch) to native Windows x86-64 (primary), Linux, and macOS, using legally obtained game files.

## Milestones

### M1: Foundation ⬜ PLANNED

- CMake project structure (C++20, MSVC/Clang/Zig cc)
- Fork Super Kirby Clash recomp (xtamqispeak/KRTDLRecomp) as base
- SwitchRecomp numeric.h integration (from SKC vendor)
- Capstone AArch64 disassembler
- Basic IR definition & JSON serialization
- IR → C codegen (integer + float + SIMD instructions)
- Unit tests + CI (GitHub Actions: Windows MSVC + Clang, Linux Clang)

### M2: NSO Loading & Control Flow ⬜ PLANNED

- NSO parser (headers, sections, relocations, LZ4) - adapt from SKC
- NCA extractor (with user prod.keys) - adapt from SKC
- Guest memory manager (4GB, W^X, page tables)
- Control flow recovery (jump tables, vtables, indirect branches)
- Unicorn-assisted indirect branch resolution (BLR/BR)
- E2E test: Load SKC NSO modules, verify ~79k function translation

### M3: HLE Service Framework ⬜ PLANNED

- Service registry (from SKC)
- sm: Service Manager
- fs: Filesystem (RomFS/ExeFS loaders) - from SKC
- am: Application Manager (stub)
- time: / set: System services
- hid: Input (SDL3)
- Threading SVCs (create_thread, join, sleep)

### M4: NVN Shader Translation ⬜ PLANNED

- Maxwell bytecode parser
- SPIR-V generator (Ryujinx nxnative adaptation from SKC/LASRecomp)
- Shader reflection & resource bindings
- Pipeline cache generation (install-time)
- Variant preparation (no runtime stutter)

### M5: NVN → Vulkan Runtime ⬜ PLANNED

- Command buffer parsing (Maxwell FIFO) - from SKC
- Resource management (textures, buffers, samplers, shaders)
- PSO mapping (pipeline creation from shader reflection)
- Draw/dispatch translation (DRAW_ARRAYS, DRAW_ELEMENTS, DISPATCH)
- Synchronization (barriers, events, fences, semaphores, queries)
- Compute pipeline support (if needed)
- VMA integration (Vulkan Memory Allocator)
- Descriptor set management + dynamic updates
- Generator integration: CommandBufferParser + NVN replay C++ generation

### M6: Audio HLE ⬜ PLANNED

- audren:u Audio Renderer HLE (from SKC)
- audout:u Audio Output (SDL3 backend)
- hwopus: Opus Decoder (libopus)
- Buffer event handling & scheduling
- Audio sink integration (SDL3 Audio)

### M7: ASTC Texture Decoding ⬜ PLANNED

- ASTC LDR decoder (4x4 through 12x12 blocks) - from SKC/LASRecomp
- ASTC → BC7 transcoding at upload time
- BC7 encoder (Mode 6, RGB+A)
- Integration with NVN texture upload pipeline

### M8: KRTDL Module Loader ⬜ PLANNED

- ExeFS directory parser (directory-based loading)
- KRTDLModuleLoader skeleton (load_exefs, get_modules)
- Module type identification (main, rtld, sdk, subsdk0-2, dynsys, dynaudio, dyngfx, dynnvn)
- Real ExeFS file parser (single-file ExeFS container)
- Module dependency resolution & load ordering
- NSO relocation processing
- Module-specific NVN command handling (color LUT, depth clamp - from SKC)

### M9: Dream Land Deluxe Specific (Months 7-12+)

- Game-specific NVN commands / shader features (if any beyond SKC)
- Save data (DISF/DPFS) - adapt from SKC
- 4-player local multiplayer input handling
- Magolor Epilogue / extra mode support
- Color LUT handling (validated by SKC fix)
- Depth clamp (validated by SKC implementation)
- Performance optimization (shader caching, PSO caching)
- 120 FPS mode (frame pacing, validated by SKC experimental mode)
- Wide/ultrawide aspect ratio support

## Success Criteria per Milestone

Each milestone must have:

- Automated tests passing
- Documentation updated (ARCHITECTURE.md, RESEARCH.md)
- Code review completed
- No known critical bugs blocking next milestone
- Validation against Super Kirby Clash where applicable

## Risk Mitigation

- Legal: Zero game code in repo; provenance.toml for user inputs; LEGAL.md + NOTICE
- Technical: Validate against Super Kirby Clash at each graphics milestone
- Schedule: M6 (Audio) + M7 (ASTC) can be parallelized
- Legal compliance: LEGAL.md, NOTICE, provenance.toml, zero game assets in repo
- Engine precedent: Super Kirby Clash recomp provides direct validation baseline

## Parallelization Opportunities

| Milestone | Can Parallelize With |
|-----------|---------------------|
| M3 (HLE Services) | M4 (Shader Translation) |
| M5 (NVN Runtime) | M6 (Audio HLE) |
| M7 (ASTC) | M8 (Module Loader) |
| M9 (Game Specific) | All prior milestones validated |

## Footer

© 2026 - KRTDLRecomp Project