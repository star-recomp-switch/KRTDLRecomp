#pragma once

#include "switchrecomp/common/result.h"
#include "switchrecomp/common/span.h"
#include "switchrecomp/common/types.h"
#include "switchrecomp/ir/ir.h"

#include <memory>

namespace sr::translator {

using sr::common::u64;
using sr::common::u8;

struct TranslateOptions {
    u64 base_address = 0;
    bool strict_decode = false; // error on unimplemented opcodes vs emit Undefined
    // Guest address of the next split slice. When nonzero, a fallthrough
    // TailCall to this address is appended at the end of the slice so a slice
    // that falls off its end continues in the next slice.
    u64 fallthrough_address = 0;
};

// Translate a buffer of ARM64 bytes into an IR Module.
common::Result<std::unique_ptr<ir::Module>> Translate(
    common::span<const u8> code,
    const TranslateOptions& options = {});

// Free the per-module IRBuilder storage kept for a translated module.
// Call this after codegen has consumed the module.
void ReleaseModuleBuilder(ir::Module* module);

} // namespace sr::translator
