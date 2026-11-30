#!/usr/bin/env python3
"""
KRTDLRecomp Generator
Main entry point for translating Kirby's Return to Dream Land Deluxe NSO modules to C.
"""

import argparse
import sys
import os
import json
import logging
from pathlib import Path
from typing import Optional, List, Dict, Any

# Add project root to path for imports
sys.path.insert(0, str(Path(__file__).parent.parent))

from tools.nso_parser import NSOParser
from tools.ir_translator import IRTranslator
from tools.codegen import CodeGenerator
from tools.shader_translator import ShaderTranslator

__version__ = "0.1.0"
__title_id__ = "0100B6701432C000"

# Expected NSO modules for Kirby's Return to Dream Land Deluxe
EXPECTED_MODULES = [
    "main", "main.npdm", "rtld", "sdk",
    "subsdk0", "subsdk1", "subsdk2",
    "dynsys", "dynaudio", "dyngfx", "dynnvn"
]

# Known good build IDs (populated from community dumps)
KNOWN_BUILD_IDS = {
    # "c9649e053bd7be2751ef0b00e7c03f5d59695b94": "Super Kirby Clash v1.0.0",
}


def setup_logging(verbose: bool = False):
    """Configure logging."""
    level = logging.DEBUG if verbose else logging.INFO
    logging.basicConfig(
        level=level,
        format='%(asctime)s - %(name)s - %(levelname)s - %(message)s',
        datefmt='%H:%M:%S'
    )


def parse_args() -> argparse.Namespace:
    """Parse command line arguments."""
    parser = argparse.ArgumentParser(
        description=f"KRTDLRecomp Generator v{__version__} - Translate KRTDL NSO modules to C",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=f"""
Examples:
  # Auto-detect common dump locations
  %(prog)s --auto

  # Specify paths manually
  %(prog)s --exefs ./dump/exefs --romfs ./dump/romfs --keys ./prod.keys --output ./generated-krtdl

  # Validate only (no generation)
  %(prog)s --verify-only --exefs ./dump/exefs --romfs ./dump/romfs --keys ./prod.keys

Title ID: {__title_id__}
Game: Kirby's Return to Dream Land Deluxe
"""
    )

    # Input options
    input_group = parser.add_argument_group('Input')
    input_group.add_argument('--exefs', type=Path, help='ExeFS directory path')
    input_group.add_argument('--romfs', type=Path, help='RomFS directory path')
    input_group.add_argument('--keys', type=Path, help='prod.keys file path')
    input_group.add_argument('--auto', action='store_true', help='Auto-dump common locations')

    # Output options
    output_group = parser.add_argument_group('Output')
    output_group.add_argument('--output', '-o', type=Path, default=Path('./generated-krtdl'),
                              help='Output directory for generated code (default: ./generated-krtdl)')
    output_group.add_argument('--title-id', default=__title_id__,
                              help=f'Expected Title ID (default: {__title_id__})')

    # Operation modes
    mode_group = parser.add_argument_group('Mode')
    mode_group.add_argument('--verify-only', action='store_true',
                           help='Validate inputs without generating code')
    mode_group.add_argument('--module', action='append', choices=EXPECTED_MODULES,
                           help='Generate only specific module(s)')
    mode_group.add_argument('--skip-shaders', action='store_true',
                           help='Skip shader translation')

    # Debug options
    debug_group = parser.add_argument_group('Debug')
    debug_group.add_argument('--verbose', '-v', action='store_true', help='Verbose logging')
    debug_group.add_argument('--dump-ir', action='store_true', help='Dump IR to JSON files')
    debug_group.add_argument('--dump-cfg', action='store_true', help='Dump CFG as DOT files')

    return parser.parse_args()


def auto_detect_paths() -> Dict[str, Optional[Path]]:
    """Auto-detect common dump locations."""
    candidates = {
        'exefs': None,
        'romfs': None,
        'keys': None,
    }

    # Common locations (Windows)
    if sys.platform == 'win32':
        local_appdata = Path(os.environ.get('LOCALAPPDATA', ''))
        search_paths = [
            local_appdata / 'KRTDLRecomp' / 'dump',
            Path.home() / 'KRTDLRecomp' / 'dump',
            Path.cwd() / 'dump',
        ]
    else:
        # Linux/macOS
        search_paths = [
            Path.home() / '.local' / 'share' / 'KRTDLRecomp' / 'dump',
            Path.cwd() / 'dump',
        ]

    for base in search_paths:
        if (base / 'exefs').exists() and candidates['exefs'] is None:
            candidates['exefs'] = base / 'exefs'
        if (base / 'romfs').exists() and candidates['romfs'] is None:
            candidates['romfs'] = base / 'romfs'
        if (base / 'prod.keys').exists() and candidates['keys'] is None:
            candidates['keys'] = base / 'prod.keys'

    return candidates


def validate_inputs(exefs: Path, romfs: Path, keys: Path, title_id: str) -> bool:
    """Validate all input paths and formats."""
    logger = logging.getLogger(__name__)
    all_valid = True

    # Check prod.keys
    if not keys.exists():
        logger.error(f"prod.keys not found: {keys}")
        all_valid = False
    else:
        logger.info(f"prod.keys: {keys}")
        # Validate format
        if not validate_keys_file(keys):
            logger.error("prod.keys format invalid")
            all_valid = False

    # Check ExeFS
    if not exefs.exists():
        logger.error(f"ExeFS directory not found: {exefs}")
        all_valid = False
    else:
        logger.info(f"ExeFS: {exefs}")
        if not validate_exefs(exefs):
            all_valid = False

    # Check RomFS
    if not romfs.exists():
        logger.error(f"RomFS directory not found: {romfs}")
        all_valid = False
    else:
        logger.info(f"RomFS: {romfs}")
        if not validate_romfs(romfs):
            all_valid = False

    return all_valid


def validate_keys_file(keys_path: Path) -> bool:
    """Validate prod.keys format."""
    logger = logging.getLogger(__name__)
    try:
        with open(keys_path, 'r') as f:
            content = f.read()

        required_keys = ['master_key_00', f'title_key_{__title_id__}']
        for key in required_keys:
            if key not in content:
                logger.error(f"Missing required key: {key}")
                return False

        logger.info("prod.keys format valid")
        return True
    except Exception as e:
        logger.error(f"Failed to read prod.keys: {e}")
        return False


def validate_exefs(exefs_path: Path) -> bool:
    """Validate ExeFS structure."""
    logger = logging.getLogger(__name__)
    missing = []
    found = []

    for module in EXPECTED_MODULES:
        module_path = exefs_path / module
        if module_path.exists():
            found.append(module)
        else:
            missing.append(module)

    logger.info(f"ExeFS modules found: {len(found)}/{len(EXPECTED_MODULES)}")
    for m in found:
        logger.debug(f"  Found: {m}")

    if missing:
        logger.warning(f"Missing modules (may be optional): {missing}")

    # Main module is required
    if 'main' not in found:
        logger.error("Required module 'main' not found in ExeFS")
        return False

    return True


def validate_romfs(romfs_path: Path) -> bool:
    """Validate RomFS structure."""
    logger = logging.getLogger(__name__)
    required_dirs = ['gfx', 'map', 'mint', 'msg', 'snd', 'movie']
    missing = []

    for dir_name in required_dirs:
        if not (romfs_path / dir_name).exists():
            missing.append(dir_name)

    if missing:
        logger.warning(f"Missing RomFS directories: {missing}")

    return len(missing) == 0


def read_build_id(exefs_path: Path) -> Optional[str]:
    """Read Build ID from main NSO."""
    try:
        main_nso = exefs_path / 'main'
        if not main_nso.exists():
            return None

        with open(main_nso, 'rb') as f:
            # NSO header: magic(4) + version(4) + reserved(4) + flags(4) + ...
            # Build ID at offset 0x30 (48 bytes), 32 bytes
            f.seek(0x30)
            build_id_bytes = f.read(32)
            return build_id_bytes.hex()
    except Exception:
        return None


def write_build_info(output_dir: Path, build_id: str, module_count: int, function_count: int):
    """Write build_info.json for tracking."""
    info = {
        "title_id": __title_id__,
        "main_build_id": build_id,
        "module_count": module_count,
        "function_count": function_count,
        "generator_version": __version__,
        "generated_at": __import__('datetime').datetime.utcnow().isoformat() + 'Z'
    }
    with open(output_dir / 'build_info.json', 'w') as f:
        json.dump(info, f, indent=2)


def main() -> int:
    args = parse_args()
    setup_logging(args.verbose)
    logger = logging.getLogger(__name__)

    logger.info(f"KRTDLRecomp Generator v{__version__}")
    logger.info(f"Target: Kirby's Return to Dream Land Deluxe ({__title_id__})")

    # Determine input paths
    if args.auto:
        logger.info("Auto-detecting game files...")
        paths = auto_detect_paths()
        exefs = args.exefs or paths['exefs']
        romfs = args.romfs or paths['romfs']
        keys = args.keys or paths['keys']
    else:
        exefs = args.exefs
        romfs = args.romfs
        keys = args.keys

    # Validate required inputs
    if not all([exefs, romfs, keys]):
        logger.error("Missing required inputs. Use --auto or specify --exefs, --romfs, --keys")
        return 1

    logger.info(f"ExeFS: {exefs}")
    logger.info(f"RomFS: {romfs}")
    logger.info(f"Keys: {keys}")
    logger.info(f"Output: {args.output}")

    # Validate inputs
    if not validate_inputs(exefs, romfs, keys, args.title_id):
        logger.error("Input validation failed")
        return 1

    # Read build ID
    build_id = read_build_id(exefs)
    if build_id:
        logger.info(f"Main NSO Build ID: {build_id}")
        if build_id in KNOWN_BUILD_IDS:
            logger.info(f"Known build: {KNOWN_BUILD_IDS[build_id]}")
        else:
            logger.warning("Build ID not in known list - compatibility not guaranteed")
    else:
        logger.warning("Could not read Build ID from main NSO")

    # Verify-only mode
    if args.verify_only:
        logger.info("Verification complete - inputs valid")
        return 0

    # Create output directory
    args.output.mkdir(parents=True, exist_ok=True)

    # Parse NSO modules
    logger.info("Parsing NSO modules...")
    nso_parser = NSOParser(keys_path=keys)
    modules = nso_parser.parse_exefs(exefs, modules=args.module)

    if not modules:
        logger.error("No modules parsed")
        return 1

    logger.info(f"Parsed {len(modules)} modules")

    # Translate to IR
    logger.info("Translating AArch64 to IR...")
    translator = IRTranslator()
    ir_modules = {}
    total_functions = 0

    for name, module in modules.items():
        logger.info(f"  Translating {name}...")
        ir = translator.translate_module(module)
        ir_modules[name] = ir
        total_functions += len(ir.functions)
        logger.info(f"    {len(ir.functions)} functions")

    # Generate C code
    logger.info("Generating C code...")
    codegen = CodeGenerator(output_dir=args.output / 'src')
    codegen.generate(ir_modules)

    # Translate shaders
    if not args.skip_shaders:
        logger.info("Translating shaders...")
        shader_translator = ShaderTranslator()
        shader_translator.translate_romfs(romfs, args.output / 'shaders')

    # Write build info
    write_build_info(args.output, build_id or "unknown", len(modules), total_functions)

    logger.info(f"Generation complete! Output: {args.output}")
    logger.info(f"Total modules: {len(modules)}, Total functions: {total_functions}")

    # Print next steps
    print(f"""
{GREEN}Generation successful!{NC}

Next steps:
1. Build the native game executable:
   cd {args.output}
   mkdir build && cd build
   cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DKRTDLRECOMP_RUNTIME_DIR=<path_to_KRTDLRecomp> ..
   ninja

2. Run the game:
   ./krtldrecomp_game    # Linux/macOS
   ./krtldrecomp_game.exe # Windows

See BUILD.md for detailed instructions.
""")

    return 0


if __name__ == '__main__':
    # Color constants for output
    GREEN = '\033[0;32m'
    NC = '\033[0m'  # No Color
    if sys.platform == 'win32':
        GREEN = ''
        NC = ''

    sys.exit(main())