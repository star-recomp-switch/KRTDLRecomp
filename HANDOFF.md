# KRTDLRecomp - Development Handoff Notes

## Purpose

This document captures critical context for developers picking up this project. It supplements the formal documentation.

---

## Critical Architectural Decisions

### 1. Fork Strategy: Super Kirby Clash Recomp as Base

**Decision:** Fork `xtamqispeak/KRTDLRecomp` (MIT) rather than starting from scratch.

**Rationale:**
- Same engine family (HAL Laboratory, Title ID prefix 01003FB00...)
- Working alpha: title screen → first battle verified
- Already vendors LASRecomp runtime
- MIT license compatible
- 79,391 functions from 3 modules proven translatable

**Action Items:**
- Fork repo → rename to KRTDLRecomp
- Update Title ID: `01003FB00C5A8000` → `0100B6701432C000`
- Update all "KRTDLRecomp" → "KRTDLRecomp" branding
- Verify NSO module list matches Dream Land Deluxe

### 2. SwitchRecomp as Submodule (GPL-3.0)

**Decision:** Use SwitchRecomp (kaiyao7/SwitchRecomp) as git submodule for IR/codegen/numeric.h.

**Rationale:**
- Most advanced AArch64→IR→C pipeline
- 295+ tests passing
- numeric.h provides bit-exact AArch64 semantics
- GPL-3.0 only affects build-time tools, not runtime

**Integration:**
- `vendor/switchrecomp/` submodule
- Build numeric.h as static library
- Link generator against it
- Runtime does NOT link SwitchRecomp code

### 3. Python Generator + PyInstaller (Like LASRecomp/SKC)

**Decision:** Python for generator, PyInstaller for standalone executable.

**Rationale:**
- Matches LASRecomp/SKC proven model
- Capstone/Unicorn/python-lz4 have good Python bindings
- Easy to distribute standalone .exe for end users
- Fast iteration during development

### 4. Zig cc for Host Compilation

**Decision:** Use Zig cc (Clang/LLD) as primary compiler for generated game code.

**Rationale:**
- Cross-platform consistent behavior
- Used by LASRecomp successfully
- No MSVC/Clang version mismatches
- Built-in cross-compilation support

---

## Key Technical Context

### Title ID & Game Identification

```
Kirby's Return to Dream Land Deluxe
Title ID: 0100B6701432C000
GameTDB: A2JYA
Region: All (region-free)
Versions: 1.0.0 (launch), 1.0.1, 1.1.0 (likely)
```

### Expected NSO Modules (Based on SKC + Switch Games)

| Module | Purpose | Expected |
|--------|---------|----------|
| `main` | Game executable | ✅ Required |
| `main.npdm` | Metadata/permissions | ✅ Required |
| `rtld` | Runtime loader | ✅ Required |
| `sdk` | Nintendo SDK | ✅ Required |
| `subsdk0` | Subsystem SDK 0 | ✅ Likely |
| `subsdk1` | Subsystem SDK 1 | ✅ Likely |
| `subsdk2` | Subsystem SDK 2 | ✅ Likely |
| `dynsys` | Dynamic system | ✅ Likely |
| `dynaudio` | Audio subsystem | ✅ Likely |
| `dyngfx` | Graphics subsystem | ✅ Likely |
| `dynnvn` | NVN subsystem | ✅ Likely |

**Note:** SKC has 3 modules (main, rtld, sdk). Dream Land Deluxe likely has more due to single-player content.

### Build ID Tracking

Tested SKC Build ID: `c9649e053bd7be2751ef0b00e7c03f5d59695b94` (prefix)

Dream Land Deluxe Build IDs: **Unknown** — need user dumps to populate allowlist.

### Graphics Pipeline Differences (KRTDL vs SKC)

| Feature | SKC | KRTDL | Status |
|---------|-----|-------|--------|
| 2.5D platformer | ✅ | ✅ | Same |
| Color LUT (3D texture) | ✅ Fixed | ✅ Same fix | ✅ |
| Depth clamp | ✅ Implemented | ✅ Same | ✅ |
| Mipmap query shaders | ✅ Supported | ✅ Likely | 🔍 |
| Particle compute shaders | ❓ | ✅ Likely | 🔍 |
| Movie playback | ❌ | ✅ Yes | 🆕 |
| 4-player local | ✅ 1P only | ✅ 4P | 🆕 |
| Magolor Epilogue | ❌ | ✅ Yes | 🆕 |

---

## Development Environment Setup

### Required for Contributors

```bash
# Windows (MSYS2 UCRT64)
pacman -S mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-cmake \
          mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-SDL3 \
          mingw-w64-ucrt-x86_64-vulkan-headers mingw-w64-ucrt-x86_64-vulkan-loader \
          mingw-w64-ucrt-x86_64-vulkan-memory-allocator mingw-w64-ucrt-x86_64-opus \
          mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-zstd \
          mingw-w64-ucrt-x86_64-capstone mingw-w64-ucrt-x86_64-nlohmann-json \
          mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-lz4 \
          git python3 unzip

# Zig
# Download from https://ziglang.org/download/ and add to PATH

# Python deps
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements-build.txt
```

### Recommended IDE Setup

- **VS Code** with extensions:
  - C/C++ (Microsoft)
  - CMake Tools
  - Python
  - clang-format
  - GitLens

- **CLion** (full CMake support)

---

## Testing Strategy

### Validation Targets (Priority Order)

1. **Super Kirby Clash** — Must continue to work (regression baseline)
   - Title screen → Village → First battle
   - Audio, saves, 120 FPS mode

2. **Kirby's Return to Dream Land Deluxe** — Primary target
   - Title screen → Green Greens (Level 1-1) → Boss → Magolor Epilogue
   - 4-player local co-op
   - All copy abilities

### Test Fixtures (No Game Files Needed)

- Synthetic NSO modules (minimal .text/.data)
- Known ARM64 instruction sequences → expected IR → expected C
- Maxwell shader bytecode fixtures → expected SPIR-V
- NSO parser test vectors
- numeric.h bit-exactness tests vs Unicorn

### CI Pipeline

```yaml
# .github/workflows/ci.yml
jobs:
  build-test:
    runs-on: [windows-latest, ubuntu-latest]
    steps:
      - Build toolchain
      - Run unit tests (numeric, decoder, IR, codegen)
      - Run integration tests (NSO parser, shader translator)
      - Build SKC test fixture (if available)
```

---

## Known Risks & Mitigations

| Risk | Likelihood | Impact | Mitigation |
|------|------------|--------|------------|
| Dream Land NSO modules differ significantly from SKC | Medium | High | Validate early with user dump; design module loader to be flexible |
| New NVN commands not in SKC | Low | Medium | NVN command parser extensible; log unknown commands |
| Shader complexity higher than SKC | Low | Medium | Shader translator based on nxnative (full Maxwell ISA) |
| Movie playback (FFmpeg) integration | Medium | Low | Optional feature; can defer |
| 4-player input handling | Low | Low | SDL3 supports multiple controllers |
| Legal action from Nintendo | Low | Critical | Zero game code in repo; follow LASRecomp/SKC precedent |

---

## Immediate Next Steps (Week 1-2)

1. **Fork & Rename**
   - Fork xtamqispeak/KRTDLRecomp
   - Global rename: KRTDLRecomp → KRTDLRecomp
   - Update Title ID constants

2. **Validate NSO Parsing**
   - Get user ExeFS dump
   - Run generator --verify-only
   - Confirm module list and sizes

3. **Establish CI**
   - GitHub Actions for Windows/Linux
   - Unit test pipeline

4. **Documentation Sync**
   - Update all .md files with KRTDL specifics
   - Create CONTRIBUTING.md, CODE_OF_CONDUCT.md

---

## Contacts & Resources

### Upstream Repositories (Watch for Updates)

| Repo | Purpose | Watch |
|------|---------|-------|
| xtamqispeak/KRTDLRecomp | Base fork | Releases, main |
| peiikai/LASRecomp | Runtime vendor | Releases, main |
| kaiyao7/SwitchRecomp | IR/codegen | Releases, main |
| Ryujinx/Ryujinx | Shader translator | nxnative changes |

### Documentation References

- [Switchbrew](https://switchbrew.org/) — Hardware/OS docs
- [REWiki](https://gitlab.com/REWiki/rewiki) — File formats
- [envytools](https://github.com/envytools/envytools) — Maxwell ISA
- [Vulkan Spec](https://registry.khronos.org/vulkan/specs/1.3/) — API reference

---

## Handoff Checklist

When handing off to another developer:

- [ ] Repository forked and renamed
- [ ] Submodules initialized (lasrecomp, switchrecomp)
- [ ] CI pipeline running
- [ ] User ExeFS/RomFS dump obtained for testing
- [ ] Generator validates dump successfully
- [ ] NSO module list documented
- [ ] Build ID recorded
- [ ] All .md files updated for KRTDL
- [ ] Legal review completed (LEGAL.md, NOTICE, THIRD-PARTY-NOTICES.txt)
- [ ] First contributor onboarded

---

*This document should be updated as the project evolves. Last updated: 2026-11-29*