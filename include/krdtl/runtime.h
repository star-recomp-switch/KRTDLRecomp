#pragma once

#include "krdtl/types.h"
#include "krdtl/export.h"
#ifdef __cplusplus
#include <cmath>
#else
#include <math.h>
#include <stdbool.h>
#endif

// Description of one NSO module to map at a fixed guest base.
typedef struct SrNsoModuleSpec {
    const char* name;
    uint64_t load_base;
} SrNsoModuleSpec;

// ============================================================================
// C++ API (namespace kr)
// ============================================================================
#ifdef __cplusplus

namespace kr {

using sr::common::u8;
using sr::common::u16;
using sr::common::u32;
using sr::common::u64;
using sr::common::s32;
using sr::common::s64;

// Forward declarations
struct SrMemory;

// AArch64 CPU state as seen by generated code
// Matches the layout expected by the codegen backend
struct SrCpuState {
    // General purpose registers X0-X30 (X31 is SP, handled separately)
    u64 x[31];

    // Stack pointer (X31)
    u64 sp;

    // Program counter
    u64 pc;

    // PSTATE flags (NZCV): bit31=N, bit30=Z, bit29=C, bit28=V
    u32 pstate;

    // NZCV flags (alias for pstate, for SwitchRecomp codegen compatibility)
    u32 nzcv;

    // Vector/SIMD registers V0-V31 (128-bit each, stored as 2x u64)
    // Vn = {v[n].high, v[n].low} where low = bits 0-63, high = bits 64-127
    struct { u64 low, high; } v[32];

    // FP status/control registers
    u32 fpsr;
    u32 fpcr;

    // System registers (optional, for future expansion)
    u64 tpidr_el0;   // Thread pointer
    u64 tpidrro_el0; // Thread-local region base
    u64 sp_el0;      // EL0 stack pointer
    u64 elr_el1;     // Exception link register
    u64 spsr_el1;    // Saved program status register
};

// Alias for SwitchRecomp codegen compatibility
using GuestContext = SrCpuState;

// Memory abstraction for generated code
struct SrMemory {
    // Base address of memory region
    void* base;

    // Size of memory region in bytes
    u64 size;

    // Optional: page table or memory map for virtual-to-physical translation
    void* page_table;

    // Read memory at guest address
    // Returns true on success, false on fault
    bool (*read)(SrMemory* mem, u64 guest_addr, void* out, u64 size);

    // Write memory at guest address
    // Returns true on success, false on fault
    bool (*write)(SrMemory* mem, u64 guest_addr, const void* src, u64 size);
};

// Runtime helper functions (implemented in runtime.cpp)
KRTDL_API u64 sr_ldr64(SrCpuState* cpu, SrMemory* mem, u64 addr);
KRTDL_API void sr_str64(SrCpuState* cpu, SrMemory* mem, u64 addr, u64 value);
KRTDL_API void sr_rt_call(SrCpuState* cpu, u64 target);
KRTDL_API void sr_rt_handle_svc(SrCpuState* cpu, u32 svc_id);
KRTDL_API void* sr_rt_guest_to_host(SrCpuState* cpu, u64 addr, u64 size, int write);
KRTDL_API u64 sr_rt_load(SrCpuState* cpu, u64 addr, u32 size, int sign_extend);
KRTDL_API void sr_rt_store(SrCpuState* cpu, u64 addr, u64 value, u32 size);
KRTDL_API float sr_rt_load_f32(SrCpuState* cpu, u64 addr);
KRTDL_API double sr_rt_load_f64(SrCpuState* cpu, u64 addr);
KRTDL_API void sr_rt_store_f32(SrCpuState* cpu, u64 addr, float value);
KRTDL_API void sr_rt_store_f64(SrCpuState* cpu, u64 addr, double value);
KRTDL_API u64 sr_rt_ror(u64 value, u32 amount, u32 width);
KRTDL_API u64 sr_rt_read_sysreg(SrCpuState* cpu, u32 reg);
KRTDL_API void sr_rt_write_sysreg(SrCpuState* cpu, u32 reg, u64 value);
KRTDL_API void sr_cpu_init(SrCpuState* cpu);
KRTDL_API bool sr_memory_init(SrMemory* mem, void* base, u64 size);
KRTDL_API void sr_cpu_reset(SrCpuState* cpu);
KRTDL_API u64 sr_cpu_execute(SrCpuState* cpu, SrMemory* mem, u64 entry_point);
KRTDL_API bool sr_rt_dispatch_thread_svc(SrCpuState* cpu, u32 svc_id);
KRTDL_API void sr_thread_set_cpu_state(SrCpuState* cpu);
KRTDL_API SrCpuState* sr_thread_get_cpu_state();

// Vector/SIMD helper functions (for SwitchRecomp codegen compatibility)
// These extract/set 32-bit (S) and 64-bit (D) elements from 128-bit vector registers
KRTDL_API float sr_v_get_s(const void* v_reg);
KRTDL_API void sr_v_set_s(void* v_reg, float value);
KRTDL_API double sr_v_get_d(const void* v_reg);
KRTDL_API void sr_v_set_d(void* v_reg, double value);

// Lane-based access (for NEON-style vector operations)
// 128-bit register = 4 lanes of 32-bit (S) or 2 lanes of 64-bit (D)
KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane);
KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value);
KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane);
KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value);

// Bulk load/store (for NEON vld1/vst1 style operations)
KRTDL_API void sr_v_load16(void* v_reg, const void* src);  // Load 16 bytes
KRTDL_API void sr_v_store16(const void* v_reg, float* dst); // Store 4 floats (16 bytes)

// Integer vector helpers (DUP general, NEG, USHL, AND/ORR/EOR)
KRTDL_API void sr_v_dup_gpr(void* d, uint64_t v, int esize_bits, int q);
KRTDL_API void sr_v_neg(void* d, const void* n, int esize_bits, int q);
KRTDL_API void sr_v_ushl(void* d, const void* n, const void* m, int esize_bits, int q);
KRTDL_API void sr_v_and(void* d, const void* n, const void* m, int q);
KRTDL_API void sr_v_orr(void* d, const void* n, const void* m, int q);
KRTDL_API void sr_v_eor(void* d, const void* n, const void* m, int q);

} // namespace kr

// C++-only aliases
using GuestContext = kr::SrCpuState;
using SrMemory = kr::SrMemory;
typedef void (*SrGuestFunction)(GuestContext*);

// C API declarations usable from C++ translation units as well.
extern "C" {
KRTDL_API void sr_rt_register_function(uint64_t guest_addr, void (*fn)(GuestContext*));
KRTDL_API SrGuestFunction sr_rt_resolve_target(GuestContext* ctx, uint64_t target);
KRTDL_API bool sr_guest_memory_map(uint64_t guest_base, void* host, uint64_t size, int writable);
KRTDL_API void sr_guest_memory_clear(void);
KRTDL_API bool sr_rt_map_nso_file(const char* path, uint64_t load_base, uint64_t* entry_out);
KRTDL_API bool sr_rt_map_nso_modules(const char* game_path, const SrNsoModuleSpec* modules, size_t count, uint64_t* main_entry_out);
KRTDL_API uint64_t sr_rt_read_sysreg(GuestContext* ctx, uint32_t reg);
KRTDL_API void sr_rt_write_sysreg(GuestContext* ctx, uint32_t reg, uint64_t value);
}

#endif // __cplusplus

// ============================================================================
// C API (global namespace, extern "C")
// ============================================================================
// C-compatible type definitions (for generated C code)
// These are only exposed when NOT compiling as C++ to avoid conflicts
#ifndef __cplusplus

// C-compatible type aliases
typedef struct SrCpuState GuestContext;
typedef struct SrMemory SrMemory;
typedef void (*SrGuestFunction)(GuestContext*);

// Forward declare C structures (must match the C++ layout exactly)
struct SrCpuState {
    // General purpose registers X0-X30 (X31 is SP, handled separately)
    uint64_t x[31];

    // Stack pointer (X31)
    uint64_t sp;

    // Program counter
    uint64_t pc;

    // PSTATE flags (NZCV): bit31=N, bit30=Z, bit29=C, bit28=V
    uint32_t pstate;

    // NZCV flags (alias for pstate, for SwitchRecomp codegen compatibility)
    uint32_t nzcv;

    // Vector/SIMD registers V0-V31 (128-bit each, stored as 2x u64)
    // Vn = {v[n].high, v[n].low} where low = bits 0-63, high = bits 64-127
    struct { uint64_t low, high; } v[32];

    // FP status/control registers
    uint32_t fpsr;
    uint32_t fpcr;

    // System registers (optional, for future expansion)
    uint64_t tpidr_el0;   // Thread pointer
    uint64_t tpidrro_el0; // Thread-local region base
    uint64_t sp_el0;      // EL0 stack pointer
    uint64_t elr_el1;     // Exception link register
    uint64_t spsr_el1;    // Saved program status register
};

struct SrMemory {
    void* base;
    uint64_t size;
    void* page_table;
    bool (*read)(struct SrMemory* mem, uint64_t guest_addr, void* out, uint64_t size);
    bool (*write)(struct SrMemory* mem, uint64_t guest_addr, const void* src, uint64_t size);
};

// C-compatible type aliases
typedef struct SrCpuState GuestContext;
typedef struct SrMemory SrMemory;

// Global namespace declarations for generated code compatibility
// These match the forward declarations generated by SwitchRecomp codegen
// Use C-compatible type names (no namespace)
KRTDL_API void sr_rt_call(GuestContext* ctx, uint64_t target);
KRTDL_API SrGuestFunction sr_rt_resolve_target(GuestContext* ctx, uint64_t target);
KRTDL_API void sr_rt_handle_svc(GuestContext* ctx, uint32_t svc_id);
KRTDL_API void sr_rt_register_function(uint64_t guest_addr, void (*fn)(GuestContext*));
KRTDL_API void* sr_rt_guest_to_host(GuestContext* ctx, uint64_t addr, uint64_t size, int write);
KRTDL_API uint64_t sr_rt_load(GuestContext* ctx, uint64_t addr, uint32_t size, int sign_extend);
KRTDL_API void sr_rt_store(GuestContext* ctx, uint64_t addr, uint64_t value, uint32_t size);
KRTDL_API float sr_rt_load_f32(GuestContext* ctx, uint64_t addr);
KRTDL_API double sr_rt_load_f64(GuestContext* ctx, uint64_t addr);
KRTDL_API void sr_rt_store_f32(GuestContext* ctx, uint64_t addr, float value);
KRTDL_API void sr_rt_store_f64(GuestContext* ctx, uint64_t addr, double value);
KRTDL_API uint64_t sr_rt_ror(uint64_t value, uint32_t amount, uint32_t width);
KRTDL_API uint64_t sr_rt_read_sysreg(GuestContext* ctx, uint32_t reg);
KRTDL_API void sr_rt_write_sysreg(GuestContext* ctx, uint32_t reg, uint64_t value);
KRTDL_API bool sr_guest_memory_map(uint64_t guest_base, void* host, uint64_t size, int writable);
KRTDL_API void sr_guest_memory_clear(void);
KRTDL_API bool sr_rt_map_nso_file(const char* path, uint64_t load_base, uint64_t* entry_out);

KRTDL_API bool sr_rt_map_nso_modules(const char* game_path, const SrNsoModuleSpec* modules, size_t count, uint64_t* main_entry_out);

// Vector/SIMD helper functions (global namespace for generated code)
KRTDL_API float sr_v_get_s(const void* v_reg);
KRTDL_API void sr_v_set_s(void* v_reg, float value);
KRTDL_API double sr_v_get_d(const void* v_reg);
KRTDL_API void sr_v_set_d(void* v_reg, double value);

// Lane-based access (for NEON-style vector operations)
KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane);
KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value);
KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane);
KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value);

// Bulk load/store (for NEON vld1/vst1 style operations)
KRTDL_API void sr_v_load16(void* v_reg, const void* src);  // Load 16 bytes
KRTDL_API void sr_v_store16(const void* v_reg, float* dst); // Store 4 floats (16 bytes)

// Integer vector helpers (DUP general, NEG, USHL, AND/ORR/EOR)
KRTDL_API void sr_v_dup_gpr(void* d, uint64_t v, int esize_bits, int q);
KRTDL_API void sr_v_neg(void* d, const void* n, int esize_bits, int q);
KRTDL_API void sr_v_ushl(void* d, const void* n, const void* m, int esize_bits, int q);
KRTDL_API void sr_v_and(void* d, const void* n, const void* m, int q);
KRTDL_API void sr_v_orr(void* d, const void* n, const void* m, int q);
KRTDL_API void sr_v_eor(void* d, const void* n, const void* m, int q);

// Runtime helper functions (C-compatible)
KRTDL_API void sr_cpu_init(GuestContext* cpu);
KRTDL_API bool sr_memory_init(SrMemory* mem, void* base, uint64_t size);
KRTDL_API void sr_cpu_reset(GuestContext* cpu);
KRTDL_API uint64_t sr_cpu_execute(GuestContext* cpu, SrMemory* mem, uint64_t entry_point);
KRTDL_API bool sr_rt_dispatch_thread_svc(GuestContext* cpu, uint32_t svc_id);
KRTDL_API void sr_thread_set_cpu_state(GuestContext* cpu);
KRTDL_API GuestContext* sr_thread_get_cpu_state();
KRTDL_API uint64_t sr_ldr64(GuestContext* cpu, SrMemory* mem, uint64_t addr);
KRTDL_API void sr_str64(GuestContext* cpu, SrMemory* mem, uint64_t addr, uint64_t value);

#endif // __cplusplus

// ============================================================================
// C++ inline implementations (for C++ users)
// ============================================================================
#ifdef __cplusplus

namespace kr {

// Runtime helper functions (implemented in runtime.cpp)
KRTDL_API u64 sr_ldr64(SrCpuState* cpu, SrMemory* mem, u64 addr);
KRTDL_API void sr_str64(SrCpuState* cpu, SrMemory* mem, u64 addr, u64 value);
KRTDL_API void sr_rt_call(SrCpuState* cpu, u64 target);
KRTDL_API void sr_rt_handle_svc(SrCpuState* cpu, u32 svc_id);
KRTDL_API void* sr_rt_guest_to_host(SrCpuState* cpu, u64 addr, u64 size, int write);
KRTDL_API u64 sr_rt_load(SrCpuState* cpu, u64 addr, u32 size, int sign_extend);
KRTDL_API void sr_rt_store(SrCpuState* cpu, u64 addr, u64 value, u32 size);
KRTDL_API float sr_rt_load_f32(SrCpuState* cpu, u64 addr);
KRTDL_API double sr_rt_load_f64(SrCpuState* cpu, u64 addr);
KRTDL_API void sr_rt_store_f32(SrCpuState* cpu, u64 addr, float value);
KRTDL_API void sr_rt_store_f64(SrCpuState* cpu, u64 addr, double value);
KRTDL_API u64 sr_rt_ror(u64 value, u32 amount, u32 width);
KRTDL_API u64 sr_rt_read_sysreg(SrCpuState* cpu, u32 reg);
KRTDL_API void sr_rt_write_sysreg(SrCpuState* cpu, u32 reg, u64 value);
KRTDL_API void sr_cpu_init(SrCpuState* cpu);
KRTDL_API bool sr_memory_init(SrMemory* mem, void* base, u64 size);
KRTDL_API void sr_cpu_reset(SrCpuState* cpu);
KRTDL_API u64 sr_cpu_execute(SrCpuState* cpu, SrMemory* mem, u64 entry_point);
KRTDL_API bool sr_rt_dispatch_thread_svc(SrCpuState* cpu, u32 svc_id);
KRTDL_API void sr_thread_set_cpu_state(SrCpuState* cpu);
KRTDL_API SrCpuState* sr_thread_get_cpu_state();

// Vector/SIMD helper functions (for SwitchRecomp codegen compatibility)
// These extract/set 32-bit (S) and 64-bit (D) elements from 128-bit vector registers
KRTDL_API float sr_v_get_s(const void* v_reg);
KRTDL_API void sr_v_set_s(void* v_reg, float value);
KRTDL_API double sr_v_get_d(const void* v_reg);
KRTDL_API void sr_v_set_d(void* v_reg, double value);

// Lane-based access (for NEON-style vector operations)
// 128-bit register = 4 lanes of 32-bit (S) or 2 lanes of 64-bit (D)
KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane);
KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value);
KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane);
KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value);

// Bulk load/store (for NEON vld1/vst1 style operations)
KRTDL_API void sr_v_load16(void* v_reg, const void* src);  // Load 16 bytes
KRTDL_API void sr_v_store16(const void* v_reg, float* dst); // Store 4 floats (16 bytes)

// Integer vector helpers (DUP general, NEG, USHL, AND/ORR/EOR)
KRTDL_API void sr_v_dup_gpr(void* d, uint64_t v, int esize_bits, int q);
KRTDL_API void sr_v_neg(void* d, const void* n, int esize_bits, int q);
KRTDL_API void sr_v_ushl(void* d, const void* n, const void* m, int esize_bits, int q);
KRTDL_API void sr_v_and(void* d, const void* n, const void* m, int q);
KRTDL_API void sr_v_orr(void* d, const void* n, const void* m, int q);
KRTDL_API void sr_v_eor(void* d, const void* n, const void* m, int q);

} // namespace kr

#endif // __cplusplus