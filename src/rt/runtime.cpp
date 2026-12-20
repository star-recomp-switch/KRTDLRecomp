#include "krdtl/runtime.h"
#include "svc_thread.cpp"  // Include the thread SVC implementation

#include <cstring>
#include <mutex>
#include <unordered_map>

namespace {

using GuestFunction = void (*)(kr::SrCpuState*);

std::mutex g_function_mutex;
std::unordered_map<uint64_t, GuestFunction> g_functions;

GuestFunction FindGuestFunction(uint64_t addr) {
    std::lock_guard<std::mutex> lock(g_function_mutex);
    auto it = g_functions.find(addr);
    return it == g_functions.end() ? nullptr : it->second;
}

void RegisterGuestFunction(uint64_t addr, GuestFunction fn) {
    if (fn == nullptr) return;
    std::lock_guard<std::mutex> lock(g_function_mutex);
    g_functions[addr] = fn;
}

} // namespace

namespace kr {

using sr::common::u8;

u64 sr_ldr64(SrCpuState* cpu, SrMemory* mem, u64 addr) {
    u64 value = 0;
    if (mem->read) {
        mem->read(mem, addr, &value, 8);
    } else if (mem->base) {
        // Flat memory model: guest address = host address offset
        u8* ptr = static_cast<u8*>(mem->base) + addr;
        if (addr + 8 <= mem->size) {
            std::memcpy(&value, ptr, 8);
        }
    }
    return value;
}

void sr_str64(SrCpuState* cpu, SrMemory* mem, u64 addr, u64 value) {
    if (mem->write) {
        mem->write(mem, addr, &value, 8);
    } else if (mem->base) {
        // Flat memory model: guest address = host address offset
        u8* ptr = static_cast<u8*>(mem->base) + addr;
        if (addr + 8 <= mem->size) {
            std::memcpy(ptr, &value, 8);
        }
    }
}

void sr_rt_call(SrCpuState* cpu, u64 target) {
    GuestFunction fn = FindGuestFunction(target);
    if (fn) {
        cpu->pc = target;
        fn(cpu);
        return;
    }

    // Save return address (LR = PC + 4) and record the unresolved target.
    cpu->x[30] = cpu->pc + 4;
    cpu->pc = target;
}

void sr_rt_handle_svc(SrCpuState* cpu, u32 svc_id) {
    // Handle supervisor calls
    // First try thread SVCs
    if (sr_rt_dispatch_thread_svc(cpu, svc_id)) {
        return;
    }

    // SVC #0: exit/return from guest code
    // Other SVCs: system calls
    (void)cpu;
    (void)svc_id;
}

KRTDL_API void sr_cpu_init(SrCpuState* cpu) {
    std::memset(cpu, 0, sizeof(SrCpuState));
    cpu->pstate = 0; // NZCV = 0
}

bool sr_memory_init(SrMemory* mem, void* base, u64 size) {
    if (!mem || !base || size == 0) {
        return false;
    }
    mem->base = base;
    mem->size = size;
    mem->page_table = nullptr;
    mem->read = nullptr;
    mem->write = nullptr;
    return true;
}

void sr_cpu_reset(SrCpuState* cpu) {
    sr_cpu_init(cpu);
}

u64 sr_cpu_execute(SrCpuState* cpu, SrMemory* mem, u64 entry_point) {
    (void)mem;
    cpu->pc = entry_point;
    GuestFunction fn = FindGuestFunction(entry_point);
    if (!fn) {
        return 1;
    }
    fn(cpu);
    return 0;
}

// Dispatch thread-related SVCs
bool sr_rt_dispatch_thread_svc(SrCpuState* cpu, u32 svc_id) {
    return kr::dispatch_thread_svc(cpu, svc_id);
}

// Vector/SIMD helper functions implementation
// Extract 32-bit single-precision float from vector register (lower 32 bits of low)
KRTDL_API float sr_v_get_s(const void* v_reg) {
    // The vector register is { u64 low, u64 high; }
    // S register is lower 32 bits of low
    const u64* low = static_cast<const u64*>(v_reg);
    u32 bits = static_cast<u32>(*low & 0xFFFFFFFF);
    return *reinterpret_cast<const float*>(&bits);
}

// Set 32-bit single-precision float in vector register (lower 32 bits of low)
KRTDL_API void sr_v_set_s(void* v_reg, float value) {
    u64* low = static_cast<u64*>(v_reg);
    u32 bits = *reinterpret_cast<const u32*>(&value);
    *low = (*low & 0xFFFFFFFF00000000ULL) | bits;
}

// Extract 64-bit double-precision float from vector register (lower 64 bits = low)
KRTDL_API double sr_v_get_d(const void* v_reg) {
    const u64* low = static_cast<const u64*>(v_reg);
    u64 bits = *low;
    return *reinterpret_cast<const double*>(&bits);
}

// Set 64-bit double-precision float in vector register (lower 64 bits = low)
KRTDL_API void sr_v_set_d(void* v_reg, double value) {
    u64* low = static_cast<u64*>(v_reg);
    u64 bits = *reinterpret_cast<const u64*>(&value);
    *low = bits;
}

// Lane-based access implementation
// 128-bit register = 4 lanes of 32-bit floats (S)
// Lane 0: bits 0-31 of low
// Lane 1: bits 32-63 of low
// Lane 2: bits 0-31 of high
// Lane 3: bits 32-63 of high

KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane) {
    const auto* reg = static_cast<const SrCpuState*>(v_reg);
    // This is a bit tricky - the v_reg points to the vector register struct {u64 low, high}
    // But we're passed a pointer to the vector register struct, not the SrCpuState
    // The v_reg points to the {u64 low, u64 high} struct
    const u64* regs = static_cast<const u64*>(v_reg);
    u64 low = regs[0];
    u64 high = regs[1];

    u32 bits = 0;
    switch (lane) {
        case 0: bits = static_cast<u32>(low & 0xFFFFFFFF); break;
        case 1: bits = static_cast<u32>((low >> 32) & 0xFFFFFFFF); break;
        case 2: bits = static_cast<u32>(high & 0xFFFFFFFF); break;
        case 3: bits = static_cast<u32>((high >> 32) & 0xFFFFFFFF); break;
        default: bits = 0; break;
    }
    return *reinterpret_cast<const float*>(&bits);
}

KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value) {
    u64* regs = static_cast<u64*>(v_reg);
    u64 low = regs[0];
    u64 high = regs[1];
    u32 bits = *reinterpret_cast<const u32*>(&value);

    switch (lane) {
        case 0: regs[0] = (low & 0xFFFFFFFF00000000ULL) | bits; break;
        case 1: regs[0] = (low & 0x00000000FFFFFFFFULL) | (static_cast<u64>(bits) << 32); break;
        case 2: regs[1] = (high & 0xFFFFFFFF00000000ULL) | bits; break;
        case 3: regs[1] = (high & 0x00000000FFFFFFFFULL) | (static_cast<u64>(bits) << 32); break;
        default: break;
    }
}

// 64-bit lane access (2 lanes per 128-bit register)
KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane) {
    const u64* regs = static_cast<const u64*>(v_reg);
    u64 bits = (lane == 0) ? regs[0] : regs[1];
    return *reinterpret_cast<const double*>(&bits);
}

KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value) {
    u64* regs = static_cast<u64*>(v_reg);
    u64 bits = *reinterpret_cast<const u64*>(&value);
    if (lane == 0) regs[0] = bits;
    else if (lane == 1) regs[1] = bits;
}

// Bulk load/store implementation (16 bytes = 4 floats)
KRTDL_API void sr_v_load16(void* v_reg, const float* src) {
    u64* regs = static_cast<u64*>(v_reg);
    // Load 4 floats (16 bytes) into low and high
    regs[0] = *reinterpret_cast<const u64*>(src);
    regs[1] = *reinterpret_cast<const u64*>(src + 2);
}

KRTDL_API void sr_v_store16(const void* v_reg, float* dst) {
    const u64* regs = static_cast<const u64*>(v_reg);
    *reinterpret_cast<u64*>(dst) = regs[0];
    *reinterpret_cast<u64*>(dst + 2) = regs[1];
}

} // namespace kr

// C-compatible wrapper functions (extern "C" linkage)
extern "C" {

KRTDL_API void sr_cpu_init(GuestContext* cpu) {
    return kr::sr_cpu_init(reinterpret_cast<kr::SrCpuState*>(cpu));
}

KRTDL_API bool sr_memory_init(SrMemory* mem, void* base, uint64_t size) {
    return kr::sr_memory_init(reinterpret_cast<kr::SrMemory*>(mem), base, size);
}

KRTDL_API void sr_cpu_reset(GuestContext* cpu) {
    return kr::sr_cpu_reset(reinterpret_cast<kr::SrCpuState*>(cpu));
}

KRTDL_API uint64_t sr_cpu_execute(GuestContext* cpu, SrMemory* mem, uint64_t entry_point) {
    return kr::sr_cpu_execute(reinterpret_cast<kr::SrCpuState*>(cpu), reinterpret_cast<kr::SrMemory*>(mem), entry_point);
}

KRTDL_API bool sr_rt_dispatch_thread_svc(GuestContext* cpu, uint32_t svc_id) {
    return kr::sr_rt_dispatch_thread_svc(reinterpret_cast<kr::SrCpuState*>(cpu), svc_id);
}

KRTDL_API void sr_thread_set_cpu_state(GuestContext* cpu) {
    return kr::sr_thread_set_cpu_state(reinterpret_cast<kr::SrCpuState*>(cpu));
}

KRTDL_API GuestContext* sr_thread_get_cpu_state() {
    return reinterpret_cast<GuestContext*>(kr::sr_thread_get_cpu_state());
}

KRTDL_API uint64_t sr_ldr64(GuestContext* cpu, SrMemory* mem, uint64_t addr) {
    return kr::sr_ldr64(reinterpret_cast<kr::SrCpuState*>(cpu), reinterpret_cast<kr::SrMemory*>(mem), addr);
}

KRTDL_API void sr_str64(GuestContext* cpu, SrMemory* mem, uint64_t addr, uint64_t value) {
    return kr::sr_str64(reinterpret_cast<kr::SrCpuState*>(cpu), reinterpret_cast<kr::SrMemory*>(mem), addr, value);
}

// C-linkage wrappers for the vector/SIMD helpers used by generated C code.
KRTDL_API float sr_v_get_s(const void* v_reg) {
    return kr::sr_v_get_s(v_reg);
}

KRTDL_API void sr_v_set_s(void* v_reg, float value) {
    kr::sr_v_set_s(v_reg, value);
}

KRTDL_API double sr_v_get_d(const void* v_reg) {
    return kr::sr_v_get_d(v_reg);
}

KRTDL_API void sr_v_set_d(void* v_reg, double value) {
    kr::sr_v_set_d(v_reg, value);
}

KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane) {
    return kr::sr_v_get_lane_s(v_reg, lane);
}

KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value) {
    kr::sr_v_set_lane_s(v_reg, lane, value);
}

KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane) {
    return kr::sr_v_get_lane_d(v_reg, lane);
}

KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value) {
    kr::sr_v_set_lane_d(v_reg, lane, value);
}

KRTDL_API void sr_v_load16(void* v_reg, const float* src) {
    kr::sr_v_load16(v_reg, src);
}

KRTDL_API void sr_v_store16(const void* v_reg, float* dst) {
    kr::sr_v_store16(v_reg, dst);
}

KRTDL_API void sr_rt_call(GuestContext* ctx, uint64_t target) {
    return kr::sr_rt_call(reinterpret_cast<kr::SrCpuState*>(ctx), target);
}

KRTDL_API void sr_rt_handle_svc(GuestContext* ctx, uint32_t svc_id) {
    return kr::sr_rt_handle_svc(reinterpret_cast<kr::SrCpuState*>(ctx), svc_id);
}

KRTDL_API void sr_rt_register_function(uint64_t guest_addr, void (*fn)(GuestContext*)) {
    RegisterGuestFunction(guest_addr, fn);
}

} // extern "C"