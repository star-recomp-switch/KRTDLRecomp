# KRTDLRecomp

Static recompilation research pipeline for Nintendo Switch software, targeting
**Kirby's Return to Dream Land Deluxe** (title ID `01006b601380e000`) and other
titles through game profiles.

> **Status: early research pipeline.** The generator reads real game dumps and
> NSP packages, splits NSO `.text` into C functions, emits C11 that compiles and
> links, and translates shaders. The generated host `main()` maps the main NSO
> and a guest stack and calls the translated entry point. The game still does
> not boot: many instructions are not decoded yet, and relocations, HLE
> services and graphics are incomplete. See
> [Current limitations](#current-limitations) and
> [Running the generated entry point](#running-the-generated-entry-point).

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
- The generator splits each module's `.text` at offset 0 and every aligned
  `BL` target: 16,215 functions for `main`, 31 for `rtld`, 9,565 for `sdk` and
  4,197 for `subsdk0`. It writes 4 MB C chunks, 30 shader SPIR-V files, matching
  module headers, a registration header, provenance, and a host `main.c`.
- Each module gets its own guest load base: `main` is at `0x7100000000` and
  each other module is placed at the next 2 MiB-aligned address after the
  previous module's memory image. On KRTDL this gives `rtld` at `0x7101800000`,
  `sdk` at `0x7101a00000` and `subsdk0` at `0x7102800000`. All 30,008
  registered function addresses are unique.
- All generated module C files pass a C11 syntax check. On Windows (MSYS2
  UCRT64, clang) the complete generated output compiled and linked into an
  executable. Running it maps the real `main` NSO at `0x7100000000` and calls
  the translated entry function, then crashes early (see limitations).

### Components in this repository

- **Game-file loader** (`src/loader`, `include/krdtl/game/`): PFS0 (NSP),
  HFS0/XCI, NCA headers and sections (AES-XTS, AES-CTR, plaintext), tickets,
  NPDM, key sets, ExeFS/RomFS extraction, and JSON game profiles.
- **NSO parser** (`src/nso`): LZ4 decompression of text/rodata/data, section
  hashes, and memory offsets.
- **Entry-point detection** (`src/loader/nso_entry.cpp`): reads the NSO0 header
  and computes `load_base + .text memory offset`.
- **Translator and code generator** (`src/gen`, `vendor/switchrecomp`):
  AArch64 → typed IR → C11 using the vendored SwitchRecomp libraries.
  `Generator::ProcessModule` splits `.text` at offset 0 and aligned `BL`
  targets and emits each slice as `fn_<module>_<hex>(GuestContext*)`.
- **Shader tools** (`src/shader`): parses shader files and emits SPIR-V.
- **Runtime pieces** (`src/rt`, `src/hle`, `src/nvn`, `src/bfres`, `src/kfl`,
  `src/translator`): CPU state/helpers, guest memory mappings and main NSO
  loader, function registry and call dispatch, HLE service skeleton, NVN
  command buffer translation, BFRES texture parsing with ASTC decoding and BC7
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
  main.c                 host entry: registers functions, maps main NSO + stack, calls entry
  registration.h         generated function declarations and RegisterAllFunctions()
  provenance.toml        profile, source paths, entry point, counts; no key values
  <module>/
    <module>.h           C/C++-safe module header (GuestContext* prototypes)
    0_<module>.c, 1_...  generated C chunks (about 4 MB each)
  shaders/
    main_shader_0.spv    translated shaders (30 for KRTDL)
  pipeline_cache.bin     small placeholder file
  modules/               empty directory
  extracted/             package work directory (or the path given to --extract)
    exefs/
    romfs/
```

`provenance.toml` records the profile, entry point, module paths, load bases,
image sizes and counts, and the shader count. It stores the keys file path, not
key material.

## Current limitations

These limits were observed with the KRTDL NSP (`01006b601380e000`):

1. **Function discovery is basic.** Function starts are only offset 0 and
   aligned, in-range `BL` targets; there is no symbol-table, export-table,
   prologue or jump-table analysis. Each slice is still one basic block decoded
   linearly, and code reachable only by indirect branches is not split.
2. **Incomplete control flow and instruction coverage.** In the generated main
   module:
   - About 825,000 words emit `/* unimplemented opcode */` and do nothing.
   - `BL` becomes `sr_rt_call(ctx, target)`, which dispatches through the
     runtime function table when the target is registered. `RET` becomes a
     plain `return;`.
   - `B` and `B.cond` inside a function resolve to `glabel` targets; `CBZ` and
     `CBNZ` test `ctx->x[rt]`. A `B` outside the slice becomes a call; a
     conditional branch outside the slice becomes `Nop`.
3. **Runtime maps only the main image; no relocations.** `sr_rt_map_nso_file`
   maps `main`'s `.text`, `.rodata`, `.data` and `.bss` and `main.c` maps a
   1 MiB guest stack. Other modules are not mapped, `NsoParser` relocations are
   not applied, and `sr_rt_guest_to_host` returns `nullptr` for unmapped
   addresses; generated loads/stores do not null-check the result.
4. **The entry call runs but crashes early.** The generated executable maps the
   real `main` NSO and invokes `fn_main_7100000000`, then segfaults because
   the first entry instructions are unimplemented and the generated code
   dereferences an unset register (guest address 0). No Horizon OS services
   are reached; `sr_rt_handle_svc` handles only a small thread-SVC subset.
5. **No generated build file.** The generator still does not emit a
   `CMakeLists.txt` (a template exists in `generated_CMakeLists.txt.template`
   but is not copied). The full compile and link check was run manually with
   clang and `-DKRTDL_STATIC_LIB`.
6. **Shader container parsing falls back.** On KRTDL, NVN shader container
   parsing failed for the 30 `.bfsha` files and the generator fell back to raw
   Maxwell bytecode before emitting SPIR-V. The output has not been validated
   in a renderer.
7. **Real XCI untested.** NSP was tested with a real dump; XCI is covered only
   by synthetic unit tests.

## Running the generated entry point

The entry point for the main module is the start of its `.text` segment in
guest memory:

```text
entry = load_base + main_nso.text_memory_offset
```

SwitchRecomp's convention uses `load_base = 0x7100000000` for `main`; KRTDL's
`.text` memory offset is 0, so the detected entry is `0x7100000000`.

`Generator::AssignModuleLoadBases` reads each NSO header to get its memory
image size. It places `main` at `0x7100000000` and places every other module,
in profile order, at the next 2 MiB-aligned address after the previous
module's image. `Generator::ProcessModule` then splits each module's `.text`
at offset 0 and every aligned, in-range `BL` target. Each slice is translated
with `base_address = module_load_base + slice_offset` and emitted as
`fn_<module>_<hex>(GuestContext* ctx)` in about 4 MB chunk files. The module
header and `registration.h` declare the same signatures, and `main.c` includes
`registration.h`.

The generated host `main()`:

1. calls `RegisterAllFunctions()` to populate the runtime function table;
2. calls `sr_rt_map_nso_file(argv[1], KRTDL_MAIN_LOAD_BASE, &entry)`; the
   argument can be an ExeFS directory (it tries `main`, `ExeFS/main`,
   `exefs/main`) or the `main` NSO path, and the call maps `.text`, `.rodata`,
   `.data` and `.bss`;
3. maps a 1 MiB guest stack at `0x7F00000000`, initializes `GuestContext`,
   sets `sp` to the top of the stack and `pc` to `entry`;
4. calls the generated entry function `fn_main_7100000000(&ctx)` directly.

On a real KRTDL dump the linked output prints the mapped address and entry,
enters `fn_main_7100000000`, and then crashes on an unmapped access caused by
unimplemented opcodes in the first entry instructions. Remaining steps:

1. **Improve function discovery and control flow.** Use symbol/export tables
   (MOD0/dynamic), jump tables and prologues, and build real basic blocks per
   function.
2. **Complete instruction coverage.** Replace the unimplemented opcode
   placeholders with real decoding and lowering, and null-check guest memory
   accesses.
3. **Map all modules and apply relocations.** `rtld`, `sdk` and `subsdk0`
   already have load bases; map their segments at those bases and apply
   RELR/`R_AARCH64_RELATIVE`, `ABS64`, `GLOB_DAT` and `JUMP_SLOT` relocations
   (see `vendor/switchrecomp/src/runtime/nso.cpp` for a reference layout).
4. **Implement Horizon OS services needed at startup.** The game entry calls
   SDK initialization, SVCs, filesystem/RomFS access, threads and graphics
   setup early. The HLE layer, NVN commands, Vulkan backend, audio and input
   services must be wired and far more complete before the game can boot.
   `sr_rt_handle_svc` currently handles only a small thread-SVC subset.
5. **Emit a build file.** Copy and adapt `generated_CMakeLists.txt.template` so
   the generated output (including `main.c`) builds without manual clang
   commands. On Windows static builds, define `KRTDL_STATIC_LIB`.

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
