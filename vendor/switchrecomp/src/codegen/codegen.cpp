// RC-PIPE-003: codegen C backend — lower IR Module to C11 source.
// RC-PIPE-006: hot-path optimizations — std::string+reserve output buffer,
// fast integer-to-decimal conversion, direct append (no intermediate strings,
// no std::to_string / std::ostringstream on the per-instruction path).
#include "switchrecomp/codegen/codegen.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace sr::codegen {

namespace {

using sr::common::u32;
using sr::common::u64;

// Fast unsigned 64-bit -> decimal. Writes into |buf| (must hold >= 21 chars)
// and returns the number of characters written. Avoids std::to_string's
// locale/locale allocation overhead.
int FastU64ToDec(u64 v, char* buf) {
    if (v == 0) { buf[0] = '0'; return 1; }
    char tmp[21];
    int n = 0;
    while (v > 0) {
        tmp[n++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    }
    for (int i = 0; i < n; ++i) buf[i] = tmp[n - 1 - i];
    return n;
}

// Append a u64 in decimal to |out|.
void AppendDec(std::string& out, u64 v) {
    char buf[21];
    int n = FastU64ToDec(v, buf);
    out.append(buf, static_cast<size_t>(n));
}

// Append a u64 in lowercase hex to |out|.
void AppendHex(std::string& out, u64 v) {
    if (v == 0) { out.push_back('0'); return; }
    char tmp[17];
    int n = 0;
    while (v > 0) {
        int d = static_cast<int>(v & 0xF);
        tmp[n++] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
        v >>= 4;
    }
    for (int i = 0; i < n; ++i) out.push_back(tmp[n - 1 - i]);
}

// Register constants are modeled as constants holding the register index:
//  - integer registers: U64 type, index 0..30 (31 = ZR, excluded)
//  - FP S registers:    F32 type, index 0..31
//  - FP D registers:    F64 type, index 0..31
// F32 constants with a value >= 32 are always FMOV-immediate bit patterns
// (the smallest encodable f32 constant is 0.125 = 0x3E000000), so the index
// range uniquely identifies register references. Any F64 bit-pattern
// constant is likewise far above the index range.
bool IsXRegConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::U64 && c->value() < 31;
}
bool IsSpConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::Ptr && c->value() == 31;
}
bool IsScratchConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::Ptr && c->value() == 32;
}
bool IsZrConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::U64 && c->value() == 32;
}
bool IsFRegConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::F32 && c->value() < 32;
}
bool IsDRegConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::F64 && c->value() < 32;
}
bool IsHRegConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::H16 && c->value() < 32;
}
// SIMD stage 2: vector register index constant (V128 typed, value < 32).
bool IsVRegConstant(const ir::Constant* c) {
    return c->type().id == ir::TypeId::V128 && c->value() < 32;
}
bool IsRegConstant(const ir::Constant* c) {
    return IsXRegConstant(c) || IsFRegConstant(c) || IsDRegConstant(c) ||
           IsHRegConstant(c) || IsVRegConstant(c);
}

// Monotonic counter for generated block-local temporaries (names must be
// unique across the whole translation unit).
u64 NextTempId() {
    static u64 counter = 0;
    return ++counter;
}

u64 RegIndex(const ir::Value* v) {
    if (auto* c = dynamic_cast<const ir::Constant*>(v)) {
        if (IsSpConstant(c)) return 31;
        if (IsRegConstant(c)) return c->value();
    }
    return 0;
}

// Append a destination register write target ("ctx->x[N]" or "ctx->sp").
void AppendDestReg(const ir::Value* v, std::string& out) {
    if (auto* c = dynamic_cast<const ir::Constant*>(v)) {
        if (IsSpConstant(c)) {
            out.append("ctx->sp");
            return;
        }
        if (IsScratchConstant(c)) {
            out.append("ctx->sp_el0");
            return;
        }
        if (IsZrConstant(c)) {
            out.append("ctx->sp_el0");
            return;
        }
    }
    out.append("ctx->x[");
    AppendDec(out, RegIndex(v));
    out.push_back(']');
}

void AppendSignedLiteral(u64 value, std::string& out) {
    const long long s = static_cast<long long>(static_cast<int64_t>(value));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld", s);
    out.append(buf);
}

// Append an IR operand's C representation to |out|.
//  - Constant U64 with value < 31 -> register ctx->x[N]
//  - Constant F32 with value < 32 -> register sr_v_get_s(&ctx->v[N])
//  - Constant F64 with value < 32 -> register sr_v_get_d(&ctx->v[N])
//  - Constant F32 otherwise       -> float literal (%.9g, exact round-trip)
//  - Constant F64 otherwise       -> double literal (%.17g, exact round-trip)
//  - other constants              -> immediate decimal
//  - Instruction                  -> temp variable v<id>
void Stringify(const ir::Value* v, std::string& out) {
    if (!v) { out.push_back('0'); return; }
    if (auto* c = dynamic_cast<const ir::Constant*>(v)) {
        if (IsSpConstant(c)) {
            out.append("ctx->sp");
            return;
        }
        if (IsScratchConstant(c)) {
            out.append("ctx->sp_el0");
            return;
        }
        if (IsZrConstant(c)) {
            out.push_back('0');
            return;
        }
        if (IsXRegConstant(c)) {
            out.append("ctx->x[");
            AppendDec(out, c->value());
            out.push_back(']');
            return;
        }
        if (c->type().id == ir::TypeId::S32 ||
            c->type().id == ir::TypeId::S64) {
            AppendSignedLiteral(c->value(), out);
            return;
        }
        if (IsFRegConstant(c)) {
            out.append("sr_v_get_s(&ctx->v[");
            AppendDec(out, c->value());
            out.append("])");
            return;
        }
        if (IsDRegConstant(c)) {
            out.append("sr_v_get_d(&ctx->v[");
            AppendDec(out, c->value());
            out.append("])");
            return;
        }
        if (IsHRegConstant(c)) {
            out.append("(ctx->v[");
            AppendDec(out, c->value());
            out.append("].low & 0xFFFFu)");
            return;
        }
        if (c->type().id == ir::TypeId::F32) {
            union { u32 u; float f; } m;
            m.u = static_cast<u32>(c->value());
            char buf[32];
            // 9 significant digits guarantee exact f32 round-trip.
            std::snprintf(buf, sizeof(buf), "%.9g",
                          static_cast<double>(m.f));
            out.append("(float)");
            out.append(buf);
            return;
        }
        if (c->type().id == ir::TypeId::F64) {
            union { u64 u; double d; } m;
            m.u = c->value();
            char buf[64];
            // 17 significant digits guarantee exact double round-trip.
            std::snprintf(buf, sizeof(buf), "%.17g", m.d);
            out.append(buf);
            return;
        }
        AppendDec(out, c->value());
        return;
    }
    if (auto* i = dynamic_cast<const ir::Instruction*>(v)) {
        out.push_back('v');
        AppendDec(out, i->id());
        return;
    }
    out.push_back('0');
}

// RC-FP-002: signed integer register constants carry an S32/S64 type (ordinary
// integer register constants are U64). Used by Convert (SCVTF) to know the
// source width and emit the matching signed cast.
bool IsSignedIntRegConstant(const ir::Constant* c) {
    if (!c || c->value() >= 31) return false;
    const ir::TypeId id = c->type().id;
    return id == ir::TypeId::S32 || id == ir::TypeId::S64;
}

// RC-FP-002/003: stringify an operand in a floating-point compare context.
// |is_double| selects the F64 register bank and literal form.
//  - FP reg constant                  -> sr_v_get_s/d(&ctx->v[N])
//  - FP bit-pattern constant          -> exact round-trip literal
//  - other constant (e.g. U32 zero)   -> ((float)/(double)<decimal>
//  - instruction                      -> v<id>
void FpStringify(const ir::Value* v, std::string& out, bool is_double) {
    if (auto* c = dynamic_cast<const ir::Constant*>(v)) {
        if (!is_double && IsFRegConstant(c)) {
            out.append("sr_v_get_s(&ctx->v[");
            AppendDec(out, c->value());
            out.append("])");
            return;
        }
        if (is_double && IsDRegConstant(c)) {
            out.append("sr_v_get_d(&ctx->v[");
            AppendDec(out, c->value());
            out.append("])");
            return;
        }
        if (!is_double && c->type().id == ir::TypeId::F32) {
            union { u32 u; float f; } m;
            m.u = static_cast<u32>(c->value());
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.9g",
                          static_cast<double>(m.f));
            out.append("(float)");
            out.append(buf);
            return;
        }
        if (is_double && c->type().id == ir::TypeId::F64) {
            union { u64 u; double d; } m;
            m.u = c->value();
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", m.d);
            out.append(buf);
            return;
        }
        out.append(is_double ? "((double)" : "((float)");
        AppendDec(out, c->value());
        out.push_back(')');
        return;
    }
    Stringify(v, out);
}

// RC-FP-002: stringify a signed integer source for SCVTF. Register constants
// typed S32/S64 render as the matching signed read of ctx->x[N].
void SignedIntStringify(const ir::Value* v, std::string& out) {
    if (auto* c = dynamic_cast<const ir::Constant*>(v)) {
        if (IsSignedIntRegConstant(c)) {
            out.append(c->type().id == ir::TypeId::S32
                           ? "(int32_t)ctx->x["
                           : "(int64_t)ctx->x[");
            AppendDec(out, c->value());
            out.append("]");
            return;
        }
        if (IsXRegConstant(c)) {
            out.append("ctx->x[");
            AppendDec(out, c->value());
            out.push_back(']');
            return;
        }
        AppendDec(out, c->value());
        return;
    }
    Stringify(v, out);
}

// UCVTF: stringify an unsigned integer source register constant so 32-bit
// sources are truncated before conversion.
void UnsignedIntStringify(const ir::Value* v, std::string& out) {
    if (auto* c = dynamic_cast<const ir::Constant*>(v)) {
        if (c->value() < 31) {
            if (c->type().id == ir::TypeId::U32) {
                out.append("(uint32_t)ctx->x[");
                AppendDec(out, c->value());
                out.append("]");
            } else {
                out.append("ctx->x[");
                AppendDec(out, c->value());
                out.push_back(']');
            }
            return;
        }
    }
    Stringify(v, out);
}

// RC-FIX-002: append a Stringify'd operand wrapped in a C cast, e.g.
// "(int64_t)(ctx->x[0])". Used by the integer Compare lowering to build the
// signed/unsigned reads of each NZCV predicate without repeating casts.
void AppendWrapped(const ir::Value* v, const char* cast, std::string& out) {
    out.append(cast);
    out.push_back('(');
    Stringify(v, out);
    out.append(")");
}

// Build a width-cast operand expression, optionally shifted or inverted.
std::string BuildShiftedOperand(const ir::Value* v, bool is32, u64 shift_type,
                                u64 shift_amount, bool invert) {
    std::string e;
    Stringify(v, e);
    if (invert) e = "~(" + e + ")";
    if (shift_type >= 4u && shift_type <= 11u) {
        const bool sign = shift_type >= 8u;
        const u64 kind = shift_type & 3u;
        const char* cast;
        if (kind == 0u) cast = sign ? "(int64_t)(int8_t)" : "(uint64_t)(uint8_t)";
        else if (kind == 1u) cast = sign ? "(int64_t)(int16_t)" : "(uint64_t)(uint16_t)";
        else if (kind == 2u) cast = sign ? "(int64_t)(int32_t)" : "(uint64_t)(uint32_t)";
        else cast = sign ? "(int64_t)" : "(uint64_t)";
        std::string r = std::string(cast) + "(" + e + ")";
        if (shift_amount != 0u) {
            r = "(" + r + " << ";
            AppendDec(r, shift_amount);
            r.push_back(')');
        }
        return r;
    }
    const char* ucast = is32 ? "(uint32_t)" : "(uint64_t)";
    if (shift_type == 3u) {
        std::string r = "sr_rt_ror((uint64_t)(" + e + "), ";
        AppendDec(r, shift_amount);
        r.append(", ");
        AppendDec(r, is32 ? 32u : 64u);
        r.push_back(')');
        return r;
    }
    if (shift_type == 2u) {
        std::string r = std::string(is32 ? "(int32_t)" : "(int64_t)") +
                        "(" + e + ")";
        if (shift_amount != 0u) {
            r = "(" + r + " >> ";
            AppendDec(r, shift_amount);
            r.push_back(')');
        }
        return r;
    }
    std::string r = std::string(ucast) + "(" + e + ")";
    if (shift_type == 0u && shift_amount != 0u) {
        r = "(" + r + " << ";
        AppendDec(r, shift_amount);
        r.push_back(')');
    } else if (shift_type == 1u) {
        r = "(" + r + " >> ";
        AppendDec(r, shift_amount);
        r.push_back(')');
    }
    return r;
}

// Build an address expression from a base value and optional offset or
// register-index operands (index, shift amount, extend kind).
void BuildAddressExpr(const ir::Value* base, const ir::Value* extra0,
                      const ir::Value* extra1, const ir::Value* extra2,
                      std::string& out) {
    std::string b;
    Stringify(base, b);
    if (!extra0) {
        out.append(b);
        return;
    }
    bool is_index = false;
    if (auto* c = dynamic_cast<const ir::Constant*>(extra0)) {
        if (c->type().id == ir::TypeId::U64 && c->value() < 31) is_index = true;
    }
    if (is_index) {
        std::string idx;
        Stringify(extra0, idx);
        u64 shift = 0, extend = 0;
        if (auto* c = dynamic_cast<const ir::Constant*>(extra1)) shift = c->value();
        if (auto* c = dynamic_cast<const ir::Constant*>(extra2)) extend = c->value();
        if (extend == 1u) {
            idx = "((uint64_t)(uint32_t)(" + idx + "))";
        } else if (extend == 2u) {
            idx = "((uint64_t)(int64_t)(int32_t)(" + idx + "))";
        }
        if (shift != 0u) {
            idx = "(" + idx + " << ";
            AppendDec(idx, shift);
            idx.push_back(')');
        }
        out.append("(");
        out.append(b);
        out.append(" + ");
        out.append(idx);
        out.push_back(')');
        return;
    }
    std::string off;
    Stringify(extra0, off);
    out.append("(");
    out.append(b);
    out.append(" + (");
    out.append(off);
    out.append("))");
}

// Emit setting NZCV for SUBS (kind 0), ADDS/CMN (kind 1), or ANDS/TST
// (kind 2). Operands are C expression strings already width-cast where needed.
void EmitIntegerCompareNZCVExpr(const std::string& lhs,
                                const std::string& rhs, bool is32, u64 kind,
                                std::string& out) {
    const char* ucast = is32 ? "(uint32_t)" : "(uint64_t)";
    const char* scast = is32 ? "(int32_t)" : "(int64_t)";
    const char* sbit = is32 ? "31" : "63";
    const std::string a = std::string(ucast) + "(" + lhs + ")";
    const std::string b = std::string(ucast) + "(" + rhs + ")";
    std::string r;
    if (kind == 1u) {
        r = "(" + a + " + " + b + ")";
    } else if (kind == 2u) {
        r = "(" + a + " & " + b + ")";
    } else {
        r = "(" + a + " - " + b + ")";
    }
    const std::string n = "((uint32_t)(" + std::string(scast) + "(" + r + ") < 0))";
    const std::string z = "((uint32_t)(" + r + " == 0))";
    if (kind == 2u) {
        out.append("ctx->nzcv = (uint32_t)((");
        out.append(n);
        out.append(" << 31) | (");
        out.append(z);
        out.append(" << 30));");
        return;
    }
    const std::string c = (kind == 1u)
        ? "((uint32_t)(" + r + " < " + a + "))"
        : "((uint32_t)(" + a + " >= " + b + "))";
    std::string v;
    if (kind == 1u) {
        v = "((uint32_t)((((~(" + a + " ^ " + b + ")) & (" + a +
            " ^ " + r + ")) >> " + sbit + ") & 1u))";
    } else {
        v = "((uint32_t)((((" + a + " ^ " + b + ") & (" + a +
            " ^ " + r + ")) >> " + sbit + ") & 1u))";
    }
    out.append("ctx->nzcv = (uint32_t)((");
    out.append(n);
    out.append(" << 31) | (");
    out.append(z);
    out.append(" << 30) | (");
    out.append(c);
    out.append(" << 29) | (");
    out.append(v);
    out.append(" << 28));");
}

void EmitIntegerCompareNZCV(const ir::Value* a, const ir::Value* b,
                            bool is32, std::string& out) {
    std::string lhs, rhs;
    Stringify(a, lhs);
    Stringify(b, rhs);
    EmitIntegerCompareNZCVExpr(lhs, rhs, is32, 0u, out);
}

// RC-FP-002: append the C boolean expression for an ARM B.cond condition code
// over ctx->nzcv (N=bit31, Z=bit30, C=bit29, V=bit28). Covers all 16 codes;
// LT/LE/GT/GE compare N against V to implement the unordered semantics.
void AppendCondExpr(u64 cond, std::string& out) {
    const char* n = "((ctx->nzcv >> 31) & 1u)";
    const char* z = "((ctx->nzcv >> 30) & 1u)";
    const char* c = "((ctx->nzcv >> 29) & 1u)";
    const char* v = "((ctx->nzcv >> 28) & 1u)";
    switch (cond) {
        case 0: out.append(z); return;                                   // EQ
        case 1: out.append("("); out.append(z);
                out.append(" == 0)"); return;                            // NE
        case 2: out.append(c); return;                                   // CS/HS
        case 3: out.append("("); out.append(c);
                out.append(" == 0)"); return;                            // CC/LO
        case 4: out.append(n); return;                                   // MI
        case 5: out.append("("); out.append(n);
                out.append(" == 0)"); return;                            // PL
        case 6: out.append(v); return;                                   // VS
        case 7: out.append("("); out.append(v);
                out.append(" == 0)"); return;                            // VC
        case 8: out.append("("); out.append(c); out.append(" && (");
                out.append(z); out.append(" == 0))"); return;            // HI
        case 9: out.append("("); out.append(c);
                out.append(" == 0 || "); out.append(z);
                out.push_back(')'); return;                              // LS
        case 10: out.append("("); out.append(n); out.append(" == ");
                 out.append(v); out.push_back(')'); return;              // GE
        case 11: out.append("("); out.append(n); out.append(" != ");
                 out.append(v); out.push_back(')'); return;              // LT
        case 12: out.append("(("); out.append(z);
                 out.append(" == 0) && ("); out.append(n);
                 out.append(" == "); out.append(v);
                 out.append("))"); return;                               // GT
        case 13: out.append("("); out.append(z); out.append(" || (");
                 out.append(n); out.append(" != "); out.append(v);
                 out.append("))"); return;                               // LE
        case 14: out.push_back('1'); return;                             // AL
        default: out.push_back('0'); return;                             // NV
    }
}

// Collect ids of all Instruction operands referenced in a function so we can
// declare their temp variables at the top of the generated function.
void CollectReferencedInstructions(const ir::Function* fn,
                                   std::vector<u64>& ids) {
    for (const ir::BasicBlock* bb : fn->blocks()) {
        for (const ir::Instruction* i : bb->instructions()) {
            for (const ir::Value* op : i->operands()) {
                if (auto* oi = dynamic_cast<const ir::Instruction*>(op)) {
                    ids.push_back(oi->id());
                }
            }
        }
    }
}

// Lower a single IR instruction and append the C line directly to |out|.
// (No intermediate std::string is built.)
void LowerInstruction(const ir::Instruction* i, std::string& out) {
    using ir::Opcode;
    const auto& ops = i->operands();
    const ir::Value* op0 = ops.size() > 0 ? ops[0] : nullptr;
    const ir::Value* op1 = ops.size() > 1 ? ops[1] : nullptr;
    const ir::Value* op2 = ops.size() > 2 ? ops[2] : nullptr;

    u64 rd = RegIndex(op0);

    switch (i->opcode()) {
        case Opcode::Add:
        case Opcode::Sub:
        case Opcode::Mul:
        case Opcode::Div: {
            // F32/F64 instructions use the explicit {dst, src1, src2} form;
            // integer ops keep the {src0/dst, src1} form.
            const ir::TypeId tid = i->type().id;
            const bool isf32 = tid == ir::TypeId::F32;
            const bool isf64 = tid == ir::TypeId::F64;
            if (tid == ir::TypeId::V128) {
                // SIMD stage 2, route A: per-lane scalar loop (F32x4).
                ir::LaneInfo info = ir::GetLaneInfo(i->type().lane);
                const char* vsym;
                if (i->opcode() == Opcode::Add) vsym = " + ";
                else if (i->opcode() == Opcode::Sub) vsym = " - ";
                else if (i->opcode() == Opcode::Div) vsym = " / ";
                else vsym = " * ";
                u64 vd = RegIndex(ops[0]);
                u64 vn = RegIndex(ops[1]);
                u64 vm = RegIndex(ops[2]);
                out.append("#pragma omp simd\n    for (int sr_i = 0; sr_i < ");
                AppendDec(out, static_cast<u64>(info.lanes));
                out.append("; ++sr_i) sr_v_set_lane_s(&ctx->v[");
                AppendDec(out, vd);
                out.append("], sr_i, sr_v_get_lane_s(&ctx->v[");
                AppendDec(out, vn);
                out.append("], sr_i)");
                out.append(vsym);
                out.append("sr_v_get_lane_s(&ctx->v[");
                AppendDec(out, vm);
                out.append("], sr_i));");
                return;
            }
            if (isf32 || isf64) {
                const ir::Value* left = ops.size() > 1 ? ops[1] : nullptr;
                const ir::Value* right = ops.size() > 2 ? ops[2] : nullptr;
                const char* sym;
                if (i->opcode() == Opcode::Add) sym = " + ";
                else if (i->opcode() == Opcode::Sub) sym = " - ";
                else if (i->opcode() == Opcode::Div) sym = " / ";
                else sym = " * ";
                out.append(isf32 ? "sr_v_set_s(&ctx->v[" : "sr_v_set_d(&ctx->v[");
                AppendDec(out, rd);
                out.append("], ");
                Stringify(left, out);
                out.append(sym);
                Stringify(right, out);
                out.append(");");
                return;
            }
            if (ops.size() >= 3) {
                const bool is32 = tid == ir::TypeId::U32;
                std::string lhs =
                    BuildShiftedOperand(op1, is32, 0, 0, false);
                std::string rhs =
                    (i->opcode() == Opcode::Mul || i->opcode() == Opcode::Div)
                        ? BuildShiftedOperand(op2, is32, 0, 0, false)
                        : BuildShiftedOperand(
                              op2, is32,
                              ops.size() >= 6
                                  ? static_cast<u64>(
                                        dynamic_cast<const ir::Constant*>(ops[3])->value())
                                  : 0u,
                              ops.size() >= 6
                                  ? static_cast<u64>(
                                        dynamic_cast<const ir::Constant*>(ops[4])->value())
                                  : 0u,
                              ops.size() >= 6 &&
                                  dynamic_cast<const ir::Constant*>(ops[5])->value() != 0);
                u64 longmul_mode = 0;
                if (i->opcode() == Opcode::Mul && ops.size() >= 6) {
                    if (auto* mc = dynamic_cast<const ir::Constant*>(ops[5]))
                        longmul_mode = mc->value();
                }
                if (longmul_mode == 1u) {
                    lhs = "((uint64_t)(uint32_t)(" + lhs + "))";
                    rhs = "((uint64_t)(uint32_t)(" + rhs + "))";
                } else if (longmul_mode == 2u) {
                    lhs = "((uint64_t)(int64_t)(int32_t)(" + lhs + "))";
                    rhs = "((uint64_t)(int64_t)(int32_t)(" + rhs + "))";
                }
                std::string expr;
                bool signed_div = false;
                if (i->opcode() == Opcode::Div && ops.size() >= 4) {
                    if (auto* sc = dynamic_cast<const ir::Constant*>(ops[3]))
                        signed_div = sc->value() != 0;
                }
                if (i->opcode() == Opcode::Add) {
                    expr = "(" + lhs + " + " + rhs + ")";
                } else if (i->opcode() == Opcode::Sub) {
                    expr = "(" + lhs + " - " + rhs + ")";
                } else if (i->opcode() == Opcode::Mul) {
                    if (ops.size() >= 4 && op2) {
                        std::string addend =
                            BuildShiftedOperand(ops[3], is32, 0, 0, false);
                        bool subtract = false;
                        if (ops.size() >= 5) {
                            if (auto* sc = dynamic_cast<const ir::Constant*>(ops[4]))
                                subtract = sc->value() != 0;
                        }
                        if (subtract) {
                            expr = "(" + addend + " - (" + lhs + " * " + rhs + "))";
                        } else {
                            expr = "(" + lhs + " * " + rhs + " + " + addend + ")";
                        }
                    } else {
                        expr = "(" + lhs + " * " + rhs + ")";
                    }
                } else if (signed_div) {
                    if (is32) {
                        expr = "((uint32_t)(" + rhs +
                               ") == 0 ? 0 : ((uint32_t)(" + rhs +
                               ") == 0xFFFFFFFFu ? ((uint64_t)(uint32_t)(0u - (uint32_t)(" +
                               lhs + "))) : ((uint64_t)(uint32_t)((int32_t)(" + lhs +
                               ") / (int32_t)(" + rhs + ")))))";
                    } else {
                        expr = "((" + rhs +
                               ") == 0 ? 0 : ((" + rhs +
                               ") == UINT64_MAX ? ((uint64_t)(0ULL - (uint64_t)(" +
                               lhs + "))) : (uint64_t)((int64_t)(" + lhs +
                               ") / (int64_t)(" + rhs + "))))";
                    }
                } else {
                    expr = "((" + rhs + ") == 0 ? 0 : ((" + lhs + ") / (" +
                           rhs + ")))";
                }
                AppendDestReg(op0, out);
                out.append(" = ");
                if (is32) out.append("(uint64_t)(uint32_t)(");
                else out.append("(uint64_t)(");
                out.append(expr);
                out.push_back(')');
                out.push_back(';');
                return;
            }
            // Legacy in-place two-operand form.
            const char* sym;
            if (i->opcode() == Opcode::Add) sym = " + ";
            else if (i->opcode() == Opcode::Sub) sym = " - ";
            else if (i->opcode() == Opcode::Div) sym = " / ";
            else sym = " * ";
            out.append("ctx->x[");
            AppendDec(out, rd);
            out.append("] = ");
            Stringify(op0, out);
            out.append(sym);
            Stringify(op1, out);
            out.push_back(';');
            return;
        }
        case Opcode::Mov: {
            // Operands: {dst register constant, src}.
            const ir::TypeId dtid =
                op0 ? op0->type().id : ir::TypeId::Void;
            if (dtid == ir::TypeId::V128) {
                // SIMD stage 2: MOVI Vd -> bit-exact 4x32 lane image loaded via
                // sr_v_load16 (works as both C11 and C++).
                u64 lo = 0, hi = 0;
                if (auto* cc = dynamic_cast<const ir::Constant*>(op1)) {
                    lo = cc->value();
                    hi = cc->value_hi();
                }
                u64 t = NextTempId();
                out.append("{ uint32_t sr_t");
                AppendDec(out, t);
                out.append("[4] = {");
                u32 lane_bits[4] = {
                    static_cast<u32>(lo), static_cast<u32>(lo >> 32),
                    static_cast<u32>(hi), static_cast<u32>(hi >> 32)};
                for (int k = 0; k < 4; ++k) {
                    if (k) out.append(", ");
                    out.append("0x");
                    AppendHex(out, lane_bits[k]);
                    out.push_back('u');
                }
                out.append("}; sr_v_load16(&ctx->v[");
                AppendDec(out, RegIndex(op0));
                out.append("], sr_t");
                AppendDec(out, t);
                out.append("); }");
                return;
            }
            const bool dff = dtid == ir::TypeId::F32;
            const bool dfd = dtid == ir::TypeId::F64;
            if (dff || dfd) {
                // FMOV Sd/Dd, Wn/Xn: bitwise transfer from a GPR (zeroing the
                // unused upper bits of the vector register).
                if (auto* sc = dynamic_cast<const ir::Constant*>(op1)) {
                    if (IsXRegConstant(sc)) {
                        const u64 t = NextTempId();
                        out.append(dff ? "{ uint32_t sr_t" : "{ uint64_t sr_t");
                        AppendDec(out, t);
                        out.append(dff ? " = (uint32_t)ctx->x[" : " = ctx->x[");
                        AppendDec(out, sc->value());
                        out.append("]; __builtin_memcpy(&ctx->v[");
                        AppendDec(out, RegIndex(op0));
                        out.append("], &sr_t");
                        AppendDec(out, t);
                        out.append(dff ? ", 4); __builtin_memset((char*)&ctx->v[" : ", 8); __builtin_memset((char*)&ctx->v[");
                        AppendDec(out, RegIndex(op0));
                        out.append(dff ? "] + 4, 0, 12); }" : "] + 8, 0, 8); }");
                        return;
                    }
                }
                out.append(dff ? "sr_v_set_s(&ctx->v[" : "sr_v_set_d(&ctx->v[");
                AppendDec(out, RegIndex(op0));
                out.append("], ");
                Stringify(op1, out);
                out.append(");");
                return;
            }
            // FMOV Wd/Xd, Sn/Dn: bitwise transfer from an FP register to a GPR.
            if (op1) {
                if (auto* sc = dynamic_cast<const ir::Constant*>(op1)) {
                    if (IsFRegConstant(sc) || IsDRegConstant(sc)) {
                        const bool isd = IsDRegConstant(sc);
                        const u64 t = NextTempId();
                        out.append(isd ? "{ uint64_t sr_t" : "{ uint32_t sr_t");
                        AppendDec(out, t);
                        out.append("; __builtin_memcpy(&sr_t");
                        AppendDec(out, t);
                        out.append(", &ctx->v[");
                        AppendDec(out, sc->value());
                        out.append(isd ? "], 8); " : "], 4); ");
                        AppendDestReg(op0, out);
                        out.append(" = (uint64_t)sr_t");
                        AppendDec(out, t);
                        out.append("; }");
                        return;
                    }
                }
            }
            AppendDestReg(op0, out);
            out.append(" = ");
            if (dtid == ir::TypeId::U32) {
                out.append("(uint64_t)(uint32_t)(");
                Stringify(op1, out);
                out.append(")");
            } else {
                Stringify(op1, out);
            }
            out.push_back(';');
            return;
        }
        case Opcode::Neg: {
            // Vector NEG: operands {dst V128, src V128, U32 esize, U32 Q}.
            if (op0 && op0->type().id == ir::TypeId::V128) {
                u64 esize = 32, q = 0;
                if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 2 ? ops[2] : nullptr)) esize = c->value();
                if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 3 ? ops[3] : nullptr)) q = c->value();
                out.append("sr_v_neg(&ctx->v[");
                AppendDec(out, RegIndex(op0));
                out.append("], &ctx->v[");
                AppendDec(out, RegIndex(op1));
                out.append("], ");
                AppendDec(out, esize);
                out.append(", ");
                AppendDec(out, q);
                out.append(");");
                return;
            }
            // RC-FP-004: FNEG S/D. Operands {dst FReg/DReg constant, src}.
            const bool to_d =
                op0 && op0->type().id == ir::TypeId::F64;
            out.append(to_d ? "sr_v_set_d(&ctx->v[" : "sr_v_set_s(&ctx->v[");
            AppendDec(out, RegIndex(op0));
            out.append("], -");
            Stringify(op1, out);
            out.append(");");
            return;
        }
        case Opcode::Abs: {
            // RC-FP-004: FABS S/D -> fabsf()/fabs().
            const bool to_d =
                op0 && op0->type().id == ir::TypeId::F64;
            out.append(to_d ? "sr_v_set_d(&ctx->v[" : "sr_v_set_s(&ctx->v[");
            AppendDec(out, RegIndex(op0));
            out.append(to_d ? "], fabs(" : "], fabsf(");
            Stringify(op1, out);
            out.append("));");
            return;
        }
        case Opcode::Sqrt:
        case Opcode::FrintN:
        case Opcode::FrintP:
        case Opcode::FrintM:
        case Opcode::FrintZ:
        case Opcode::FrintA: {
            // RC-FP-005: 1-source FP unary lowered to a host libm call.
            //   FSQRT  -> sqrtf/sqrt
            //   FRINTN -> rintf/rint (round ties-to-even; uses the host
            //             rounding mode, which defaults to ties-to-even)
            //   FRINTP -> ceilf/ceil,  FRINTM -> floorf/floor
            //   FRINTZ -> truncf/trunc, FRINTA -> roundf/round
            // See docs/design/fp_rounding.md for the exact mapping/limits.
            const bool to_d =
                op0 && op0->type().id == ir::TypeId::F64;
            const char* fn_s;
            const char* fn_d;
            switch (i->opcode()) {
                case Opcode::Sqrt:   fn_s = "sqrtf";  fn_d = "sqrt";  break;
                case Opcode::FrintN: fn_s = "rintf";  fn_d = "rint";  break;
                case Opcode::FrintP: fn_s = "ceilf";  fn_d = "ceil";  break;
                case Opcode::FrintM: fn_s = "floorf"; fn_d = "floor"; break;
                case Opcode::FrintZ: fn_s = "truncf"; fn_d = "trunc"; break;
                default:             fn_s = "roundf"; fn_d = "round"; break;
            }
            out.append(to_d ? "sr_v_set_d(&ctx->v[" : "sr_v_set_s(&ctx->v[");
            AppendDec(out, RegIndex(op0));
            out.append("], ");
            out.append(to_d ? fn_d : fn_s);
            out.push_back('(');
            Stringify(op1, out);
            out.append("));");
            return;
        }
        case Opcode::Select: {
            // FP FCSEL: {dst, U32 cond, if_true, if_false}. Integer CSEL
            // uses the same operand shape with instruction type U32/U64.
            const ir::Value* op2 = ops.size() > 2 ? ops[2] : nullptr;
            const ir::Value* op3 = ops.size() > 3 ? ops[3] : nullptr;
            u64 cond = 0;
            if (auto* cc = dynamic_cast<const ir::Constant*>(op1))
                cond = cc->value();
            if (i->type().id == ir::TypeId::U64 ||
                i->type().id == ir::TypeId::U32) {
                const bool is32 = i->type().id == ir::TypeId::U32;
                std::string expr;
                expr.append("(");
                AppendCondExpr(cond, expr);
                expr.append(") ? (");
                expr.append(BuildShiftedOperand(op2, is32, 0, 0, false));
                expr.append(") : (");
                expr.append(BuildShiftedOperand(op3, is32, 0, 0, false));
                expr.append(")");
                AppendDestReg(op0, out);
                out.append(" = ");
                if (is32) out.append("(uint64_t)(uint32_t)(");
                else out.append("(uint64_t)(");
                out.append(expr);
                out.append(");");
                return;
            }
            const bool to_d =
                op0 && op0->type().id == ir::TypeId::F64;
            out.append(to_d ? "sr_v_set_d(&ctx->v[" : "sr_v_set_s(&ctx->v[");
            AppendDec(out, RegIndex(op0));
            out.append("], (");
            AppendCondExpr(cond, out);
            out.append(") ? (");
            Stringify(op2, out);
            out.append(") : (");
            Stringify(op3, out);
            out.append("));");
            return;
        }
        case Opcode::Broadcast: {
            // FDUP Vd.4S, Sn: copy scalar Sn to all four lanes.
            u64 vd = RegIndex(op0);
            out.append("for (int sr_i = 0; sr_i < 4; ++sr_i) "
                       "sr_v_set_lane_s(&ctx->v[");
            AppendDec(out, vd);
            out.append("], sr_i, ");
            Stringify(op1, out);
            out.append(");");
            return;
        }
        case Opcode::InsertLane: {
            // INS Vd.S[i], Sn: write one lane, all other bytes preserved.
            u64 vd = RegIndex(op0);
            u64 lane = 0;
            if (auto* lc = dynamic_cast<const ir::Constant*>(op1))
                lane = lc->value();
            out.append("sr_v_set_lane_s(&ctx->v[");
            AppendDec(out, vd);
            out.append("], ");
            AppendDec(out, lane);
            out.append(", ");
            Stringify(ops.size() > 2 ? ops[2] : nullptr, out);
            out.append(");");
            return;
        }
        case Opcode::ExtractLane: {
            // UMOV Wd, Vn.S[i]: read one lane, reinterpret f32 bits as u32
            // (union, same convention as the F32 literal rendering), and
            // zero-extend into the W register slot.
            u64 wd = RegIndex(op0);
            u64 lane = 0;
            if (auto* lc = dynamic_cast<const ir::Constant*>(ops[2]))
                lane = lc->value();
            u64 t = NextTempId();
            out.append("{ union { float f; uint32_t u; } sr_u");
            AppendDec(out, t);
            out.append("; sr_u");
            AppendDec(out, t);
            out.append(".f = sr_v_get_lane_s(&ctx->v[");
            AppendDec(out, RegIndex(op1));
            out.append("], ");
            AppendDec(out, lane);
            out.append("); ctx->x[");
            AppendDec(out, wd);
            out.append("] = sr_u");
            AppendDec(out, t);
            out.append(".u; }");
            return;
        }
        case Opcode::Ushl: {
            // USHL (vector): {dst V128, vn V128, vm V128, U32 esize, U32 Q}.
            u64 esize = 32, q = 0;
            if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 3 ? ops[3] : nullptr)) esize = c->value();
            if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 4 ? ops[4] : nullptr)) q = c->value();
            out.append("sr_v_ushl(&ctx->v[");
            AppendDec(out, RegIndex(op0));
            out.append("], &ctx->v[");
            AppendDec(out, RegIndex(op1));
            out.append("], &ctx->v[");
            AppendDec(out, RegIndex(op2));
            out.append("], ");
            AppendDec(out, esize);
            out.append(", ");
            AppendDec(out, q);
            out.append(");");
            return;
        }
        case Opcode::DupGpr: {
            // DUP (general): {dst V128, src GPR, U32 esize, U32 Q}.
            u64 esize = 32, q = 0;
            if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 2 ? ops[2] : nullptr)) esize = c->value();
            if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 3 ? ops[3] : nullptr)) q = c->value();
            out.append("sr_v_dup_gpr(&ctx->v[");
            AppendDec(out, RegIndex(op0));
            out.append("], (uint64_t)(");
            Stringify(op1, out);
            out.append("), ");
            AppendDec(out, esize);
            out.append(", ");
            AppendDec(out, q);
            out.append(");");
            return;
        }
        case Opcode::And:
        case Opcode::Or:
        case Opcode::Xor: {
            if (i->type().id == ir::TypeId::V128) {
                // Vector bitwise AND/ORR/EOR: {dst V128, vn V128, vm V128, U32 Q}.
                const char* vfn = i->opcode() == Opcode::And ? "sr_v_and"
                                : i->opcode() == Opcode::Or  ? "sr_v_orr"
                                                             : "sr_v_eor";
                u64 q = 0;
                if (auto* c = dynamic_cast<const ir::Constant*>(ops.size() > 3 ? ops[3] : nullptr)) q = c->value();
                out.append(vfn);
                out.append("(&ctx->v[");
                AppendDec(out, RegIndex(op0));
                out.append("], &ctx->v[");
                AppendDec(out, RegIndex(op1));
                out.append("], &ctx->v[");
                AppendDec(out, RegIndex(op2));
                out.append("], ");
                AppendDec(out, q);
                out.append(");");
                return;
            }
            const char* sym = i->opcode() == Opcode::And ? " & "
                            : i->opcode() == Opcode::Or  ? " | "
                                                         : " ^ ";
            if (ops.size() >= 3) {
                const bool is32 = i->type().id == ir::TypeId::U32;
                const std::string lhs =
                    BuildShiftedOperand(op1, is32, 0, 0, false);
                u64 st = 0, sa = 0;
                bool inv = false;
                if (ops.size() >= 6) {
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[3])) st = c->value();
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[4])) sa = c->value();
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[5])) inv = c->value() != 0;
                }
                const std::string rhs = BuildShiftedOperand(op2, is32, st, sa, inv);
                const std::string expr = "(" + lhs + sym + rhs + ")";
                AppendDestReg(op0, out);
                out.append(" = ");
                if (is32) out.append("(uint64_t)(uint32_t)(");
                else out.append("(uint64_t)(");
                out.append(expr);
                out.append(");");
                return;
            }
            out.append("ctx->x["); AppendDec(out, rd); out.append("] = ");
            Stringify(op0, out); out.append(sym); Stringify(op1, out); out.push_back(';');
            return;
        }
        case Opcode::Not: {
            if (ops.size() >= 2) {
                const bool is32 = i->type().id == ir::TypeId::U32;
                const std::string src = BuildShiftedOperand(op1, is32, 0, 0, false);
                AppendDestReg(op0, out);
                out.append(" = ");
                if (is32) out.append("(uint64_t)(uint32_t)(~");
                else out.append("(uint64_t)(~");
                out.append(src);
                out.append(");");
                return;
            }
            out.append("ctx->x["); AppendDec(out, rd); out.append("] = ~");
            Stringify(op0, out); out.push_back(';');
            return;
        }
        case Opcode::Shl:
        case Opcode::Shr:
        case Opcode::Sar: {
            if (ops.size() >= 3) {
                const bool is32 = i->type().id == ir::TypeId::U32;
                const std::string src =
                    BuildShiftedOperand(op1, is32, 0, 0, false);
                u64 amt_val = 0;
                bool const_amt = false;
                if (auto* ac = dynamic_cast<const ir::Constant*>(op2)) {
                    if (!IsRegConstant(ac) && !IsSpConstant(ac) &&
                        !IsScratchConstant(ac) && !IsZrConstant(ac) &&
                        !IsSignedIntRegConstant(ac)) {
                        const_amt = true;
                        amt_val = ac->value();
                    }
                }
                std::string amt;
                if (const_amt) {
                    AppendDec(amt, amt_val);
                } else {
                    amt = "((uint64_t)(";
                    Stringify(op2, amt);
                    amt += ") & ";
                    AppendDec(amt, is32 ? 31u : 63u);
                    amt += ")";
                }
                std::string expr;
                if (i->opcode() == Opcode::Shl) {
                    expr = "(" + src + " << " + amt + ")";
                } else if (i->opcode() == Opcode::Shr) {
                    expr = "(" + src + " >> " + amt + ")";
                } else {
                    expr = "(((int" + std::string(is32 ? "32_t)" : "64_t)") +
                           src + ") >> " + amt + ")";
                }
                AppendDestReg(op0, out);
                out.append(" = ");
                if (is32) out.append("(uint64_t)(uint32_t)(");
                else out.append("(uint64_t)(");
                out.append(expr);
                out.append(");");
                return;
            }
            out.append("ctx->x["); AppendDec(out, rd); out.append("] = ");
            if (i->opcode() == Opcode::Shl) {
                Stringify(op0, out); out.append(" << "); Stringify(op1, out);
            } else if (i->opcode() == Opcode::Shr) {
                out.append("(uint64_t)"); Stringify(op0, out);
                out.append(" >> "); Stringify(op1, out);
            } else {
                out.append("(int64_t)"); Stringify(op0, out);
                out.append(" >> "); Stringify(op1, out);
            }
            out.push_back(';');
            return;
        }
        case Opcode::Load: {
            const ir::TypeId ltid = i->type().id;
            const bool lf32 = ltid == ir::TypeId::F32;
            const bool lf64 = ltid == ir::TypeId::F64;
            if (ops.size() == 1) {
                // Legacy single-operand form: LDR Xt, [Xt].
                const u64 rt = RegIndex(op0);
                out.append("ctx->x["); AppendDec(out, rt);
                out.append("] = sr_rt_load(ctx, ");
                Stringify(op0, out);
                out.append(", 8, 0);");
                return;
            }
            const ir::Value* dst = op0;
            const u64 rt = RegIndex(dst);
            std::string addr;
            const bool extended_form = ops.size() >= 8;
            BuildAddressExpr(op1, ops.size() > 2 ? ops[2] : nullptr,
                             ops.size() > 3 ? ops[3] : nullptr,
                             ops.size() > 4 ? ops[4] : nullptr, addr);
            if (ltid == ir::TypeId::H16) {
                // LDR Ht: zero-extend the 16-bit value into Vt and clear the
                // rest of the 128-bit register.
                out.append("ctx->v["); AppendDec(out, rt);
                out.append("].low = sr_rt_load(ctx, "); out.append(addr);
                out.append(", 2, 0); ctx->v["); AppendDec(out, rt);
                out.append("].high = 0;");
                return;
            }
            if (lf32) {
                out.append("sr_v_set_s(&ctx->v["); AppendDec(out, rt);
                out.append("], sr_rt_load_f32(ctx, "); out.append(addr);
                out.append("));");
                return;
            }
            if (lf64) {
                out.append("sr_v_set_d(&ctx->v["); AppendDec(out, rt);
                out.append("], sr_rt_load_f64(ctx, "); out.append(addr);
                out.append("));");
                return;
            }
            if (ltid == ir::TypeId::V128) {
                out.append("ctx->v["); AppendDec(out, rt);
                out.append("].low = sr_rt_load(ctx, "); out.append(addr);
                out.append(", 8, 0); ctx->v["); AppendDec(out, rt);
                out.append("].high = sr_rt_load(ctx, ("); out.append(addr);
                out.append(") + 8, 8, 0);");
                return;
            }
            u32 size = 8, sign = 0;
            bool d32 = false;
            if (extended_form) {
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[5])) size = static_cast<u32>(c->value());
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[6])) sign = static_cast<u32>(c->value());
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[7])) d32 = c->value() == 0u ? false : true;
                if (ltid == ir::TypeId::S32 || ltid == ir::TypeId::U32) d32 = true;
            } else {
                switch (ltid) {
                    case ir::TypeId::U8:  size = 1; break;
                    case ir::TypeId::U16: size = 2; break;
                    case ir::TypeId::U32: size = 4; break;
                    case ir::TypeId::S8:  size = 1; sign = 1; break;
                    case ir::TypeId::S16: size = 2; sign = 1; break;
                    case ir::TypeId::S32: size = 4; sign = 1; break;
                    default: size = 8; break;
                }
            }
            AppendDestReg(dst, out);
            out.append(" = ");
            if (d32) out.append("(uint64_t)(uint32_t)(");
            out.append("sr_rt_load(ctx, "); out.append(addr);
            out.append(", "); AppendDec(out, size);
            out.append(", "); AppendDec(out, sign);
            out.push_back(')');
            if (d32) out.push_back(')');
            out.push_back(';');
            return;
        }
        case Opcode::Store: {
            const ir::TypeId stid = i->type().id;
            const ir::TypeId vtid =
                (op1 && (op1->type().id == ir::TypeId::F32 ||
                         op1->type().id == ir::TypeId::F64))
                    ? op1->type().id : stid;
            const bool vf32 = vtid == ir::TypeId::F32;
            const bool vf64 = vtid == ir::TypeId::F64;
            std::string addr;
            BuildAddressExpr(op0, ops.size() > 2 ? ops[2] : nullptr,
                             ops.size() > 3 ? ops[3] : nullptr,
                             ops.size() > 4 ? ops[4] : nullptr, addr);
            if (ops.size() < 2) {
                out.append("sr_rt_store(ctx, "); out.append(addr);
                out.append(", 0, 8);");
                return;
            }
            const u64 rt = RegIndex(op1);
            if (vtid == ir::TypeId::H16) {
                out.append("sr_rt_store(ctx, "); out.append(addr);
                out.append(", ctx->v["); AppendDec(out, rt);
                out.append("].low & 0xFFFFu, 2);");
                return;
            }
            if (stid == ir::TypeId::V128 || vtid == ir::TypeId::V128) {
                out.append("sr_rt_store(ctx, "); out.append(addr);
                out.append(", ctx->v["); AppendDec(out, rt);
                out.append("].low, 8); sr_rt_store(ctx, ("); out.append(addr);
                out.append(") + 8, ctx->v["); AppendDec(out, rt);
                out.append("].high, 8);");
                return;
            }
            if (vf32) {
                out.append("sr_rt_store_f32(ctx, "); out.append(addr);
                out.append(", sr_v_get_s(&ctx->v["); AppendDec(out, rt);
                out.append("]));");
                return;
            }
            if (vf64) {
                out.append("sr_rt_store_f64(ctx, "); out.append(addr);
                out.append(", sr_v_get_d(&ctx->v["); AppendDec(out, rt);
                out.append("]));");
                return;
            }
            u32 size = 8;
            switch (stid) {
                case ir::TypeId::U8:
                case ir::TypeId::S8:  size = 1; break;
                case ir::TypeId::U16:
                case ir::TypeId::S16: size = 2; break;
                case ir::TypeId::U32:
                case ir::TypeId::S32: size = 4; break;
                default: size = 8; break;
            }
            out.append("sr_rt_store(ctx, "); out.append(addr);
            out.append(", (uint64_t)("); Stringify(op1, out);
            out.append("), "); AppendDec(out, size); out.append(");");
            return;
        }
        case Opcode::Branch: {
            // RC-FIX-002: a Branch with one operand carries a resolved IR
            // instruction ordinal -> goto glabelN. Hand-built BasicBlock
            // branches (no operands) keep the legacy goto bb_ placeholder.
            u64 target = 0;
            if (auto* c = dynamic_cast<const ir::Constant*>(op0)) {
                target = c->value();
            }
            if (ops.size() == 1) {
                out.append("goto glabel");
            } else {
                out.append("goto bb_");
            }
            AppendDec(out, target);
            out.push_back(';');
            return;
        }
        case Opcode::CondBranch: {
            // B.cond form has 2 operands — op0 = U32 condition code,
            // op1 = U64 target IR ordinal. Emit a NZCV test with a forward
            // goto; false falls through, matching ARM semantics.
            const auto* cc = dynamic_cast<const ir::Constant*>(op0);
            if ((ops.size() == 2 || ops.size() == 3 || ops.size() == 4) && cc &&
                cc->type().id == ir::TypeId::U32) {
                u64 target = 0;
                if (auto* tc = dynamic_cast<const ir::Constant*>(op1))
                    target = tc->value();
                if (ops.size() == 4) {
                    // TBZ (cond 2) / TBNZ (cond 3): op2 = Rt, op3 = bit index.
                    u64 rt = 31;
                    if (auto* rc = dynamic_cast<const ir::Constant*>(op2))
                        rt = rc->value();
                    u64 bit = 0;
                    if (auto* bc = dynamic_cast<const ir::Constant*>(ops[3]))
                        bit = bc->value();
                    const bool branch_if_zero = cc->value() == 2u;
                    if (rt >= 31u) {
                        if (branch_if_zero) {
                            out.append("goto glabel");
                            AppendDec(out, target);
                            out.push_back(';');
                        }
                    } else {
                        out.append("if (((ctx->x[");
                        AppendDec(out, rt);
                        out.append("] >> ");
                        AppendDec(out, bit & 63u);
                        out.append(branch_if_zero
                                       ? ") & 1ULL) == 0) goto glabel"
                                       : ") & 1ULL) != 0) goto glabel");
                        AppendDec(out, target);
                        out.push_back(';');
                    }
                    return;
                }
                if (ops.size() == 3) {
                    // CBZ (cond 0) / CBNZ (cond 1): op2 = Rt register constant.
                    u64 rt = 31;
                    bool is32 = false;
                    if (auto* rc = dynamic_cast<const ir::Constant*>(op2)) {
                        rt = rc->value();
                        is32 = rc->type().id == ir::TypeId::U32;
                    }
                    const bool branch_if_zero = cc->value() == 0u;
                    if (rt >= 31u) {
                        if (branch_if_zero) {
                            out.append("goto glabel");
                            AppendDec(out, target);
                            out.push_back(';');
                        }
                    } else {
                        out.append(is32 ? "if ((uint32_t)ctx->x[" : "if (ctx->x[");
                        AppendDec(out, rt);
                        out.append(branch_if_zero ? "] == 0) goto glabel"
                                                 : "] != 0) goto glabel");
                        AppendDec(out, target);
                        out.push_back(';');
                    }
                    return;
                }
                out.append("if (");
                AppendCondExpr(cc->value(), out);
                out.append(") goto glabel");
                AppendDec(out, target);
                out.append(";");
                return;
            }
            // Other forms (hand-built IR): existing placeholder.
            u64 cond = RegIndex(op0);
            out.append("if (ctx->x["); AppendDec(out, cond);
            out.append("]) goto bb_1; else goto bb_0;");
            return;
        }
        case Opcode::Return:
            out.append("return;");
            return;
        case Opcode::Call:
            // A callee can return through a different link register value than
            // the static return address (e.g. a helper that restores x30 from a
            // caller-saved copy). Detect that case so the caller stops instead
            // of falling through with the changed x30.
            out.append("{ uint64_t sr_ret = ctx->x[30]; sr_rt_call(ctx, ");
            Stringify(op0, out);
            out.append("); if (ctx->x[30] != sr_ret) return; }");
            return;
        case Opcode::TailCall: {
            out.append("{ SrGuestFunction krdtl_next = sr_rt_resolve_target(ctx, ");
            Stringify(op0, out);
            out.append("); if (krdtl_next != 0) { __attribute__((musttail)) return krdtl_next(ctx); } return; }");
            return;
        }
        case Opcode::CondTailCall: {
            const auto* cc = dynamic_cast<const ir::Constant*>(op0);
            const auto* tc = dynamic_cast<const ir::Constant*>(op1);
            if (!cc || !tc) {
                out.append("return;");
                return;
            }
            const u64 target = tc->value();
            auto emit_tail = [&]() {
                out.append("{ SrGuestFunction krdtl_next = sr_rt_resolve_target(ctx, ");
                AppendDec(out, target);
                out.append("); if (krdtl_next != 0) { __attribute__((musttail)) return krdtl_next(ctx); } return; }");
            };
            if (ops.size() == 4) {
                u64 rt = 31, bit = 0;
                if (auto* rc = dynamic_cast<const ir::Constant*>(op2)) rt = rc->value();
                if (auto* bc = dynamic_cast<const ir::Constant*>(ops[3])) bit = bc->value();
                const bool branch_if_zero = cc->value() == 2u;
                if (rt >= 31u) {
                    if (branch_if_zero) {
                        emit_tail();
                        out.push_back(';');
                    }
                } else {
                    out.append("if (((ctx->x[");
                    AppendDec(out, rt);
                    out.append("] >> ");
                    AppendDec(out, bit & 63u);
                    out.append(branch_if_zero ? ") & 1ULL) == 0) { "
                                             : ") & 1ULL) != 0) { ");
                    emit_tail();
                    out.append(" }");
                }
                return;
            }
            if (ops.size() == 3) {
                u64 rt = 31;
                bool is32 = false;
                if (auto* rc = dynamic_cast<const ir::Constant*>(op2)) {
                    rt = rc->value();
                    is32 = rc->type().id == ir::TypeId::U32;
                }
                const bool branch_if_zero = cc->value() == 0u;
                if (rt >= 31u) {
                    if (branch_if_zero) {
                        emit_tail();
                        out.push_back(';');
                    }
                } else {
                    out.append(is32 ? "if ((uint32_t)ctx->x[" : "if (ctx->x[");
                    AppendDec(out, rt);
                    out.append(branch_if_zero ? "] == 0) { " : "] != 0) { ");
                    emit_tail();
                    out.append(" }");
                }
                return;
            }
            out.append("if (");
            AppendCondExpr(cc->value(), out);
            out.append(") { ");
            emit_tail();
            out.append(" }");
            return;
        }
        case Opcode::IndirectBranch: {
            u64 reg = RegIndex(op0);
            bool link = true;
            if (ops.size() >= 2) {
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[1]))
                    link = c->value() != 0u;
            }
            if (link) {
                out.append("{ uint64_t sr_ret = ctx->x[30]; sr_rt_call(ctx, ctx->x[");
                AppendDec(out, reg);
                out.append("]); if (ctx->x[30] != sr_ret) return; }");
            } else {
                out.append("{ SrGuestFunction krdtl_next = sr_rt_resolve_target(ctx, ctx->x[");
                AppendDec(out, reg);
                out.append("]); if (krdtl_next != 0) { __attribute__((musttail)) return krdtl_next(ctx); } return; }");
            }
            return;
        }
        case Opcode::Cast:
            out.append("ctx->x["); AppendDec(out, rd); out.append("] = (uint64_t)");
            Stringify(op0, out); out.push_back(';');
            return;
        case Opcode::Compare: {
            // RC-FIX-002/003: dispatch on the operand type. Integer CMP (both
            // operands integer-typed; the instruction type carries U32/U64
            // width) and FCMP S/D write the same ctx->nzcv.
            const ir::TypeId ctid =
                op0 ? op0->type().id : ir::TypeId::Void;
            const bool is_fp32 = ctid == ir::TypeId::F32;
            const bool is_fp64 = ctid == ir::TypeId::F64;
            if (!is_fp32 && !is_fp64) {
                const bool is32 = i->type().id == ir::TypeId::U32;
                u64 kind = 0, st = 0, sa = 0;
                if (ops.size() >= 3) {
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[2]))
                        kind = c->value();
                }
                bool inv = false;
                if (ops.size() >= 5) {
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[3]))
                        st = c->value();
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[4]))
                        sa = c->value();
                }
                if (ops.size() >= 6) {
                    if (auto* c = dynamic_cast<const ir::Constant*>(ops[5]))
                        inv = c->value() != 0u;
                }
                std::string lhs, rhs;
                Stringify(op0, lhs);
                if (st == 0u && sa == 0u && !inv) Stringify(op1, rhs);
                else rhs = BuildShiftedOperand(op1, is32, st, sa, inv);
                EmitIntegerCompareNZCVExpr(lhs, rhs, is32, kind, out);
                return;
            }
            // RC-FP-002/003: FCMP S/D. Build NZCV directly from ordered C
            // compares: N = a<b, Z = a==b, C = a>=b (false on NaN),
            // V = unordered.
            const bool isd = is_fp64;
            out.append(
                "ctx->nzcv = (uint32_t)("
                "((uint32_t)(");
            FpStringify(op0, out, isd);
            out.append(" < ");
            FpStringify(op1, out, isd);
            out.append(") << 31) | ((uint32_t)(");
            FpStringify(op0, out, isd);
            out.append(" == ");
            FpStringify(op1, out, isd);
            out.append(") << 30) | ((uint32_t)(");
            FpStringify(op0, out, isd);
            out.append(" >= ");
            FpStringify(op1, out, isd);
            out.append(") << 29) | ((uint32_t)(((");
            FpStringify(op0, out, isd);
            out.append(" != ");
            FpStringify(op0, out, isd);
            out.append(") || (");
            FpStringify(op1, out, isd);
            out.append(" != ");
            FpStringify(op1, out, isd);
            out.append("))) << 28));");
            return;
        }
        case Opcode::Ccmp: {
            const bool is32 = i->type().id == ir::TypeId::U32;
            u64 nzcv = 0, cond = 0, kind = 0;
            if (ops.size() >= 5) {
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[2])) nzcv = c->value();
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[3])) cond = c->value();
                if (auto* c = dynamic_cast<const ir::Constant*>(ops[4])) kind = c->value();
            }
            std::string lhs, rhs;
            Stringify(op0, lhs);
            Stringify(op1, rhs);
            out.append("if (");
            AppendCondExpr(cond, out);
            out.append(") { ");
            EmitIntegerCompareNZCVExpr(lhs, rhs, is32, kind, out);
            out.append(" } else { ctx->nzcv = (uint32_t)(((uint32_t)(");
            AppendDec(out, nzcv & 0xFu);
            out.append(")) << 28); }");
            return;
        }
        case Opcode::Rbit: {
            const bool is32 = i->type().id == ir::TypeId::U32;
            out.append(is32 ? "{ uint32_t sr_tmp = (uint32_t)("
                            : "{ uint64_t sr_tmp = (uint64_t)(");
            Stringify(op1, out);
            out.append("); uint64_t sr_res = 0; for (int sr_i = 0; sr_i < ");
            out.append(is32 ? "32" : "64");
            out.append("; ++sr_i) { sr_res = (sr_res << 1) | (sr_tmp & 1u); sr_tmp >>= 1; } ");
            AppendDestReg(op0, out);
            out.append(" = sr_res; }");
            return;
        }
        case Opcode::Clz: {
            const bool is32 = i->type().id == ir::TypeId::U32;
            out.append(is32 ? "{ uint32_t sr_val = (uint32_t)("
                            : "{ uint64_t sr_val = (uint64_t)(");
            Stringify(op1, out);
            out.append("); ");
            AppendDestReg(op0, out);
            if (is32) {
                out.append(" = (sr_val == 0 ? 32 : (uint64_t)__builtin_clz(sr_val)); }");
            } else {
                out.append(" = (sr_val == 0 ? 64 : (uint64_t)__builtin_clzll(sr_val)); }");
            }
            return;
        }
        case Opcode::Rev: {
            const bool is32 = i->type().id == ir::TypeId::U32;
            out.append(is32 ? "{ uint32_t sr_tmp = (uint32_t)("
                            : "{ uint64_t sr_tmp = (uint64_t)(");
            Stringify(op1, out);
            out.append(is32
                ? "); uint64_t sr_res = (uint64_t)__builtin_bswap32(sr_tmp); "
                : "); uint64_t sr_res = (uint64_t)__builtin_bswap64(sr_tmp); ");
            AppendDestReg(op0, out);
            out.append(" = sr_res; }");
            return;
        }
        case Opcode::Rev16: {
            const bool is32 = i->type().id == ir::TypeId::U32;
            out.append(is32 ? "{ uint32_t sr_tmp = (uint32_t)("
                            : "{ uint64_t sr_tmp = (uint64_t)(");
            Stringify(op1, out);
            if (is32) {
                out.append("); uint64_t sr_res = (uint64_t)(((sr_tmp & 0x00FF00FFu) << 8) | ((sr_tmp >> 8) & 0x00FF00FFu)); ");
            } else {
                out.append("); uint64_t sr_res = (uint64_t)(((sr_tmp & 0x00FF00FF00FF00FFULL) << 8) | ((sr_tmp >> 8) & 0x00FF00FF00FF00FFULL)); ");
            }
            AppendDestReg(op0, out);
            out.append(" = sr_res; }");
            return;
        }
        case Opcode::Rev32: {
            // 64-bit: reverse byte order within each 32-bit word.
            out.append("{ uint64_t sr_tmp = (uint64_t)(");
            Stringify(op1, out);
            out.append("); uint64_t sr_res = (uint64_t)((uint64_t)__builtin_bswap32((uint32_t)sr_tmp) | ((uint64_t)__builtin_bswap32((uint32_t)(sr_tmp >> 32)) << 32)); ");
            AppendDestReg(op0, out);
            out.append(" = sr_res; }");
            return;
        }
        case Opcode::UcvtfScalar: {
            // UCVTF Sd, Sn (SIMD scalar, integer): convert the raw unsigned
            // integer in the low bits of Vn to an FP value in Vd.
            const ir::TypeId dtid = i->type().id;
            const u64 rd = RegIndex(op0);
            const u64 rn = RegIndex(op1);
            if (dtid == ir::TypeId::F64) {
                out.append("sr_v_set_d(&ctx->v["); AppendDec(out, rd);
                out.append("], (double)(uint64_t)(ctx->v["); AppendDec(out, rn);
                out.append("].low)); ctx->v["); AppendDec(out, rd);
                out.append("].high = 0;");
            } else {
                out.append("sr_v_set_s(&ctx->v["); AppendDec(out, rd);
                out.append("], (float)(uint32_t)(ctx->v["); AppendDec(out, rn);
                out.append("].low)); ctx->v["); AppendDec(out, rd);
                out.append("].low &= 0xFFFFFFFFULL; ctx->v["); AppendDec(out, rd);
                out.append("].high = 0;");
            }
            return;
        }
        case Opcode::Convert: {
            // RC-FP-002/003: operands {dst register constant, src}. Instruction
            // type is the destination type: S32/S64 for FCVTZS, F32/F64 for
            // SCVTF.
            const ir::TypeId dtid = i->type().id;
            u64 dst_idx = 0;
            if (auto* dc = dynamic_cast<const ir::Constant*>(op0))
                dst_idx = dc->value();

            if (dtid == ir::TypeId::F32 || dtid == ir::TypeId::F64) {
                // RC-FP-004: FCVT S<->D (source is also F32/F64).
                const ir::TypeId src_tid =
                    op1 ? op1->type().id : ir::TypeId::Void;
                if (src_tid == ir::TypeId::F32 ||
                    src_tid == ir::TypeId::F64) {
                    const bool to_d = dtid == ir::TypeId::F64;
                    out.append(to_d ? "sr_v_set_d(&ctx->v[" : "sr_v_set_s(&ctx->v[");
                    AppendDec(out, dst_idx);
                    out.append(to_d ? "], (double)" : "], (float)");
                    Stringify(op1, out);
                    out.append(");");
                    return;
                }
                // SCVTF/UCVTF Sd/Dd, Wn/Xn: matching float kind and cast.
                // With a third operand (#fbits) this is the fixed-point form:
                // result = (float|double)src * 2^-fbits (power-of-two scale is
                // exact, so the only rounding is the integer->FP conversion).
                const bool to_d = dtid == ir::TypeId::F64;
                const bool src_signed = src_tid == ir::TypeId::S32 ||
                                        src_tid == ir::TypeId::S64;
                const bool is_fixed = ops.size() >= 3;
                u64 fbits = 0;
                if (is_fixed) {
                    if (auto* fc = dynamic_cast<const ir::Constant*>(ops[2]))
                        fbits = fc->value();
                }
                out.append(to_d ? "sr_v_set_d(&ctx->v[" : "sr_v_set_s(&ctx->v[");
                AppendDec(out, dst_idx);
                if (is_fixed) out.append(to_d ? "], (double)(" : "], (float)(");
                else out.append(to_d ? "], (double)" : "], (float)");
                if (src_signed) SignedIntStringify(op1, out);
                else UnsignedIntStringify(op1, out);
                if (is_fixed) {
                    out.append(to_d ? ") * 0x1.0p-" : ") * 0x1.0p-");
                    out.append(std::to_string(fbits));
                    if (!to_d) out.push_back('f');
                }
                out.append(");");
                return;
            }

            // FCVTZS Wd/Xd, Sn/Dn with ARM saturating semantics. A bare C
            // float->int cast is undefined behavior when the value is out of
            // range (and on NaN), so emit an explicit, ordered clamp:
            // NaN -> 0; >= +2^N -> INT_MAX; <= -2^N -> INT_MIN; otherwise the
            // cast (guaranteed in range) truncates toward zero. The whole
            // expression is integer-typed and widened to uint64 for ctx->x[]
            // storage (well-defined).
            const bool src_d_actual =
                op1 && op1->type().id == ir::TypeId::F64;
            // FCVTZS/FCVTZU (scalar, fixed-point): the third operand is
            // #fbits. Scale the source by 2^fbits as a double; the clamp
            // below then saturates the scaled value to the destination type.
            std::string fixed_src;
            if (ops.size() >= 3) {
                u64 fbits = 0;
                if (auto* fc = dynamic_cast<const ir::Constant*>(ops[2]))
                    fbits = fc->value();
                fixed_src.append("((double)(");
                FpStringify(op1, fixed_src, src_d_actual);
                fixed_src.append(") * 0x1.0p");
                fixed_src.append(std::to_string(fbits));
                fixed_src.append(")");
            }
            const bool src_d = src_d_actual || !fixed_src.empty();
            auto EmitSrcFp = [&]() {
                if (!fixed_src.empty()) { out.append(fixed_src); return; }
                const ir::Value* sv = op1;
                const bool sd = src_d;
                FpStringify(sv, out, sd);
            };
            const bool is_unsigned =
                dtid == ir::TypeId::U64 || dtid == ir::TypeId::U32;
            const bool is64 =
                dtid == ir::TypeId::S64 || dtid == ir::TypeId::U64;
            out.append("ctx->x["); AppendDec(out, dst_idx);
            out.append("] = (uint64_t)(");
            if (is_unsigned) {
                const char* zero = src_d ? "0.0" : "0.0f";
                if (is64) {
                    const char* hi = src_d ? "0x1.0p64"
                                           : "18446744073709551616.0f";
                    out.append("isnan(");
                    EmitSrcFp();
                    out.append(") ? (uint64_t)0 : (");
                    EmitSrcFp();
                    out.append(" <= "); out.append(zero);
                    out.append(" ? (uint64_t)0 : (");
                    EmitSrcFp();
                    out.append(" >= "); out.append(hi);
                    out.append(" ? (uint64_t)18446744073709551615ULL : "
                               "(uint64_t)");
                    EmitSrcFp();
                    out.append("))");
                } else {
                    const char* hi = src_d ? "4294967296.0"
                                           : "4294967296.0f";
                    out.append("isnan(");
                    EmitSrcFp();
                    out.append(") ? (uint64_t)0 : (");
                    EmitSrcFp();
                    out.append(" <= "); out.append(zero);
                    out.append(" ? (uint64_t)0 : (");
                    EmitSrcFp();
                    out.append(" >= "); out.append(hi);
                    out.append(" ? (uint64_t)4294967295ULL : "
                               "(uint64_t)(uint32_t)");
                    EmitSrcFp();
                    out.append("))");
                }
                out.append(");");
                return;
            }
            if (is64) {
                // 2^63 is exactly representable as double (and f32). For a
                // double source the C11 hex float literal 0x1.0p63 is emitted
                // (exact by construction); the f32-source path keeps the
                // decimal double threshold (f32 is promoted for compares).
                const char* hi = src_d ? "0x1.0p63"
                                       : "9223372036854775808.0";
                const char* lo = src_d ? "-0x1.0p63"
                                       : "-9223372036854775808.0";
                out.append("isnan(");
                EmitSrcFp();
                out.append(") ? (int64_t)0 : (");
                EmitSrcFp();
                out.append(" >= ");
                out.append(hi);
                out.append(" ? (int64_t)"
                           "9223372036854775807LL : (");
                EmitSrcFp();
                out.append(" <= ");
                out.append(lo);
                out.append(" ? "
                           "(-9223372036854775807LL - 1) : "
                           "(int64_t)");
                EmitSrcFp();
                out.append("))");
            } else {
                // 2^31 = 2147483648.0 is exactly representable; any source
                // value at or beyond it saturates. INT_MIN is written as
                // (-2147483647 - 1) so no out-of-range integer literal or
                // implementation-defined narrowing is ever produced.
                const char* lit = src_d ? "2147483648.0" : "2147483648.0f";
                out.append("isnan(");
                EmitSrcFp();
                out.append(") ? 0 : (");
                EmitSrcFp();
                out.append(" >= ");
                out.append(lit);
                out.append(" ? 2147483647 : (");
                EmitSrcFp();
                out.append(" <= -");
                out.append(lit);
                out.append(" ? (-2147483647 - 1) : "
                           "(int32_t)");
                EmitSrcFp();
                out.append("))");
            }
            out.append(");");
            return;
        }
        case Opcode::Nop:
            out.append("/* nop */");
            return;
        case Opcode::ReadSysReg: {
            AppendDestReg(op0, out);
            out.append(" = sr_rt_read_sysreg(ctx, (uint32_t)(");
            Stringify(op1, out);
            out.append("));");
            return;
        }
        case Opcode::WriteSysReg: {
            out.append("sr_rt_write_sysreg(ctx, (uint32_t)(");
            Stringify(op0, out);
            out.append("), ");
            Stringify(op1, out);
            out.append(");");
            return;
        }
        case Opcode::MulHigh: {
            bool is_signed = false;
            if (ops.size() >= 4) {
                if (auto* sc = dynamic_cast<const ir::Constant*>(ops[3]))
                    is_signed = sc->value() != 0;
            }
            std::string lhs, rhs;
            Stringify(op1, lhs);
            Stringify(op2, rhs);
            AppendDestReg(op0, out);
            out.append(" = (uint64_t)((");
            if (is_signed) {
                out.append("(__int128)(int64_t)(");
                out.append(lhs);
                out.append(") * (int64_t)(");
                out.append(rhs);
                out.append(")) >> 64);");
            } else {
                out.append("(unsigned __int128)(uint64_t)(");
                out.append(lhs);
                out.append(") * (uint64_t)(");
                out.append(rhs);
                out.append(")) >> 64);");
            }
            return;
        }
        case Opcode::Svc:
            out.append("sr_rt_handle_svc(ctx, ");
            Stringify(op0, out); out.append(");");
            return;
        case Opcode::Undefined:
            out.append("/* unimplemented opcode */");
            return;
    }
    out.append("/* unimplemented opcode */");
}

} // namespace

common::Result<std::string> GenerateC(const ir::Module& module,
                                      const CodegenOptions& options) {
    // RC-PIPE-006: use a single std::string with reserve instead of
    // std::ostringstream. The header is ~700 bytes; per-function body grows
    // roughly with instruction count, so reserve a conservative amount.
    std::string out;
    out.reserve(2048);

    if (options.emit_preamble) {
        out.append("#include <stdint.h>\n");
        // RC-FIX-002: isnan() for the FCVTZS saturation clamp.
        out.append("#include <math.h>\n\n");
        out.append("#ifdef __cplusplus\n");
        out.append("#include \"switchrecomp/runtime/runtime.h\"\n");
        out.append("using sr::runtime::GuestContext;\n");
        out.append("#else\n");
        // Fallback pure-C path: pull in sr_vreg + the sr_v_* accessors so the same
        // emitted lines work as C11. Resolved via the -I include dir on the host
        // compile command (same route runtime.h is found on the C++ path).
        out.append("#include \"switchrecomp/runtime/vreg.h\"\n");
        out.append("typedef struct GuestContext {\n");
        out.append("    uint64_t x[31];\n");
        out.append("    uint64_t sp;\n");
        out.append("    uint64_t pc;\n");
        out.append("    uint32_t nzcv;\n");
        out.append("    sr_vreg v[32];\n");
        out.append("    uint32_t fpcr;\n");
        out.append("    uint32_t fpsr;\n");
        out.append("    uint64_t shared_counter;\n");
        out.append("    uint64_t thread_handle;\n");
        out.append("} GuestContext;\n");
        out.append("#endif\n\n");
        out.append("#ifdef __cplusplus\n");
        out.append("extern \"C\" {\n");
        out.append("#endif\n");
        out.append("void* sr_rt_guest_to_host(GuestContext* ctx, uint64_t addr, uint64_t size, int write);\n");
        out.append("void  sr_rt_call(GuestContext* ctx, uint64_t target);\n");
        out.append("void  sr_rt_handle_svc(GuestContext* ctx, uint32_t svc_id);\n");
        out.append("void  sr_rt_register_function(uint64_t guest_addr, void(*fn)(GuestContext*));\n");
        out.append("#ifdef __cplusplus\n");
        out.append("}\n");
        out.append("#endif\n\n");
    }

    for (const ir::Function* fn : module.functions()) {
        out.append("void fn_");
        if (options.prefix_module_name && !options.module_name.empty()) {
            out.append(options.module_name);
            out.push_back('_');
        }
        AppendHex(out, fn->guest_address());
        out.append("(GuestContext* ctx) {\n");

        // RC-PIPE-006: use a sorted vector + unique instead of unordered_set
        // to avoid hash overhead on the hot path.
        std::vector<u64> ref_ids;
        CollectReferencedInstructions(fn, ref_ids);
        std::sort(ref_ids.begin(), ref_ids.end());
        ref_ids.erase(std::unique(ref_ids.begin(), ref_ids.end()), ref_ids.end());
        for (u64 id : ref_ids) {
            out.append("    uint64_t v");
            AppendDec(out, id);
            out.append(" = 0;\n");
        }

        size_t bb_idx = 0;
        // RC-FP-002: function-global ordinal of each IR instruction. Every
        // instruction gets a "glabel<N>:" label so B.cond can branch to the
        // resolved target ordinal from any point in the function.
        size_t instr_ordinal = 0;
        for (const ir::BasicBlock* bb : fn->blocks()) {
            out.append("bb_");
            AppendDec(out, bb_idx);
            out.append(":\n");
            for (const ir::Instruction* i : bb->instructions()) {
                out.append("    glabel");
                AppendDec(out, instr_ordinal);
                out.append(":\n    ");
                LowerInstruction(i, out);
                out.push_back('\n');
                ++instr_ordinal;
            }
            ++bb_idx;
        }
        out.append("}\n\n");
    }

    return out;
}

} // namespace sr::codegen
