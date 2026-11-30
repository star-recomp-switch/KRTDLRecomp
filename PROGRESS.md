# KRTDLRecomp - Progress Tracker

## Current Status: PRE-ALPHA (Planning Phase)

**Last Updated:** 2026-11-29
**Target Game:** Kirby's Return to Dream Land Deluxe (0100B6701432C000)
**Base Fork:** xtamqispeak/KRTDLRecomp (Super Kirby Clash Recomp)

---

## Milestone Progress

### M1: Foundation ⬜ 0%
- [ ] Repository forked and renamed
- [ ] CMake project configured
- [ ] GitHub Actions CI established
- [ ] Submodules added (lasrecomp, switchrecomp)
- [ ] numeric.h integrated and tested
- [ ] Capstone disassembler integrated
- [ ] Basic IR definition complete
- [ ] IR → C codegen (integer ops)
- [ ] Unit test suite running
- [ ] Python generator scaffold

### M2: NSO Loading & Control Flow ⬜ 0%
- [ ] NSO parser (headers, sections, relocations)
- [ ] LZ4 decompression
- [ ] NCA extractor with prod.keys
- [ ] Guest memory manager (4GB, W^X)
- [ ] Control flow recovery (basic blocks, CFG)
- [ ] Unicorn jump table resolution
- [ ] Unicorn vtable resolution
- [ ] E2E test: SKC NSO → ~79k functions

### M3: HLE Service Framework ⬜ 0%
- [ ] Service registry (CMIF protocol)
- [ ] sm: Service Manager
- [ ] fs: Filesystem (RomFS, ExeFS, saves)
- [ ] am: Application Manager
- [ ] time:/set: System services
- [ ] hid: Input (SDL3)
- [ ] Threading SVCs
- [ ] Validation: Boot SKC main thread

### M4: NVN Shader Translation ⬜ 0%
- [ ] Shader archive parser
- [ ] Maxwell bytecode decoder
- [ ] SPIR-V generator (nxnative)
- [ ] Shader reflection
- [ ] Pipeline cache generation
- [ ] Variant preparation

### M5: NVN → Vulkan Runtime ⬜ 0%
- [ ] Command buffer parser (GPFIFO)
- [ ] Resource management (textures, buffers, shaders)
- [ ] Pipeline state objects
- [ ] Draw/dispatch translation
- [ ] Synchronization primitives
- [ ] VMA integration
- [ ] Validation: SKC title screen render

### M6: Audio HLE ⬜ 0%
- [ ] audren:u Audio Renderer
- [ ] audout:u Audio Output (SDL3)
- [ ] hwopus: Opus Decoder (libopus)
- [ ] Buffer event handling
- [ ] Validation: SKC audio

### M7: ASTC Texture Decoding ⬜ 0%
- [ ] ASTC LDR decoder (all block sizes)
- [ ] ASTC → BC7 transcoding
- [ ] BC7 encoder (Mode 6)
- [ ] NVN texture upload integration

### M8: KRTDL Module Loader ⬜ 0%
- [ ] ExeFS directory parser
- [ ] Module type identification
- [ ] Real ExeFS file parser
- [ ] Dependency resolution & load order
- [ ] NSO relocation processing
- [ ] Module-specific NVN commands (color LUT, depth clamp)

### M9: Dream Land Deluxe Specific ⬜ 0%
- [ ] 4-player local multiplayer input
- [ ] Magolor Epilogue support
- [ ] Save data (DISF/DPFS)
- [ ] Movie playback (FFmpeg)
- [ ] Color LUT fix (validated from SKC)
- [ ] Depth clamp (validated from SKC)
- [ ] 120 FPS mode (validated from SKC)
- [ ] Ultrawide support
- [ ] Full game validation

---

## Component Status Detail

### Runtime (src/)

| Component | Status | Notes |
|-----------|--------|-------|
| HLE Service Registry | ⬜ Not started | Based on SKC |
| sm: Service Manager | ⬜ Not started | |
| fs: Filesystem | ⬜ Not started | RomFS/ExeFS/Saves |
| nvn: NVN Graphics | ⬜ Not started | Command parser + Vulkan |
| audren:/audout:/hwopus: | ⬜ Not started | Audio HLE |
| hid: Input | ⬜ Not started | SDL3 |
| Memory Manager | ⬜ Not started | 4GB W^X |
| Threading SVCs | ⬜ Not started | |

### Generator (tools/)

| Component | Status | Notes |
|-----------|--------|-------|
| CLI / Argument Parsing | ⬜ Not started | |
| prod.keys Parser | ⬜ Not started | |
| NCA/NSO Extractor | ⬜ Not started | |
| Capstone Disassembler | ⬜ Not started | |
| SwitchRecomp IR Translator | ⬜ Not started | Submodule |
| IR → C Codegen | ⬜ Not started | Submodule |
| Shader Translator | ⬜ Not started | nxnative adaptation |
| PyInstaller Spec | ⬜ Not started | Standalone exe |

### Build System

| Component | Status | Notes |
|-----------|--------|-------|
| CMake (Runtime) | ⬜ Not started | |
| CMake (Generated Game) | ⬜ Not started | Template |
| GitHub Actions CI | ⬜ Not started | Windows + Linux |
| Zig cc Integration | ⬜ Not started | |

---

## Validation Checklist

### Super Kirby Clash (Regression Baseline)
- [ ] Generator parses SKC ExeFS
- [ ] NSO modules translate to C
- [ ] Compiles with Zig cc
- [ ] Runtime boots to title screen
- [ ] Village gameplay works
- [ ] First battle works
- [ ] Audio plays
- [ ] Saves work
- [ ] 120 FPS mode toggles

### Kirby's Return to Dream Land Deluxe (Target)
- [ ] Generator parses KRTDL ExeFS
- [ ] All NSO modules identified
- [ ] Module count matches expectation
- [ ] Compiles without errors
- [ ] Runtime boots to title screen
- [ ] Green Greens (1-1) playable
- [ ] Boss battles work
- [ ] Magolor Epilogue accessible
- [ ] 4-player local co-op works
- [ ] All copy abilities functional
- [ ] Movies play
- [ ] Saves work correctly

---

## Known Blockers

| Blocker | Status | Resolution Plan |
|---------|--------|-----------------|
| No user game dump yet | ⚠️ Blocking | Need community member with dumped files |
| SwitchRecomp GPL-3.0 licensing | 📋 Tracked | Keep as build-time only submodule |
| Build ID allowlist empty | 📋 Tracked | Populate from first successful dumps |
| Movie playback untested | 📋 Tracked | Defer to M9, optional feature |

---

## Metrics

| Metric | Target | Current |
|--------|--------|---------|
| NSO Modules Supported | 10+ | 0 |
| Functions Translated (SKC) | ~79,000 | 0 |
| Functions Translated (KRTDL) | ~80-100,000 | 0 |
| HLE Services Implemented | 8+ | 0 |
| NVN Commands Handled | 50+ | 0 |
| Shaders Translated | 100+ | 0 |
| Unit Test Coverage | >80% | 0% |
| CI Build Time | <15 min | N/A |

---

## Timeline Projection

| Milestone | Est. Start | Est. Complete | Confidence |
|-----------|------------|---------------|------------|
| M1: Foundation | Week 1 | Week 3 | High |
| M2: NSO/Control Flow | Week 3 | Week 5 | High |
| M3: HLE Services | Week 5 | Week 8 | High |
| M4: Shader Translation | Week 7 | Week 10 | Medium |
| M5: NVN Runtime | Week 9 | Week 14 | Medium |
| M6: Audio | Week 12 | Week 15 | High |
| M7: ASTC Textures | Week 13 | Week 15 | High |
| M8: Module Loader | Week 14 | Week 17 | Medium |
| M9: Game Specific | Week 16 | Week 24+ | Medium |

**Total Estimated: 20-28 weeks (5-7 months) for MVP**

---

## Recent Activity

| Date | Activity |
|------|----------|
| 2026-11-29 | Feasibility research completed (RESEARCH.md) |
| 2026-11-29 | Architecture documented (ARCHITECTURE.md) |
| 2026-11-29 | Roadmap created (ROADMAP.md) |
| 2026-11-29 | Legal policy established (LEGAL.md) |
| 2026-11-29 | Build prerequisites documented (PREREQUISITES.md) |
| 2026-11-29 | Build instructions written (BUILD.md) |
| 2026-11-29 | Task tracker created (TODO.md) |
| 2026-11-29 | Contributing guide written (CONTRIBUTING.md) |
| 2026-11-29 | Troubleshooting guide created (TROUBLESHOOTING.md) |
| 2026-11-29 | Handoff notes prepared (HANDOFF.md) |
| 2026-11-29 | This progress tracker created (PROGRESS.md) |

---

## Next Actions

1. **Immediate:** Fork xtamqispeak/KRTDLRecomp, rename to KRTDLRecomp
2. **Week 1:** Set up CI, integrate submodules, validate build
3. **Week 1-2:** Obtain user game dump for NSO validation
4. **Week 2-3:** Implement M1 Foundation tasks
5. **Ongoing:** Update this tracker with each milestone completion

---

*Update this file after each milestone completion. Track blockers in GitHub Issues.*