# KRTDLRecomp - Task Tracker

## Milestone 1: Foundation

### Build System & Core Infrastructure
- [ ] Initialize git repository with MIT license
- [ ] Set up CMake project (C++20, Ninja generator)
- [ ] Configure GitHub Actions CI (Windows MSVC, Linux Clang, macOS Clang)
- [ ] Add vendor/lasrecomp as git submodule (from peiikai/LASRecomp)
- [ ] Add vendor/switchrecomp as git submodule (from kaiyao7/SwitchRecomp)
- [ ] Integrate SwitchRecomp numeric.h into build
- [ ] Verify numeric.h compiles and passes unit tests
- [ ] Set up Capstone AArch64 disassembler integration
- [ ] Define basic IR structure (JSON serializable)
- [ ] Implement IR → C codegen for integer instructions
- [ ] Add unit tests for numeric layer (integer, FP32, FP64)
- [ ] Add decoder tests against canonical ARM64 encodings

### Python Generator Scaffold
- [ ] Create generator entry point (tools/gen.py)
- [ ] Set up PyInstaller spec for standalone executable
- [ ] Add requirements-build.txt with pinned dependencies
- [ ] Implement CLI argument parsing (exefs, romfs, keys, output)
- [ ] Add input validation (prod.keys format, ExeFS structure, RomFS structure)
- [ ] Implement Title ID verification (0100B6701432C000)
- [ ] Add build_info.json output

---

## Milestone 2: NSO Loading & Control Flow

### NSO/NCA Parser
- [ ] Implement NSO header parsing (magic, version, offsets, sizes)
- [ ] Implement NSO section parsing (.text, .rodata, .data, .bss)
- [ ] Implement NSO relocation parsing (relative, absolute, page-relative)
- [ ] Add LZ4 decompression support for compressed NSOs
- [ ] Implement NCA parser (for packed ExeFS)
- [ ] Add prod.keys integration for NCA decryption (AES-XTS)
- [ ] Verify against Super Kirby Clash NSO modules

### Guest Memory Manager
- [ ] Implement 4GB page table (4KB pages)
- [ ] Add W^X permission tracking per page
- [ ] Implement NSO module loading with relocations
- [ ] Add BSS zeroing
- [ ] Add memory mapping for RomFS (read-only)
- [ ] Add heap allocator for game allocations

### Control Flow Recovery
- [ ] Basic block formation from disassembly
- [ ] CFG construction (direct branches, calls, returns)
- [ ] Indirect branch identification (BLR/BR, CBZ/CBNZ, TBZ/TBNZ)
- [ ] Unicorn-assisted jump table resolution
- [ ] Unicorn-assisted vtable resolution
- [ ] Function pointer analysis
- [ ] Switch statement detection

### End-to-End Test
- [ ] Load SKC main NSO
- [ ] Translate to C
- [ ] Compile with Zig cc
- [ ] Verify function count (~79k expected)
- [ ] Run numeric equivalence tests

---

## Milestone 3: HLE Service Framework

### Service Registry
- [ ] Implement CMIF protocol (HeaderData, SpecialHeaderData)
- [ ] Service registration/lookup (sm:)
- [ ] Domain multiplexing
- [ ] MITM support for debugging

### Core Services
- [ ] sm: Service Manager (GetService, RegisterService)
- [ ] fs: Filesystem (RomFS read, ExeFS access, save data)
- [ ] am: Application Manager (lifecycle stubs)
- [ ] time: / set: System time & settings
- [ ] hid: Input (SDL3 integration - keyboard, gamepad)
- [ ] Threading SVCs (CreateThread, WaitSynchronization, etc.)
- [ ] Event/Mutex/ConditionVariable SVCs

### Validation
- [ ] Boot to main thread (SKC main NSO)
- [ ] Mount RomFS and read test file
- [ ] Service call logging (KRTDLRECOMP_TRACE_SVC=1)

---

## Milestone 4: NVN Shader Translation

### Shader Extraction
- [ ] Parse RomFS shader archives
- [ ] Identify Maxwell bytecode format
- [ ] Extract vertex/fragment/compute shaders

### SPIR-V Translation
- [ ] Adapt Ryujinx nxnative Maxwell decoder
- [ ] Implement SPIR-V generation from nxnative IR
- [ ] Handle NVN-specific intrinsics (texture, sampler, etc.)
- [ ] Shader reflection (bindings, push constants, attributes)
- [ ] Generate variant permutations

### Pipeline Cache
- [ ] Serialize VkPipelineCache
- [ ] Install-time pipeline compilation
- [ ] Validate against SKC shader fixtures

---

## Milestone 5: NVN → Vulkan Runtime

### Command Buffer Parser
- [ ] Maxwell GPFIFO format parser
- [ ] Opcode decoding (SET_OBJECT, SET_DATA, CALL, JUMP, etc.)
- [ ] Subroutine handling
- [ ] Conditional execution

### Resource Management
- [ ] Texture: NVN → VkImage + VkImageView + VkSampler
- [ ] ASTC → BC7 transcoding (from SKC/LASRecomp)
- [ ] Buffer: NVN → VkBuffer + VmaAllocation
- [ ] Shader: SPIR-V → VkShaderModule
- [ ] Sampler: NVN state → VkSampler

### Pipeline State Objects
- [ ] Graphics pipeline creation from NVN state
- [ ] Compute pipeline creation
- [ ] Dynamic state (viewport, scissor, blend, stencil)
- [ ] Specialization constants for push constants
- [ ] Pipeline cache integration

### Draw/Dispatch Translation
- [ ] DRAW_ARRAYS / DRAW_ELEMENTS
- [ ] DISPATCH (compute)
- [ ] Index/vertex buffer binding
- [ ] Descriptor set updates

### Synchronization
- [ ] Fences, Events, Semaphores
- [ ] Barriers (memory, image layout)
- [ ] Timeline semaphores (if available)

### Memory Management
- [ ] VMA integration
- [ ] 4GB guest → host mapping
- [ ] Dedicated vs suballocated memory

### Validation
- [ ] Render first triangle (synthetic)
- [ ] SKC title screen
- [ ] KRTDL title screen

---

## Milestone 6: Audio HLE

### audren:u (Audio Renderer)
- [ ] Voice management (allocate, free, start, stop)
- [ ] Mixing (volume, pan, pitch)
- [ ] Buffer updates (RequestUpdate)
- [ ] Rendering time limit

### audout:u (Audio Output)
- [ ] SDL3 audio device initialization
- [ ] Ring buffer for AudioOutBuffer
- [ ] Buffer event callbacks (RegisterBufferEvent)
- [ ] Volume control

### hwopus (Opus Decoder)
- [ ] libopus integration
- [ ] DecodeInterleaved implementation
- [ ] Frame size handling

### Validation
- [ ] SKC audio playback
- [ ] KRTDL audio playback

---

## Milestone 7: ASTC Texture Decoding

- [ ] ASTC LDR decoder (4x4 through 12x12 blocks)
- [ ] ASTC → BC7 transcoding at upload time
- [ ] BC7 encoder (Mode 6, RGB+A)
- [ ] Integration with NVN texture upload
- [ ] Validation against SKC texture fixtures

---

## Milestone 8: KRTDL Module Loader

- [ ] ExeFS directory parser
- [ ] KRTDLModuleLoader (load_exefs, get_modules)
- [ ] Module type identification (main, rtld, sdk, subsdk0-2, dynsys, dynaudio, dyngfx, dynnvn)
- [ ] Real ExeFS file parser (single-file container)
- [ ] Module dependency resolution & load ordering
- [ ] NSO relocation processing
- [ ] Module-specific NVN command handling (color LUT, depth clamp)

---

## Milestone 9: Dream Land Deluxe Specific

### Game-Specific Features
- [ ] 4-player local multiplayer input
- [ ] Magolor Epilogue mode support
- [ ] Extra modes (Challenge, etc.)
- [ ] Save data (DISF/DPFS with AES-CMAC)
- [ ] Movie playback (FFmpeg integration)

### Graphics Fixes (from SKC)
- [ ] Color LUT 3D texture layout fix
- [ ] Depth clamp implementation
- [ ] Mipmap query shader support
- [ ] Framebuffer sRGB handling

### Performance
- [ ] Shader caching
- [ ] PSO caching
- [ ] 120 FPS mode (frame pacing)
- [ ] Ultrawide aspect ratio support

### Validation
- [ ] Complete first level (Green Greens)
- [ ] Boss battle (Whispy Woods)
- [ ] Magolor Epilogue completion
- [ ] 4-player local co-op
- [ ] Save/load cycles
- [ ] All copy abilities functional

---

## Ongoing / Polish

### Testing
- [ ] Unit test coverage > 80% for core components
- [ ] Integration tests for each HLE service
- [ ] Fuzzing for NSO parser
- [ ] Regression test suite for SKC compatibility

### Documentation
- [ ] ARCHITECTURE.md complete
- [ ] RESEARCH.md complete
- [ ] BUILD.md complete
- [ ] TROUBLESHOOTING.md complete
- [ ] CONTRIBUTING.md complete
- [ ] API documentation for runtime

### Distribution
- [ ] Windows installer (NSIS/Inno Setup)
- [ ] Linux AppImage
- [ ] macOS .app bundle (future)
- [ ] Auto-update mechanism

### Legal
- [ ] LEGAL.md complete
- [ ] NOTICE file with all licenses
- [ ] THIRD-PARTY-NOTICES.txt
- [ ] Provenance.toml for CI

---

## Nice to Have / Future

- [ ] Metal backend for macOS (via MoltenVK or native)
- [ ] Android port (via LASRecomp Android reference)
- [ ] iOS port (via LASRecomp iOS reference)
- [ ] Steam Deck verified build
- [ ] Randomizer integration (like LASRecomp)
- [ ] Mod loader support
- [ ] Netplay (local wireless emulation)

---

## Dependency Tracking

### Upstream Repositories to Monitor

| Repo | Purpose | Update Policy |
|------|---------|---------------|
| peiikai/LASRecomp | Base runtime, shader translator, NVN→Vulkan | Track main, vendor updates |
| kaiyao7/SwitchRecomp | IR, codegen, numeric.h | Track main, submodule updates |
| xtamqispeak/KRTDLRecomp | SKC validation baseline | Track for engine-specific fixes |
| Ryujinx/Ryujinx | nxnative shader decoder | Track for shader improvements |
| libsdl-org/SDL | SDL3 updates | Pin to stable releases |
| KhronosGroup/Vulkan-Docs | Vulkan spec | As needed |

---

## Notes

- Tasks marked with 🔄 are parallelizable
- Tasks marked with ⚠️ have known risks
- Tasks marked with ✅ are validated by SKC recomp
- Priority: M1-M3 (core), M4-M5 (graphics), M6-M7 (audio/texture), M8-M9 (game-specific)