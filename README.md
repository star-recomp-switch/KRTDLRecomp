# KRTDLRecomp

Static recompilation research pipeline for Nintendo Switch software, targeting
**Kirby's Return to Dream Land Deluxe** (title ID `01006b601380e000`) and other
titles through game profiles.

> **Status: early research pipeline.** The generator reads real game dumps and
> NSP packages, decodes NSO code to IR, emits C, and translates shaders. It
> does **not** produce a runnable game yet. The generated `main.c` is a
> placeholder, the translation is not split into functions, and the runtime is
> incomplete. See [Current limitations](#current-limitations) and
> [Calling the real entry point](#calling-the-real-entry-point).

## Legal — read first

This repository contains **no Nintendo copyrighted material**.

- No game dumps, NSP/XCI files, NCAs or tickets.
- No game assets (models, textures, audio, shader binaries from games).
- No firmware, `prod.keys`, title keys or master keys.

All game files and keys must come from your own dump of a game and console you
own. The loader reads them from paths you give at runtime; keys and game data
are never copied into the repository. See [LEGAL.md](LEGAL.md) for the full
policy.

## What works today

### Verified on a real KRTDL NSP

- The generic loader opens a real 5.3 GB NSP, selects the Program NCA for the
  profile title ID, decrypts the ticket title key and NCA sections with the
  user's `prod.keys`, and extracts ExeFS and RomFS.
- Extracted `main`, `rtld`, `sdk`, `subsdk0` and `main.npdm` match a separately
  extracted dump byte for byte. All 6,084 RomFS files match.
- The NSO parser decodes all four ExeFS modules (`main`, `rtld`, `sdk`,
  `subsdk0`).
- Entry-point detection returns `0x7100000000` (main NSO `.text` memory offset
  is 0).
- The generator completes and writes module C files, 30 shader SPIR-V files,
  a registration header, provenance, and a placeholder `main.c`.

### Components in this repository

- **Game-file loader** (`src/loader`, `include/krdtl/game/`): PFS0 (NSP),
  HFS0/XCI, NCA headers and sections (AES-XTS, AES-CTR, plaintext), tickets,
  NPDM, key sets, ExeFS/RomFS extraction, and JSON game profiles.
- **NSO parser** (`src/nso`): LZ4 decompression of text/rodata/data, section
  hashes, and memory offsets.
- **Entry-point detection** (`src/loader/nso_entry.cpp`): reads the NSO0 header
  and computes `load_base + .text memory offset`.
- **Translator and code generator** (`src/gen`, `vendor/switchrecomp`):
  AArch64 → typed IR → C11 using the vendored SwitchRecomp libraries. A single
  `.text` buffer becomes one IR function (see limitations).
- **Shader tools** (`src/shader`): parses shader files and emits SPIR-V.
- **Runtime pieces** (`src/rt`, `src/hle`, `src/nvn`, `src/bfres`, `src/kfl`,
  `src/translator`): CPU state/helpers, HLE service skeleton, NVN command
  buffer translation, BFRES texture parsing with ASTC decoding and BC7
  encoding, KFL module support, and a Capstone-based decoder.
- **GUI target** (`src/gui`, `krdtl_gui`) and test suites (`tests/`).

## Requirements

### Windows (MSYS2 UCRT64)

Install [MSYS2](https://www.msys2.org/) and run these commands in the **UCRT64**
terminal (not cmd or PowerShell):

```bash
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

### Linux (Ubuntu/Debian)

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential clang cmake ninja-build pkg-config \
  libsdl2-dev libvulkan-dev libopus-dev \
  libavcodec-dev libavformat-dev libavfilter-dev libavutil-dev \
  libswresample-dev libswscale-dev \
  libzstd-dev libcapstone-dev nlohmann-json3-dev \
  libssl-dev liblz4-dev git python3 unzip
```

CMake 3.25 or newer and a C++20 compiler are required. Submodules must be
checked out.

## Build

```bash
git submodule update --init --recursive

cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

You can also use `./build.sh` (Linux/MSYS2) or `build.bat` (Windows). The build
creates:

- `build/bin/krdtl_gen.exe` (Windows) or `build/bin/krdtl_gen` (Linux)
- `build/bin/krdtl_gui.exe` or `build/bin/krdtl_gui`
- Static libraries in `build/lib/`

### Run the tests

```bash
ctest --test-dir build --output-on-failure
```

Some tests use a real game dump when it is present and skip otherwise. Set
these environment variables to point at your own extracted files:

| Variable | Meaning |
| --- | --- |
| `KRTDL_EXEFS_PATH` | Directory containing `main`, `rtld`, `sdk`, `subsdk0`, `main.npdm` |
| `KRTDL_ROMFS_PATH` | Extracted RomFS directory |
| `KRTDL_SAVE_PATH` | Scratch directory for save-file tests |

The loader tests (`krdtl_loader_unit`) use synthetic packages and keys and do
not need a game dump.

## Using the generator

```bash
# From an NSP or XCI package (needs your own prod.keys)
./build/bin/krdtl_gen \
  --game /path/to/game.nsp \
  --profile profiles/krtdl.json \
  --keys /path/to/prod.keys \
  --extract /path/to/work \
  --out /path/to/output

# From an extracted game directory (ExeFS/ + RomFS/, or a directory with main)
./build/bin/krdtl_gen \
  --game /path/to/game-dir \
  --profile profiles/krtdl.json \
  --keys /path/to/prod.keys \
  --out /path/to/output

# From separate ExeFS and RomFS directories
./build/bin/krdtl_gen \
  --exefs /path/to/ExeFS \
  --romfs /path/to/RomFS \
  --keys /path/to/prod.keys \
  --out /path/to/output
```

| Option | Meaning |
| --- | --- |
| `--exefs <path>` | ExeFS directory (use with `--romfs` instead of `--game`) |
| `--romfs <path>` | RomFS directory (required with `--exefs`) |
| `--game <path>` | Game directory, `.nsp` package or `.xci` package |
| `--keys <path>` | Path to your `prod.keys`; required for NSP/XCI packages |
| `--profile <path>` | Game profile JSON; defaults to the built-in KRTDL profile |
| `--extract <path>` | Work directory for unpacked package files; default `<out>/extracted` |
| `--out <path>` | Output directory (required; note the name is `--out`, not `--output`) |
| `-v`, `--verbose` | Print resolved input paths |
| `-h`, `--help` | Show usage |

`--game` detects the source type:

- **Directory**: looks for `ExeFS/` or `exefs/` (or `main` directly) and an
  optional `RomFS/` or `romfs/`.
- **NSP**: PFS0 container with a Program NCA and a ticket. The loader picks the
  Program NCA whose program ID matches the profile title ID, decrypts the
  ticket title key with `titlekek_XX`, decrypts the NCA sections, and extracts
  ExeFS and RomFS.
- **XCI**: reads the card header (`HEAD` magic), the root HFS0 partition and
  the `secure` partition. XCI support is covered by synthetic fixture tests;
  it has not yet been tested with a real XCI file.

### Game profiles

Profiles live in `profiles/`. If `--profile` is not given, the built-in KRTDL
profile is used.

| Field | Description |
| --- | --- |
| `title_id` | 16 hex digit title ID (required; must match `main.npdm` and the NCA) |
| `title_name` | Display name written to provenance |
| `platform` | `switch1` (default) or `switch2` |
| `region` | Region string (default `ALL`) |
| `graphics` | `auto`, `maxwell` (NVN, default for KRTDL) or `ampere` (NVN2) |
| `entry_point` | Optional entry override as hex string or number. Omit it (or use 0) to detect it from the main NSO `.text` memory offset. The detected address is `0x7100000000 + text_memory_offset`. |
| `modules` | ExeFS module names to translate; must include `main` |
| `patches` | Optional string map reserved for per-game settings |

Example `profiles/krtdl.json`:

```json
{
  "title_id": "01006b601380e000",
  "title_name": "Kirby's Return to Dream Land Deluxe",
  "platform": "switch1",
  "region": "ALL",
  "graphics": "maxwell",
  "modules": ["main", "rtld", "sdk", "subsdk0"]
}
```

## Generator output

```text
<out>/
  main.c                 placeholder host entry (sets ctx.pc, does not call code)
  registration.h         generated function declarations and RegisterAllFunctions()
  provenance.toml        profile, source paths, entry point, counts; no key values
  <module>/
    <module>.h           module header
    0_<module>.c, 1_...  generated C from SwitchRecomp codegen
  shaders/
    main_shader_0.spv    translated shaders (30 for KRTDL)
  pipeline_cache.bin     small placeholder file
  modules/               empty directory
  extracted/             package work directory (or the path given to --extract)
    exefs/
    romfs/
```

`provenance.toml` records the profile, entry point, module paths and counts,
and the shader count. It stores the keys file path, not key material.

## Current limitations

These limits were observed with the KRTDL NSP (`01006b601380e000`):

1. **One function per module.** `Generator::ProcessModule` calls
   `sr::translator::Translate` once on the entire `.text` section. That
   translator creates exactly one IR function and one basic block and decodes
   every 32-bit word linearly. It does no function discovery, symbol lookup,
   prologue scan or jump-table analysis. Main's 17,870,576-byte `.text`
   therefore becomes one 350+ MB C file with about 4.7 million labeled IR
   instructions. `SplitAndWriteCCode` cannot split a single function and also
   mistakes C prototypes in the codegen preamble for function starts.
2. **Incomplete control flow and instruction coverage.** In the generated main
   module:
   - `BL` becomes `sr_rt_call(ctx, target)`, which is currently a stub that
     only updates `pc` and `x30` (about 179,000 call sites).
   - `RET` becomes a plain `return;`.
   - `CBZ`/`CBNZ` still emit placeholder `goto bb_0` / `goto bb_1` branches.
   - About 825,000 instructions emit `/* unimplemented opcode */`
     placeholders that do nothing.
3. **Generated C does not match the headers or registration.** Codegen emits
   `fn_<hex>(GuestContext* ctx)`, while the generator headers and
   `registration.h` declare `fn_<module>_<hex>(SrCpuState* ctx)`.
   `registration.h` is not included anywhere. All four modules are translated
   with the same base address (`0x7100000000 + 0`), so their function addresses
   collide. The generator does not emit a working `CMakeLists.txt` (a template
   exists in `generated_CMakeLists.txt.template` but is not copied), and the
   module C output would not build as-is.
4. **`main.c` is a placeholder.** It initializes `GuestContext`, sets
   `ctx.pc` to the detected entry point, prints a message and returns. It never
   calls a translated function.
5. **Runtime helpers are stubs.** `sr_rt_guest_to_host` returns `nullptr`,
   `sr_cpu_execute` returns 0, `sr_rt_call` does not dispatch to generated
   code, and `sr_rt_register_function` does nothing. Any generated load/store
   would dereference a null pointer.
6. **No image loading or relocations.** `NsoParser::read_relocations` is a
   stub and the generator does not map NSO segments into guest memory or apply
   relocations. NSO sections are parsed, not loaded.
7. **Shader container parsing falls back.** On KRTDL, NVN shader container
   parsing failed for the 30 `.bfsha` files and the generator fell back to raw
   Maxwell bytecode before emitting SPIR-V. The output has not been validated
   in a renderer.
8. **Real XCI untested.** NSP was tested with a real dump; XCI is covered only
   by synthetic unit tests.

## Calling the real entry point

The entry point for the main module is the start of its `.text` segment in
guest memory:

```text
entry = load_base + main_nso.text_memory_offset
```

SwitchRecomp's convention uses `load_base = 0x7100000000`; KRTDL's `.text`
memory offset is 0, so the detected entry is `0x7100000000`. This value is now
used in `provenance.toml` and `main.c`, but setting `ctx.pc` does not execute
anything.

To actually call and run the real entry point, these pieces are needed:

1. **Function discovery and splitting.** Split `.text` into guest functions
   using the entry point, `BL` targets, symbol/export tables (MOD0/dynamic),
   and jump-table/vtable heuristics. Emit one C function per guest function
   and keep a map from guest address to C function.
2. **Correct call/return/branch lowering and dispatch.** Implement `BL`/`B`/
   `B.cond`/`CBZ`/`CBNZ`/`RET`/`BR` semantics across functions. Make
   `sr_rt_call` look up the target address in the function map and call the
   generated function (preserving `x30`), and make `sr_rt_register_function`
   populate the same map. Fix the generated names and signatures so headers,
   `registration.h` and codegen output agree, then emit a buildable
   `CMakeLists.txt` for the output.
3. **Load the game image into guest memory.** Map the NSO `.text`, `.rodata`,
   `.data` and `.bss` segments for `main` and the other modules at their load
   addresses, resolve relocations (RELR/`R_AARCH64_RELATIVE`, `ABS64`,
   `GLOB_DAT`, `JUMP_SLOT`), and back `SrMemory` with real memory.
   `vendor/switchrecomp/src/runtime/nso.cpp` (`LoadNso`,
   `LoadModuleSystem`) already shows a reference layout that places modules
   2 MiB apart below 2^39 and applies these relocations. Implement
   `sr_rt_guest_to_host` against this memory map.
4. **Set up the CPU and invoke the entry.** Initialize the CPU state, allocate
   a guest stack and set `sp`, set `pc` to the entry and load any entry
   argument registers. `sr_cpu_execute` (or the generated `main.c`) should
   look up the entry address in the function map and call it.
5. **Complete instruction coverage.** Replace the unimplemented opcode
   placeholders with real decoding and lowering so the CPU path does not
   silently skip instructions.
6. **Implement Horizon OS services needed at startup.** The game entry calls
   SDK initialization, SVCs, filesystem/RomFS access, threads and graphics
   setup early. The HLE layer, NVN commands, Vulkan backend, audio and input
   services must be wired and far more complete before the game can boot.
   `sr_rt_handle_svc` currently handles only a small thread-SVC subset.
7. **Verify in small steps.** First call the entry with a minimal memory map
   and trace until the first SVC or HLE call, then bring up one service and
   one function at a time. SwitchRecomp's own end-to-end tests show the
   expected pattern: translate individual functions, compile with a real
   compiler, call the generated function from a small host `main()`, and
   check registers/memory.

## Repository layout

| Path | Contents |
| --- | --- |
| `src/gen/` | Generator CLI (`main.cpp`) and pipeline (`generator.cpp`) |
| `src/loader/`, `include/krdtl/game/` | Generic loader: keys, PFS0/HFS0 containers, XCI, NCA, NPDM, profiles, entry detection |
| `src/nso/` | NSO parser and LZ4 decompression |
| `src/shader/` | Shader container parsing and Maxwell → SPIR-V translation |
| `src/nvn/` | NVN command buffer parsing/translation, ASTC/BC7, Vulkan helpers |
| `src/bfres/` | BFRES texture parsing and CMP decompression |
| `src/hle/` | HLE service skeleton |
| `src/rt/` | Runtime library (`krdtl_rt`) and CPU/memory helpers |
| `src/translator/`, `vendor/switchrecomp/` | AArch64 decoder/translator and SwitchRecomp IR/codegen/runtime |
| `src/gui/` | ImGui frontend target |
| `profiles/` | Per-game JSON profiles |
| `tests/` | GoogleTest unit and integration tests, plus fixtures |
| `tools/` | Python helper scripts |

## Documentation

- [LEGAL.md](LEGAL.md) — legal policy and provenance rules
- [BUILD.md](BUILD.md) — build details
- [TROUBLESHOOTING.md](TROUBLESHOOTING.md) — common build and test issues
- [ARCHITECTURE.md](ARCHITECTURE.md) — planned architecture and components
- [ROADMAP.md](ROADMAP.md) — milestone plan
- [PROGRESS.md](PROGRESS.md), [TODO.md](TODO.md) — task tracking
- [AUDIT_REPORT.md](AUDIT_REPORT.md) — code audit notes
- [RESEARCH.md](RESEARCH.md) — feasibility research

## License

- Project code: MIT, unless it incorporates GPL-3.0 SwitchRecomp components.
- SwitchRecomp components in `vendor/switchrecomp`: GPL-3.0.
- Third-party components and their licenses are listed in
  [NOTICE](NOTICE) and [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
- Game files and keys are not covered by any source license.

## References

- [SwitchRecomp](https://github.com/kaiyao7/SwitchRecomp) — IR, translator,
  codegen and runtime research framework
- [LASRecomp](https://github.com/peiikai/LASRecomp) — Link's Awakening
  recompilation reference
- [Super Kirby Clash Recomp](https://github.com/xtamqispeak/KRTDLRecomp) —
  same engine family, alpha
- [Nintendo Switch Decompilation Wiki](https://initialrise.github.io/REWiki/04-recomp/switch-decomp/)
