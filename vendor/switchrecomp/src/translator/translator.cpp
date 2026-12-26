// ARM64 -> IR decode pipeline (Phase 1: RC-PIPE-002 core + RC-PIPE-005
// extended coverage). Handles ADRP, ADD (shifted reg), LDP/STP, MADD/MSUB,
// LDR/STR (register offset), MOVK, CBZ/CBNZ, and the original 22 opcodes.
#include "switchrecomp/translator/translator.h"

#include "switchrecomp/ir/ir.h"

#include <cstdio>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sr::translator {

using sr::common::u32;
using sr::common::u64;
using sr::common::u8;
using sr::common::usize;
using sr::common::s64;
using sr::ir::BasicBlock;
using sr::ir::Constant;
using sr::ir::Function;
using sr::ir::Instruction;
using sr::ir::IRBuilder;
using sr::ir::LaneKind;
using sr::ir::Module;
using sr::ir::Opcode;
using sr::ir::Type;
using sr::ir::TypeId;
using sr::ir::Value;

namespace {

// Extract bits [high:low] (inclusive) from a 32-bit instruction word.
u32 ExtractBits(u32 word, int high, int low) {
    u32 mask = (high == 31) ? 0xFFFFFFFFu
                            : ((1u << (high - low + 1)) - 1u);
    return (word >> low) & mask;
}

// Sign-extend a value of |bits| width to 64 bits.
u64 SignExtend(u64 value, int bits) {
    u64 m = 1ull << (bits - 1);
    return (value ^ m) - m;
}

// RC-FP-001: expand the 8-bit FMOV-immediate field to an IEEE-754 f32 bit
// pattern (ARM ARM VFPExpandImm, esize=32). Layout of imm8:
//   sign = imm<7>, exp code = imm<6:4>, fraction = imm<3:0>
// The 3-bit exponent code maps to the 8-bit biased exponent:
//   exp<2>=0 -> 128 + exp<1:0>   (values 2.0 .. 16.0)
//   exp<2>=1 -> 124 + exp<1:0>   (values 0.125 .. 1.0)
// The 4-bit fraction occupies f32 bits 22:19 (19 zero bits follow).
u32 ExpandFPImm(u32 imm8) {
    u32 sign   = (imm8 >> 7) & 1u;
    u32 exp    = (imm8 >> 4) & 7u;
    u32 frac   = imm8 & 0xFu;
    u32 biased = ((exp & 4u) == 0u) ? (128u + (exp & 3u))
                                   : (124u + (exp & 3u));
    return (sign << 31) | (biased << 23) | (frac << 19);
}

// ---- Register / immediate operand helpers (Phase 1: registers modeled as
//      constants holding the register index). ----
//
// RC-PIPE-006: register constants (x0..x30) and common small immediates are
// cached per-translation to avoid repeated heap allocations. Registers are
// referenced very frequently (every arithmetic/memory opcode), so caching
// them removes one allocation per operand.

struct ConstantCache {
    IRBuilder* builder = nullptr;
    Constant* regs[32] = {};       // lazily populated, index = register number
    Constant* fregs[32] = {};      // RC-FP-001: FP register s0..s31
    Constant* dregs[32] = {};      // RC-FP-003: FP register d0..d31
    Constant* hregs[32] = {};      // 16-bit scalar H0..H31 view
    Constant* vregs[32] = {};      // SIMD stage 2: Vd vector (F32x4)
    Constant* small_imm[16] = {};  // cache immediates 0..15
    Constant* sp_const = nullptr;
    Constant* zr_const = nullptr;
    Constant* scratch_const = nullptr;

    // Register 31 as stack pointer, zero register, and codegen scratch slot.
    Constant* Sp() {
        if (!sp_const) sp_const = builder->CreateConstant(31, Type::Ptr());
        return sp_const;
    }
    Constant* Zr() {
        if (!zr_const) zr_const = builder->CreateConstant(32, Type::U64());
        return zr_const;
    }
    Constant* Scratch() {
        if (!scratch_const) scratch_const = builder->CreateConstant(32, Type::Ptr());
        return scratch_const;
    }

    Constant* Reg(u32 reg) {
        if (reg < 32 && regs[reg]) return regs[reg];
        Constant* c = builder->CreateConstant(static_cast<u64>(reg), Type::U64());
        if (reg < 32) regs[reg] = c;
        return c;
    }

    // FP register operand: a constant holding the register index, typed F32
    // so codegen renders sr_v_get_s(&ctx->v[n]).
    Constant* FReg(u32 reg) {
        if (reg < 32 && fregs[reg]) return fregs[reg];
        Constant* c = builder->CreateConstant(static_cast<u64>(reg), Type::F32());
        if (reg < 32) fregs[reg] = c;
        return c;
    }

    // RC-FP-003: double-precision register operand, typed F64 so codegen
    // renders sr_v_get_d(&ctx->v[n]).
    Constant* DReg(u32 reg) {
        if (reg < 32 && dregs[reg]) return dregs[reg];
        Constant* c = builder->CreateConstant(static_cast<u64>(reg), Type::F64());
        if (reg < 32) dregs[reg] = c;
        return c;
    }

    // 16-bit scalar FP/vector register operand: typed H16 so codegen renders
    // the LDR/STR H halfword access form.
    Constant* HReg(u32 reg) {
        if (reg < 32 && hregs[reg]) return hregs[reg];
        Constant* c = builder->CreateConstant(static_cast<u64>(reg), Type::H16());
        if (reg < 32) hregs[reg] = c;
        return c;
    }

    // SIMD stage 2: vector register operand, typed V128 (F32x4) so codegen
    // renders &ctx->v[n]. Stage 2 only needs one lane kind.
    Constant* VReg(u32 reg, LaneKind lane) {
        if (reg < 32 && vregs[reg]) return vregs[reg];
        Constant* c = builder->CreateConstant(static_cast<u64>(reg),
                                              Type::V128(lane));
        if (reg < 32) vregs[reg] = c;
        return c;
    }

    Constant* Imm(u64 value) {
        if (value < 16) {
            if (small_imm[value]) return small_imm[value];
            Constant* c = builder->CreateConstant(value, Type::U32());
            small_imm[value] = c;
            return c;
        }
        return builder->CreateConstant(value, Type::U32());
    }
};

// ---- Per-instruction decode handlers ----
// Each handler extracts its fields from |word|, builds IR via |builder| and
// appends one or more instructions to |bb|. Returns true on success. Most
// simple opcodes emit a single IR instruction; compound opcodes (LDP/STP,
// MADD/MSUB, MOVK, register-offset LDR/STR, shifted ADD) emit several.

bool DecodeAddImm(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 sh = ExtractBits(word, 23, 23);
    u32 imm12 = ExtractBits(word, 22, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u64 imm = static_cast<u64>(imm12) << (sh * 12);
    // Evaluate operands explicitly so constant ids do not depend on the
    // compiler's function-argument evaluation order.
    Constant* imm_c = cache.Imm(imm);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateAdd(rn_c, imm_c));
    return true;
}

bool DecodeSubImm(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 sh = ExtractBits(word, 23, 23);
    u32 imm12 = ExtractBits(word, 22, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u64 imm = static_cast<u64>(imm12) << (sh * 12);
    Constant* imm_c = cache.Imm(imm);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateSub(rn_c, imm_c));
    return true;
}

bool DecodeMovz(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // RC-FIX-002: MOV Z Xd, #imm -> Mov to the ACTUAL Rd. The old
    // Add(zero, imm) shortcut implicitly targeted x0 (Add's dst was derived
    // from the first operand constant), so any `mov xN` with N != 0 was
    // mis-decoded.
    u32 hw = ExtractBits(word, 22, 21);
    u32 imm16 = ExtractBits(word, 20, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u64 imm = static_cast<u64>(imm16) << (hw * 16);
    Constant* imm_c = cache.Imm(imm);
    Constant* rd_c = cache.Reg(rd);
    bb->Append(cache.builder->CreateMov(rd_c, imm_c));
    return true;
}

bool DecodeMovn(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // MOVN Xd, #imm -> Not(imm << (hw*16)).
    u32 hw = ExtractBits(word, 22, 21);
    u32 imm16 = ExtractBits(word, 20, 5);
    u64 imm = static_cast<u64>(imm16) << (hw * 16);
    bb->Append(cache.builder->CreateNot(cache.Imm(imm)));
    return true;
}

bool DecodeAddReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // ADD (shifted register). When shift amount is zero, emit a plain Add to
    // preserve the canonical single-instruction form; otherwise emit the
    // shift followed by an Add. ROR is unsupported in Phase 1.
    u32 shift = ExtractBits(word, 23, 22);
    u32 rm = ExtractBits(word, 20, 16);
    u32 imm6 = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    if (shift == 3u) return false; // ROR unsupported
    if (imm6 == 0u) {
        Constant* rm_c = cache.Reg(rm);
        Constant* rn_c = cache.Reg(rn);
        bb->Append(cache.builder->CreateAdd(rn_c, rm_c));
        return true;
    }
    Constant* imm_c = cache.Imm(imm6);
    Constant* rm_c = cache.Reg(rm);
    Instruction* shifted = nullptr;
    switch (shift) {
        case 0u: shifted = cache.builder->CreateShl(rm_c, imm_c); break;
        case 1u: shifted = cache.builder->CreateShr(rm_c, imm_c); break;
        case 2u: shifted = cache.builder->CreateSar(rm_c, imm_c); break;
        default: return false;
    }
    bb->Append(shifted);
    bb->Append(cache.builder->CreateAdd(cache.Reg(rn), shifted));
    return true;
}

bool DecodeSubReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateSub(rn_c, rm_c));
    return true;
}

bool DecodeAnd(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateAnd(rn_c, rm_c));
    return true;
}

bool DecodeOrr(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateOr(rn_c, rm_c));
    return true;
}

bool DecodeEor(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateXor(rn_c, rm_c));
    return true;
}

// Distinguish LSL (UBFM immr=0) from LSR (UBFM imms=esize-1).
bool DecodeUbfm(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 n = ExtractBits(word, 22, 22);
    u32 immr = ExtractBits(word, 21, 16);
    u32 imms = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 esize = n ? 64 : 32;
    if (immr == 0) {
        // LSL: shift = esize - 1 - imms.
        u32 shift = (esize - 1) - imms;
        Constant* shift_c = cache.Imm(shift);
        Constant* rn_c = cache.Reg(rn);
        bb->Append(cache.builder->CreateShl(rn_c, shift_c));
    } else {
        // LSR: shift = immr.
        Constant* shift_c = cache.Imm(immr);
        Constant* rn_c = cache.Reg(rn);
        bb->Append(cache.builder->CreateShr(rn_c, shift_c));
    }
    return true;
}

bool DecodeSbfm(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // ASR (alias of SBFM with imms = esize-1): shift = immr.
    u32 immr = ExtractBits(word, 21, 16);
    u32 rn = ExtractBits(word, 9, 5);
    Constant* shift_c = cache.Imm(immr);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateSar(rn_c, shift_c));
    return true;
}

bool DecodeLdr(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 size = ExtractBits(word, 31, 30);
    u32 rn = ExtractBits(word, 9, 5);
    Type ty = (size == 0b11) ? Type::U64()
             : (size == 0b10) ? Type::U32()
             : (size == 0b01) ? Type::U16()
                              : Type::U8();
    // Address placeholder: Rn register (offset 0 for the canonical sample).
    bb->Append(cache.builder->CreateLoad(cache.Reg(rn), ty));
    return true;
}

bool DecodeStr(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    Constant* rt_c = cache.Reg(rt);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateStore(rn_c, rt_c));
    return true;
}

bool DecodeB(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    // RC-FIX-002: B <label>: target = PC + sign_extend(imm26 << 2). Emits a
    // Branch carrying the target guest address; the post-decode pass resolves
    // it to a per-function IR instruction ordinal (same mechanism as
    // B.cond). Built via CreateInstruction because CreateBranch only accepts
    // a BasicBlock in the public header.
    u32 imm26 = ExtractBits(word, 25, 0);
    s64 offset = static_cast<s64>(SignExtend(static_cast<u64>(imm26) << 2, 28));
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Branch, Type::Void(),
        {cache.builder->CreateConstant(target, Type::U64())}));
    return true;
}

bool DecodeBl(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    // BL <label>: target = PC + sign_extend(imm26 << 2).
    u32 imm26 = ExtractBits(word, 25, 0);
    s64 offset = static_cast<s64>(SignExtend(static_cast<u64>(imm26) << 2, 28));
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    bb->Append(cache.builder->CreateCall(target));
    return true;
}

bool DecodeBCond(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    // B.cond <label>: target = PC + sign_extend(imm19 << 2). Emits operands
    // {U32 cond, U64 target guest address}; the post-decode pass in Translate
    // resolves the address to a per-function IR instruction ordinal.
    u32 cond = ExtractBits(word, 3, 0);
    u32 imm19 = ExtractBits(word, 23, 5);
    s64 offset = static_cast<s64>(SignExtend(static_cast<u64>(imm19) << 2, 21));
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::CondBranch, Type::Void(),
        {cache.Imm(cond),
         cache.builder->CreateConstant(target, Type::U64())}));
    return true;
}

bool DecodeCbz(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    // CBZ: CBZ <Rt>, <label>
    // Encoding: 0b001101 (bits 31-26 = 0x34), rt[4:0], imm19[23:5]
    // Target = PC + sign_extend(imm19 << 2)
    u32 rt = ExtractBits(word, 4, 0);
    u32 imm19 = ExtractBits(word, 23, 5);
    s64 offset = static_cast<s64>(SignExtend(static_cast<u64>(imm19) << 2, 21));
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    // Condition code 0 = CBZ (branches when Rt is zero); third operand is Rt.
    bb->Append(cache.builder->CreateInstruction(
        Opcode::CondBranch, Type::Void(),
        {cache.Imm(0u),
         cache.builder->CreateConstant(target, Type::U64()),
         cache.Reg(rt)}));
    return true;
}

bool DecodeCbnz(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    // CBNZ: CBNZ <Rt>, <label>
    // Encoding: 0b001101 (bits 31-26 = 0x35), rt[4:0], imm19[23:5]
    // Target = PC + sign_extend(imm19 << 2)
    u32 rt = ExtractBits(word, 4, 0);
    u32 imm19 = ExtractBits(word, 23, 5);
    s64 offset = static_cast<s64>(SignExtend(static_cast<u64>(imm19) << 2, 21));
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    // Condition code 1 = CBNZ (branches when Rt is non-zero); third operand is Rt.
    bb->Append(cache.builder->CreateInstruction(
        Opcode::CondBranch, Type::Void(),
        {cache.Imm(1u),
         cache.builder->CreateConstant(target, Type::U64()),
         cache.Reg(rt)}));
    return true;
}

bool DecodeRet(u32 /*word*/, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    bb->Append(cache.builder->CreateReturn());
    return true;
}

bool DecodeCmpImm(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // SUBS immediate. The CMP alias (Rd=31) is decoded to Compare, which writes
    // the integer NZCV flags; a real SUBS <Rd> keeps the previous Sub lowering
    // (result written, flags not produced) to preserve existing behavior.
    u32 sf = ExtractBits(word, 31, 31);
    u32 sh = ExtractBits(word, 23, 23);
    u32 imm12 = ExtractBits(word, 22, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u64 imm = static_cast<u64>(imm12) << (sh * 12);
    if (rd == 31u) {
        // CMP <Rn>, #imm -> Compare; instruction type carries the width.
        Type wty = sf ? Type::U64() : Type::U32();
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Compare, wty,
            {cache.Reg(rn), cache.Imm(imm)}));
        return true;
    }
    bb->Append(cache.builder->CreateSub(cache.Reg(rn), cache.Imm(imm)));
    return true;
}

bool DecodeCmpReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // SUBS (shifted register) with imm6=0, i.e. plain register form. The
    // table mask includes bits 4:0 = 11111, so only the CMP alias (Rd=31)
    // reaches this handler; real SUBS <Rd> is handled by DecodeSubReg.
    // NOTE: a shifted CMP (imm6 != 0, e.g. `cmp x0,x1,lsl #3`) does not match
    // this table entry and falls back to the flag-less Sub path; applying the
    // shift before the compare is left as a follow-up.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    // Rd=31 is guaranteed by the table mask (0x...001F), so this entry only
    // ever matches the CMP alias; real SUBS falls through to DecodeSubReg.
    Type wty = sf ? Type::U64() : Type::U32();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Compare, wty,
        {cache.Reg(rn), cache.Reg(rm)}));
    return true;
}

bool DecodeSubsReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // SUBS (shifted register) that is NOT the CMP alias (Rd != 31 is implied
    // by the table value). Keeps the previous Sub lowering: the result is
    // written but NZCV flags are not produced (generic SUB-entry never
    // matched the 0xEB/0x6B opc, so SUBS was previously unimplemented).
    // imm6 must be 0 (table mask); shifted SUBS is the same known gap as
    // shifted SUB/CMP.
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    bb->Append(cache.builder->CreateSub(cache.Reg(rn), cache.Reg(rm)));
    return true;
}

bool DecodeNop(u32 /*word*/, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    bb->Append(cache.builder->CreateInstruction(Opcode::Nop, Type::Void(), {}));
    return true;
}

bool DecodeSvc(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // SVC #imm16: encoding 1101 0100 000 imm16 00001.
    // The immediate is the SVC number dispatched by HandleSvc at runtime.
    u32 imm16 = ExtractBits(word, 20, 5);
    bb->Append(cache.builder->CreateSvc(imm16));
    return true;
}

// ---- RC-PIPE-005: extended instruction coverage ----

bool DecodeAdrp(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    // ADRP Xd, label: Rd = (PC & ~0xFFF) + (sign_ext(imm) << 12).
    u32 immlo = ExtractBits(word, 30, 29);
    u32 immhi = ExtractBits(word, 23, 5);
    u64 imm = SignExtend((static_cast<u64>(immhi) << 2) | immlo, 21);
    u64 page = guest_addr & ~0xFFFULL;
    u64 offset = imm << 12;
    Constant* offset_c = cache.builder->CreateConstant(offset, Type::U64());
    Constant* page_c = cache.builder->CreateConstant(page, Type::U64());
    bb->Append(cache.builder->CreateAdd(page_c, offset_c));
    return true;
}

bool DecodeLdp(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // LDP Xt, Xt2, [Xn, #imm]: load two 64-bit registers from base+offset.
    u32 imm7 = ExtractBits(word, 21, 15);
    u32 rn = ExtractBits(word, 9, 5);
    s64 offset = static_cast<s64>(SignExtend(imm7, 7)) * 8;
    Value* base = cache.Reg(rn);
    Instruction* addr1 = cache.builder->CreateAdd(base,
        cache.builder->CreateConstant(static_cast<u64>(offset), Type::U64()));
    bb->Append(addr1);
    bb->Append(cache.builder->CreateLoad(addr1, Type::U64()));
    Instruction* addr2 = cache.builder->CreateAdd(base,
        cache.builder->CreateConstant(static_cast<u64>(offset) + 8u, Type::U64()));
    bb->Append(addr2);
    bb->Append(cache.builder->CreateLoad(addr2, Type::U64()));
    return true;
}

bool DecodeStp(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // STP Xt, Xt2, [Xn, #imm]: store two 64-bit registers to base+offset.
    u32 imm7 = ExtractBits(word, 21, 15);
    u32 rt2 = ExtractBits(word, 14, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    s64 offset = static_cast<s64>(SignExtend(imm7, 7)) * 8;
    Value* base = cache.Reg(rn);
    Instruction* addr1 = cache.builder->CreateAdd(base,
        cache.builder->CreateConstant(static_cast<u64>(offset), Type::U64()));
    bb->Append(addr1);
    bb->Append(cache.builder->CreateStore(addr1, cache.Reg(rt)));
    Instruction* addr2 = cache.builder->CreateAdd(base,
        cache.builder->CreateConstant(static_cast<u64>(offset) + 8u, Type::U64()));
    bb->Append(addr2);
    bb->Append(cache.builder->CreateStore(addr2, cache.Reg(rt2)));
    return true;
}

bool DecodeMadd(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // MADD Xd, Xn, Xm, Xa: Rd = Rn * Rm + Ra.
    u32 rm = ExtractBits(word, 20, 16);
    u32 ra = ExtractBits(word, 14, 10);
    u32 rn = ExtractBits(word, 9, 5);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    Instruction* mul = cache.builder->CreateMul(rn_c, rm_c);
    bb->Append(mul);
    bb->Append(cache.builder->CreateAdd(mul, cache.Reg(ra)));
    return true;
}

bool DecodeMsub(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // MSUB Xd, Xn, Xm, Xa: Rd = Rn * Rm - Ra.
    u32 rm = ExtractBits(word, 20, 16);
    u32 ra = ExtractBits(word, 14, 10);
    u32 rn = ExtractBits(word, 9, 5);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    Instruction* mul = cache.builder->CreateMul(rn_c, rm_c);
    bb->Append(mul);
    bb->Append(cache.builder->CreateSub(mul, cache.Reg(ra)));
    return true;
}

bool DecodeLdrReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // LDR Xt, [Xn, Xm]: load from base + index register.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    Instruction* addr = cache.builder->CreateAdd(rn_c, rm_c);
    bb->Append(addr);
    bb->Append(cache.builder->CreateLoad(addr, Type::U64()));
    return true;
}

bool DecodeStrReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // STR Xt, [Xn, Xm]: store to base + index register.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    Constant* rm_c = cache.Reg(rm);
    Constant* rn_c = cache.Reg(rn);
    Instruction* addr = cache.builder->CreateAdd(rn_c, rm_c);
    bb->Append(addr);
    bb->Append(cache.builder->CreateStore(addr, cache.Reg(rt)));
    return true;
}

bool DecodeMovk(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // MOVK Xd, #imm, LSL #shift: Rd = (Rd & ~mask) | (imm << shift).
    u32 hw = ExtractBits(word, 22, 21);
    u32 imm16 = ExtractBits(word, 20, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u64 shift = static_cast<u64>(hw) * 16;
    u64 mask = ~(0xFFFFULL << shift);
    u64 value = static_cast<u64>(imm16) << shift;
    Constant* mask_c = cache.builder->CreateConstant(mask, Type::U64());
    Constant* rd_c = cache.Reg(rd);
    Instruction* masked = cache.builder->CreateAnd(rd_c, mask_c);
    bb->Append(masked);
    bb->Append(cache.builder->CreateOr(masked,
        cache.builder->CreateConstant(value, Type::U64())));
    return true;
}

// ---- RC-FP-001: scalar single-precision FP instructions ----

bool DecodeFmovImm(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FMOV Sd, #imm: expand imm8 to f32, emit Mov(FReg(rd), F32 constant).
    u32 imm8 = ExtractBits(word, 20, 13);
    u32 rd = ExtractBits(word, 4, 0);
    u32 bits = ExpandFPImm(imm8);
    Value* src = cache.builder->CreateConstant(static_cast<u64>(bits), Type::F32());
    bb->Append(cache.builder->CreateMov(cache.FReg(rd), src));
    return true;
}

bool DecodeFmovReg(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FMOV Sd, Sn -> Mov(FReg(rd), FReg(rn)).
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Constant* rn_c = cache.FReg(rn);
    Constant* rd_c = cache.FReg(rd);
    bb->Append(cache.builder->CreateMov(rd_c, rn_c));
    return true;
}

bool DecodeFmovToGpr(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                     BasicBlock* bb) {
    // FMOV Wd, Sn (0x1E260000) / FMOV Xd, Dn (0x9E660000): bitwise move
    // from an FP register to a GPR (zero-extending into Xd).
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    if (rd == 31u) return true;  // WZR/XZR destination: no observable effect
    Value* src = sf ? static_cast<Value*>(cache.DReg(rn))
                    : static_cast<Value*>(cache.FReg(rn));
    bb->Append(cache.builder->CreateMov(cache.Reg(rd), src));
    return true;
}

bool DecodeFmovFromGpr(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                       BasicBlock* bb) {
    // FMOV Sd, Wn (0x1E270000) / FMOV Dd, Xn (0x9E670000): bitwise move from
    // a GPR into an FP register (zeroing the unused upper bits).
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Value* dst = sf ? static_cast<Value*>(cache.DReg(rd))
                    : static_cast<Value*>(cache.FReg(rd));
    Value* src = rn == 31u
        ? static_cast<Value*>(cache.builder->CreateConstant(0u, Type::U32()))
        : static_cast<Value*>(cache.Reg(rn));
    bb->Append(cache.builder->CreateMov(dst, src));
    return true;
}

bool DecodeFaddS(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FADD Sd, Sn, Sm -> Add F32 with explicit {dst, src1, src2} operands.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Add, Type::F32(),
        {cache.FReg(rd), cache.FReg(rn), cache.FReg(rm)}));
    return true;
}

bool DecodeFsubS(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Sub, Type::F32(),
        {cache.FReg(rd), cache.FReg(rn), cache.FReg(rm)}));
    return true;
}

bool DecodeFmulS(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mul, Type::F32(),
        {cache.FReg(rd), cache.FReg(rn), cache.FReg(rm)}));
    return true;
}

bool DecodeLdrS(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // LDR St, [Xn, #imm]: canonical single-instruction form (offset 0) mirrors
    // the integer DecodeLdr modeling; access size is 4 bytes.
    u32 rn = ExtractBits(word, 9, 5);
    bb->Append(cache.builder->CreateLoad(cache.Reg(rn), Type::F32()));
    return true;
}

bool DecodeStrS(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // STR St, [Xn, #imm]: Store(Xn base, FReg(rt) value).
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    Constant* rt_c = cache.FReg(rt);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateStore(rn_c, rt_c));
    return true;
}

// ---- RC-FP-003: scalar double-precision FP instructions ----
// Encoding differs from the S forms in ftype (bits 23:22 = 01 for these
// groups): S base 0x1E2x -> D base 0x1E6x. Verified against ARM ARM.

bool DecodeFmovRegD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FMOV Dd, Dn -> Mov(DReg(rd), DReg(rn)).
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateMov(cache.DReg(rd), cache.DReg(rn)));
    return true;
}

bool DecodeFaddD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FADD Dd, Dn, Dm -> Add F64 with explicit {dst, src1, src2} operands.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Add, Type::F64(),
        {cache.DReg(rd), cache.DReg(rn), cache.DReg(rm)}));
    return true;
}

bool DecodeFsubD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Sub, Type::F64(),
        {cache.DReg(rd), cache.DReg(rn), cache.DReg(rm)}));
    return true;
}

bool DecodeFmulD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mul, Type::F64(),
        {cache.DReg(rd), cache.DReg(rn), cache.DReg(rm)}));
    return true;
}

bool DecodeFdivD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FDIV Dd, Dn, Dm -> Div F64 (RC-FP-003 new opcode).
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Div, Type::F64(),
        {cache.DReg(rd), cache.DReg(rn), cache.DReg(rm)}));
    return true;
}

bool DecodeFdivS(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FDIV Sd, Sn, Sm -> Div F32.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Div, Type::F32(),
        {cache.FReg(rd), cache.FReg(rn), cache.FReg(rm)}));
    return true;
}

bool DecodeLdrD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // LDR Dt, [Xn, #imm]: canonical single-instruction form (offset 0);
    // access size is 8 bytes. imm12 (bits 21:10) scales by 8; ignored here,
    // mirroring the S/integer canonical Load modeling.
    u32 rn = ExtractBits(word, 9, 5);
    bb->Append(cache.builder->CreateLoad(cache.Reg(rn), Type::F64()));
    return true;
}

bool DecodeStrD(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // STR Dt, [Xn, #imm]: Store(Xn base, DReg(rt) value).
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    Constant* rt_c = cache.DReg(rt);
    Constant* rn_c = cache.Reg(rn);
    bb->Append(cache.builder->CreateStore(rn_c, rt_c));
    return true;
}

// ---- RC-FP-002: FP compare and conversions ----

bool DecodeFCmp(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FCMP Sn/Dn, Sm/Dm -> Compare {lhs, rhs}; writes NZCV. Rm=31 is the
    // FCMP <Rn>,#0.0 form: emit a U32 zero marker that codegen renders as a
    // literal ((float/double)0) (a F32-typed 0 constant would alias FReg s0).
    // Bit 22 (ftype low bit) selects double for this encoding group.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* rhs = (rm == 31u)
        ? cache.builder->CreateConstant(0u, Type::U32())
        : (isd ? static_cast<Value*>(cache.DReg(rm))
               : static_cast<Value*>(cache.FReg(rm)));
    Value* lhs = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Compare, Type::Void(), {lhs, rhs}));
    return true;
}

bool DecodeFcvtzs(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FCVTZS Wd/Xd, Sn/Dn: Convert F32/F64 -> S32/S64; sf (bit31) is the
    // destination width, bit16 (the "type" low bit in this conversion group)
    // selects a double source. Rounding toward zero comes from the C integer
    // cast in codegen.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Type dst = sf ? Type::S64() : Type::S32();
    // Evaluate the destination register constant first (braced-init-list
    // order is left-to-right) so its id precedes the source: the existing
    // S golden depends on [Reg(rd)=id1, FReg(rn)=id2].
    Constant* dst_c = cache.Reg(rd);
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, dst, {dst_c, src}));
    return true;
}

bool DecodeFcvtzu(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // FCVTZU Wd/Xd, Sn/Dn: Convert F32/F64 -> U32/U64; sf (bit31) is the
    // destination width, bit16 selects a double source.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Type dst = sf ? Type::U64() : Type::U32();
    Constant* dst_c = cache.Reg(rd);
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, dst, {dst_c, src}));
    return true;
}

bool DecodeFcvtFixed(u32 word, bool is_unsigned, ConstantCache& cache,
                     BasicBlock* bb) {
    // FCVTZS/FCVTZU Wd/Xd, Sn/Dn, #fbits: scalar fixed-point conversion.
    // Result = saturating_trunc(value * 2^fbits). immh:immb (bits 15:10)
    // encodes 64 - fbits (fbits = 1..64). Bit22 selects a double source.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    const u32 fbits = 64u - ExtractBits(word, 15, 10);
    Type dst = sf ? (is_unsigned ? Type::U64() : Type::S64())
                  : (is_unsigned ? Type::U32() : Type::S32());
    Constant* dst_c = cache.Reg(rd);
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    Value* fb = cache.builder->CreateConstant(fbits, Type::U32());
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, dst, {dst_c, src, fb}));
    return true;
}

bool DecodeFcvtzsFixed(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                       BasicBlock* bb) {
    return DecodeFcvtFixed(word, false, cache, bb);
}

bool DecodeFcvtzuFixed(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                       BasicBlock* bb) {
    return DecodeFcvtFixed(word, true, cache, bb);
}

bool DecodeScvtfFixed(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                      BasicBlock* bb) {
    // SCVTF Sd/Dd, Wn/Xn, #fbits: signed fixed-point to float, value * 2^-fbits.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    const u32 fbits = 64u - ExtractBits(word, 15, 10);
    Value* src = cache.builder->CreateConstant(
        static_cast<u64>(rn), sf ? Type::S64() : Type::S32());
    Value* dst_reg = isd ? static_cast<Value*>(cache.DReg(rd))
                         : static_cast<Value*>(cache.FReg(rd));
    Value* fb = cache.builder->CreateConstant(fbits, Type::U32());
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, isd ? Type::F64() : Type::F32(),
        {dst_reg, src, fb}));
    return true;
}

bool DecodeUcvtfFixed(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                      BasicBlock* bb) {
    // UCVTF Sd/Dd, Wn/Xn, #fbits: unsigned fixed-point to float.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    const u32 fbits = 64u - ExtractBits(word, 15, 10);
    Value* src = cache.builder->CreateConstant(
        static_cast<u64>(rn), sf ? Type::U64() : Type::U32());
    Value* dst_reg = isd ? static_cast<Value*>(cache.DReg(rd))
                         : static_cast<Value*>(cache.FReg(rd));
    Value* fb = cache.builder->CreateConstant(fbits, Type::U32());
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, isd ? Type::F64() : Type::F32(),
        {dst_reg, src, fb}));
    return true;
}

bool DecodeScvtf(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // SCVTF Sd/Dd, Wn/Xn: Convert S32/S64 -> F32/F64; sf (bit31) is the
    // source width, bit16 selects a double destination. The source register
    // index is emitted as an S32/S64-typed constant so the codegen can apply
    // the matching signed cast (ordinary Reg() is U64).
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* src = cache.builder->CreateConstant(
        static_cast<u64>(rn), sf ? Type::S64() : Type::S32());
    Value* dst_reg = isd ? static_cast<Value*>(cache.DReg(rd))
                         : static_cast<Value*>(cache.FReg(rd));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, isd ? Type::F64() : Type::F32(),
        {dst_reg, src}));
    return true;
}

bool DecodeUcvtf(u32 word, u64 /*guest_addr*/, ConstantCache& cache, BasicBlock* bb) {
    // UCVTF Sd/Dd, Wn/Xn: Convert U32/U64 -> F32/F64; sf (bit31) is the
    // source width, bit16 selects a double destination.
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* src = cache.builder->CreateConstant(
        static_cast<u64>(rn), sf ? Type::U64() : Type::U32());
    Value* dst_reg = isd ? static_cast<Value*>(cache.DReg(rd))
                         : static_cast<Value*>(cache.FReg(rd));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, isd ? Type::F64() : Type::F32(),
        {dst_reg, src}));
    return true;
}

bool DecodeUcvtfScalar(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                       BasicBlock* bb) {
    // UCVTF Sd, Sn (SIMD scalar, integer): convert the unsigned 32-bit
    // integer in the low bits of Vn to a single-precision float in Vd.
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::UcvtfScalar, Type::F32(),
        {cache.FReg(rd), cache.FReg(rn)}));
    return true;
}

// ---- RC-FP-004: FNEG / FABS (1-source FP, S and D) ----
// Same encoding family as FMOV register (fixed 0x1E204000): the 6-bit opcode
// in bits20:15 is 000001 for FABS (bit15), 000010 for FNEG (bit16); the type
// low bit (bit22) selects double. Verified against QEMU a64.decode and VIXL
// FPDataProcessing1Source constants (fabs s=0x1E20C000, fneg s=0x1E214000).

bool DecodeFNeg(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    Value* dst = isd ? static_cast<Value*>(cache.DReg(rd))
                     : static_cast<Value*>(cache.FReg(rd));
    bb->Append(cache.builder->CreateNeg(dst, src));
    return true;
}

bool DecodeFAbs(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    Value* dst = isd ? static_cast<Value*>(cache.DReg(rd))
                     : static_cast<Value*>(cache.FReg(rd));
    bb->Append(cache.builder->CreateAbs(dst, src));
    return true;
}

// RC-FP-004: FCSEL Sd/Dd, Sn/Dn, Sm/Dm, <cond>. Fixed bits give mask
// 0xFFE00C00 (S value 0x1E200C00, D value 0x1E600C00); cond in bits15:12.
bool DecodeFCsel(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                 BasicBlock* bb) {
    u32 rm = ExtractBits(word, 20, 16);
    u32 cond = ExtractBits(word, 15, 12);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* rn_v = isd ? static_cast<Value*>(cache.DReg(rn))
                      : static_cast<Value*>(cache.FReg(rn));
    Value* rm_v = isd ? static_cast<Value*>(cache.DReg(rm))
                      : static_cast<Value*>(cache.FReg(rm));
    Value* dst = isd ? static_cast<Value*>(cache.DReg(rd))
                     : static_cast<Value*>(cache.FReg(rd));
    bb->Append(cache.builder->CreateSelect(
        dst, cache.Imm(cond), rn_v, rm_v));
    return true;
}

// RC-FP-004: FCVT scalar between single and double precision. In the
// 1-source opcode space these are opcode 000101 (type=00: S source -> D
// destination) and 000100 (type=01: D source -> S destination). The IR keeps
// the existing Convert form {dst register constant, src} with the
// instruction type set to the destination precision.
bool DecodeFcvtSToD(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                    BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, Type::F64(),
        {cache.DReg(rd), cache.FReg(rn)}));
    return true;
}

bool DecodeFcvtDToS(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                    BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Convert, Type::F32(),
        {cache.FReg(rd), cache.DReg(rn)}));
    return true;
}

// ---- RC-FP-005: FSQRT and the FRINT round-to-integer family (1-source) ----
// In the same 1-source FP space (fixed 0x1E204000 S base) the 6-bit opcodes
// are: FSQRT 000011, FRINTN 001000, FRINTP 001001, FRINTM 001010,
// FRINTZ 001011, FRINTA 001100; bit22 selects double (S=00, D=01).
// Verified four-way: ARM ARM ISA XML, QEMU 9.0 disas_fp_1src, LLVM 18
// BaseSingleOperandFPData defms, VIXL FPDataProcessing1Source constants.
bool DecodeFSqrt(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                 BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    Value* dst = isd ? static_cast<Value*>(cache.DReg(rd))
                     : static_cast<Value*>(cache.FReg(rd));
    bb->Append(cache.builder->CreateSqrt(dst, src));
    return true;
}

// Shared decoder for the five FRINT variants; the target IR opcode is a
// template parameter so the table can register one instantiation each.
template <Opcode Op>
bool DecodeFrint(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                 BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    const bool isd = ExtractBits(word, 22, 22) != 0u;
    Value* src = isd ? static_cast<Value*>(cache.DReg(rn))
                     : static_cast<Value*>(cache.FReg(rn));
    Value* dst = isd ? static_cast<Value*>(cache.DReg(rd))
                     : static_cast<Value*>(cache.FReg(rd));
    Instruction* instr = nullptr;
    if constexpr (Op == Opcode::FrintN) {
        instr = cache.builder->CreateFrintN(dst, src);
    } else if constexpr (Op == Opcode::FrintP) {
        instr = cache.builder->CreateFrintP(dst, src);
    } else if constexpr (Op == Opcode::FrintM) {
        instr = cache.builder->CreateFrintM(dst, src);
    } else if constexpr (Op == Opcode::FrintZ) {
        instr = cache.builder->CreateFrintZ(dst, src);
    } else {
        instr = cache.builder->CreateFrintA(dst, src);
    }
    bb->Append(instr);
    return true;
}

// ---- SIMD stage 2: MOVI/FDUP/INS/UMOV + FADD Vd.4S ----

bool DecodeMovi4S(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // MOVI/FMOV Vd.4S, #fpimm: cmode (bits15:12) = 1111; the 8-bit FP
    // immediate is split across the encoding:
    //   imm8<7:5> = bits18:16, imm8<4:0> = bits9:5
    // (same layout Ryujinx OpCodeSimdImm decodes). All four lanes get the
    // same value, so the 128-bit constant is (bits|bits<<32) duplicated.
    u32 rd = ExtractBits(word, 4, 0);
    u32 imm8 = (ExtractBits(word, 18, 16) << 5) | ExtractBits(word, 9, 5);
    u32 bits = ExpandFPImm(imm8);
    u64 dup = static_cast<u64>(bits) |
              (static_cast<u64>(bits) << 32);
    // Evaluate dst first for deterministic operand ids (see DecodeFcvtzs).
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* src = cache.builder->CreateConstant(
        dup, dup, Type::V128(LaneKind::F32x4));
    bb->Append(cache.builder->CreateMov(dst_c, src));
    return true;
}

bool DecodeMoviImm(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                   BasicBlock* bb) {
    // MOVI (vector) modified immediate, cmode != 1111 (the FP immediate
    // form is handled by DecodeMovi4S above). Fields: Q bit30, op bit29,
    // cmode bits15:12, imm8 = abc:defgh (bits18:16 and 9:5).
    u32 rd = ExtractBits(word, 4, 0);
    u32 q = ExtractBits(word, 30, 30);
    u32 op = ExtractBits(word, 29, 29);
    u32 cmode = ExtractBits(word, 15, 12);
    u32 imm8 = (ExtractBits(word, 18, 16) << 5) | ExtractBits(word, 9, 5);
    u64 imm64 = 0;
    switch (cmode >> 1) {
        case 0: case 1: case 2: case 3: {
            // 32-bit element, LSL #(8 * (cmode >> 1)); 2x per 64-bit half.
            u32 imm32 = imm8 << (8u * (cmode >> 1));
            imm64 = static_cast<u64>(imm32) |
                    (static_cast<u64>(imm32) << 32);
            break;
        }
        case 4: case 5: {
            // 16-bit element, LSL #0 (cmode 100x) or #8 (cmode 101x).
            u32 imm16 = imm8 << (((cmode >> 1) & 1u) ? 8u : 0u);
            imm64 = static_cast<u64>(imm16) |
                    (static_cast<u64>(imm16) << 16) |
                    (static_cast<u64>(imm16) << 32) |
                    (static_cast<u64>(imm16) << 48);
            break;
        }
        case 6: {
            // 32-bit MSL: cmode 1100 -> MSL #8, 1101 -> MSL #16.
            u32 shift = (cmode & 1u) ? 16u : 8u;
            u32 imm32 = (imm8 << shift) | ((1u << shift) - 1u);
            imm64 = static_cast<u64>(imm32) |
                    (static_cast<u64>(imm32) << 32);
            break;
        }
        case 7: {
            if (cmode != 0xEu) return false; // cmode 1111 is FP immediate
            if (op == 0u) {
                // 8-bit element: replicate imm8 to all 8 bytes.
                u64 b = imm8;
                imm64 = b | (b << 8) | (b << 16) | (b << 24) |
                        (b << 32) | (b << 40) | (b << 48) | (b << 56);
            } else {
                // 64-bit: each bit of imm8 expands to a 0x00/0xFF byte
                // (e.g. imm8=0x0F -> 0x00000000FFFFFFFF).
                for (u32 i = 0; i < 8; ++i) {
                    if (imm8 & (1u << i))
                        imm64 |= 0xFFULL << (8u * i);
                }
            }
            break;
        }
    }
    u64 hi = q ? imm64 : 0;
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* src = cache.builder->CreateConstant(
        imm64, hi, Type::V128(LaneKind::F32x4));
    bb->Append(cache.builder->CreateMov(dst_c, src));
    return true;
}

bool DecodeFdup4S(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // FDUP Vd.4S, Sn: Sn index in bits7:5 (scalar view), Vd in bits4:0.
    u32 sn = ExtractBits(word, 7, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    bb->Append(cache.builder->CreateBroadcast(dst_c, cache.FReg(sn)));
    return true;
}

bool DecodeInsS(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                BasicBlock* bb) {
    // INS Vd.S[i], Vn.S[0] (scalar-source form, bits14:13 fixed 0):
    // destination lane i in bits20:19, Vn in bits9:5, Vd in bits4:0.
    u32 dst_lane = ExtractBits(word, 20, 19);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* lane_c = cache.Imm(dst_lane);
    bb->Append(cache.builder->CreateInsertLane(dst_c, lane_c, cache.FReg(rn)));
    return true;
}

bool DecodeUmovS(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                 BasicBlock* bb) {
    // UMOV Wd, Vn.S[i]: lane i in bits20:19, Vn in bits9:5, Wd in bits4:0.
    u32 lane = ExtractBits(word, 20, 19);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Constant* dst_c = cache.Reg(rd);
    Value* src_c = cache.VReg(rn, LaneKind::F32x4);
    Value* lane_c = cache.Imm(lane);
    bb->Append(cache.builder->CreateExtractLane(dst_c, src_c, lane_c));
    return true;
}

bool DecodeFadd4S(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // FADD Vd.4S, Vn.4S, Vm.4S: Rm bits20:16, Rn bits9:5, Rd bits4:0.
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* rn_v = cache.VReg(rn, LaneKind::F32x4);
    Value* rm_v = cache.VReg(rm, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Add, Type::V128(LaneKind::F32x4), {dst_c, rn_v, rm_v}));
    return true;
}

bool DecodeDupGpr(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // DUP Vd.<T>, Wn: Q bit30, imm5 bits20:16 selects element size
    // (00001=B, 00010=H, 00100=S, 01000=D), Rn bits9:5, Rd bits4:0.
    u32 rd = ExtractBits(word, 4, 0);
    u32 rn = ExtractBits(word, 9, 5);
    u32 q = ExtractBits(word, 30, 30);
    u32 imm5 = ExtractBits(word, 20, 16);
    u32 esize = 0;
    switch (imm5) {
        case 0x01u: esize = 8; break;
        case 0x02u: esize = 16; break;
        case 0x04u: esize = 32; break;
        case 0x08u: esize = 64; break;
        default: return false;
    }
    Value* src = rn == 31u
        ? static_cast<Value*>(cache.builder->CreateConstant(0u, Type::U32()))
        : static_cast<Value*>(cache.Reg(rn));
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::DupGpr, Type::V128(LaneKind::F32x4),
        {dst_c, src, cache.Imm(esize), cache.Imm(q)}));
    return true;
}

bool DecodeNegVec(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // NEG (vector) Vd.<T>, Vn.<T>: Q bit30, size bits23:22, Rn bits9:5,
    // Rd bits4:0.
    u32 rd = ExtractBits(word, 4, 0);
    u32 rn = ExtractBits(word, 9, 5);
    u32 q = ExtractBits(word, 30, 30);
    u32 size = ExtractBits(word, 23, 22);
    u32 esize = 8u << size;
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* src = cache.VReg(rn, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Neg, Type::V128(LaneKind::F32x4),
        {dst_c, src, cache.Imm(esize), cache.Imm(q)}));
    return true;
}

bool DecodeUshlVec(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                   BasicBlock* bb) {
    // USHL (vector) Vd.<T>, Vn.<T>, Vm.<T>: Q bit30, size bits23:22,
    // Rm bits20:16, Rn bits9:5, Rd bits4:0.
    u32 rd = ExtractBits(word, 4, 0);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    u32 q = ExtractBits(word, 30, 30);
    u32 size = ExtractBits(word, 23, 22);
    u32 esize = 8u << size;
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* vn = cache.VReg(rn, LaneKind::F32x4);
    Value* vm = cache.VReg(rm, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Ushl, Type::V128(LaneKind::F32x4),
        {dst_c, vn, vm, cache.Imm(esize), cache.Imm(q)}));
    return true;
}

bool DecodeAndVec(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // AND (vector) Vd, Vn, Vm: Q bit30, Rm bits20:16, Rn bits9:5, Rd bits4:0.
    u32 rd = ExtractBits(word, 4, 0);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    u32 q = ExtractBits(word, 30, 30);
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* vn = cache.VReg(rn, LaneKind::F32x4);
    Value* vm = cache.VReg(rm, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::And, Type::V128(LaneKind::F32x4),
        {dst_c, vn, vm, cache.Imm(q)}));
    return true;
}

bool DecodeOrrVec(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // ORR (vector) Vd, Vn, Vm: Q bit30, Rm bits20:16, Rn bits9:5, Rd bits4:0.
    u32 rd = ExtractBits(word, 4, 0);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    u32 q = ExtractBits(word, 30, 30);
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* vn = cache.VReg(rn, LaneKind::F32x4);
    Value* vm = cache.VReg(rm, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Or, Type::V128(LaneKind::F32x4),
        {dst_c, vn, vm, cache.Imm(q)}));
    return true;
}

bool DecodeEorVec(u32 word, u64 /*guest_addr*/, ConstantCache& cache,
                  BasicBlock* bb) {
    // EOR (vector) Vd, Vn, Vm: Q bit30, Rm bits20:16, Rn bits9:5, Rd bits4:0.
    u32 rd = ExtractBits(word, 4, 0);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rm = ExtractBits(word, 20, 16);
    u32 q = ExtractBits(word, 30, 30);
    Constant* dst_c = cache.VReg(rd, LaneKind::F32x4);
    Value* vn = cache.VReg(rn, LaneKind::F32x4);
    Value* vm = cache.VReg(rm, LaneKind::F32x4);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Xor, Type::V128(LaneKind::F32x4),
        {dst_c, vn, vm, cache.Imm(q)}));
    return true;
}

// ---- Expanded integer / memory handlers ----

Constant* LitConst(ConstantCache& cache, u64 value) {
    if (value <= 0xFFFFFFFFULL)
        return cache.builder->CreateConstant(value, Type::U32());
    return cache.builder->CreateConstant(value, Type::U64());
}
Constant* SConst(ConstantCache& cache, s64 value) {
    return cache.builder->CreateConstant(static_cast<u64>(value), Type::S64());
}
Constant* IReg(ConstantCache& cache, u32 reg, bool allow_sp) {
    if (reg < 31) return cache.Reg(reg);
    return allow_sp ? cache.Sp() : cache.Zr();
}

void EmitLoadExt(ConstantCache& cache, BasicBlock* bb, Value* dst,
                 Value* base, Value* e0, Value* e1, Value* e2,
                 u32 access_size, u32 sign, bool fp, bool is_f64,
                 bool d32) {
    if (!e0) e0 = LitConst(cache, 0);
    if (!e1) e1 = LitConst(cache, 0);
    if (!e2) e2 = LitConst(cache, 0);
    Type ty;
    if (fp) ty = is_f64 ? Type::F64() : Type::F32();
    else if (d32) ty = sign ? Type::S32() : Type::U32();
    else ty = sign ? Type::S64() : Type::U64();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Load, ty,
        {dst, base, e0, e1, e2, LitConst(cache, access_size),
         LitConst(cache, sign), LitConst(cache, d32 ? 1u : 0u)}));
}

void EmitStoreExt(ConstantCache& cache, BasicBlock* bb, Value* base,
                  Value* value, Value* e0, Value* e1, Value* e2, Type ty) {
    if (!e0) e0 = LitConst(cache, 0);
    if (!e1) e1 = LitConst(cache, 0);
    if (!e2) e2 = LitConst(cache, 0);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Store, ty, {base, value, e0, e1, e2}));
}

void EmitWriteback(ConstantCache& cache, BasicBlock* bb, Value* base,
                   s64 offset) {
    if (offset == 0) return;
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Add, Type::U64(), {base, base, SConst(cache, offset)}));
}

bool DecodeAddSubImmG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 op = ExtractBits(word, 30, 30);
    u32 S = ExtractBits(word, 29, 29);
    u32 sh = ExtractBits(word, 22, 22);
    u32 imm12 = ExtractBits(word, 21, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u64 imm = static_cast<u64>(imm12) << (sh ? 12 : 0);
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* immc = LitConst(cache, imm);
    Constant* lhs = IReg(cache, rn, true);
    Constant* dst = IReg(cache, rd, !S);
    if (S) {
        u32 kind = op ? 0u : 1u;
        if (rd == 31) {
            bb->Append(cache.builder->CreateInstruction(
                Opcode::Compare, wty,
                {lhs, immc, LitConst(cache, kind)}));
            return true;
        }
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Compare, wty, {lhs, immc, LitConst(cache, kind)}));
    }
    Opcode o = op ? Opcode::Sub : Opcode::Add;
    bb->Append(cache.builder->CreateInstruction(o, wty, {dst, lhs, immc}));
    return true;
}

bool DecodeAddSubRegG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 op = ExtractBits(word, 30, 30);
    u32 S = ExtractBits(word, 29, 29);
    u32 shift = ExtractBits(word, 23, 22);
    u32 rm = ExtractBits(word, 20, 16);
    u32 imm6 = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    if (shift == 3) return false;
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* lhs = IReg(cache, rn, false);
    Constant* rhs = IReg(cache, rm, false);
    Constant* dst = IReg(cache, rd, false);
    if (S) {
        u32 kind = op ? 0u : 1u;
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Compare, wty,
            {lhs, rhs, LitConst(cache, kind), LitConst(cache, shift),
             LitConst(cache, imm6)}));
        if (rd == 31) return true;
    }
    Opcode o = op ? Opcode::Sub : Opcode::Add;
    std::vector<Value*> ops = {dst, lhs, rhs};
    if (shift != 0 || imm6 != 0) {
        ops.push_back(LitConst(cache, shift));
        ops.push_back(LitConst(cache, imm6));
        ops.push_back(LitConst(cache, 0));
    }
    bb->Append(cache.builder->CreateInstruction(o, wty, ops));
    return true;
}

bool DecodeLogicalRegG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 opc = ExtractBits(word, 30, 29);
    u32 shift = ExtractBits(word, 23, 22);
    u32 N = ExtractBits(word, 21, 21);
    u32 rm = ExtractBits(word, 20, 16);
    u32 imm6 = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* lhs = IReg(cache, rn, false);
    Constant* rhs = IReg(cache, rm, false);
    Constant* dst = IReg(cache, rd, false);
    if (opc == 3) {
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Compare, wty,
            {lhs, rhs, LitConst(cache, 2), LitConst(cache, shift),
             LitConst(cache, imm6), LitConst(cache, N)}));
        if (rd == 31) return true;
    }
    Opcode o = (opc == 1) ? Opcode::Or : (opc == 2 ? Opcode::Xor : Opcode::And);
    std::vector<Value*> ops = {dst, lhs, rhs};
    if (shift != 0 || imm6 != 0 || N != 0) {
        ops.push_back(LitConst(cache, shift));
        ops.push_back(LitConst(cache, imm6));
        ops.push_back(LitConst(cache, N));
    }
    bb->Append(cache.builder->CreateInstruction(o, wty, ops));
    return true;
}

u64 DecodeLogicalMask(u32 N, u32 imms, u32 immr, u32 width, bool& ok) {
    ok = true;
    u32 combined = ((N & 1u) << 6) | ((~imms) & 0x3fu);
    int len = -1;
    for (int i = 6; i >= 0; --i) {
        if (combined & (1u << i)) { len = i; break; }
    }
    if (len < 1) { ok = false; return 0; }
    u32 esize = 1u << len;
    if (esize > width) { ok = false; return 0; }
    u32 levels = esize - 1;
    u32 S = imms & levels;
    u32 R = immr & levels;
    u64 welem = (S + 1 >= 64) ? ~0ULL : ((1ULL << (S + 1)) - 1ULL);
    u64 emask = (esize >= 64) ? ~0ULL : ((1ULL << esize) - 1ULL);
    u32 rot = R % esize;
    if (rot) welem = ((welem >> rot) | (welem << (esize - rot))) & emask;
    u64 result = 0;
    for (u32 sh = 0; sh < width; sh += esize) result |= welem << sh;
    if (width < 64) result &= (1ULL << width) - 1ULL;
    return result;
}

bool DecodeLogicalImmG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 opc = ExtractBits(word, 30, 29);
    u32 N = ExtractBits(word, 22, 22);
    u32 immr = ExtractBits(word, 21, 16);
    u32 imms = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bool ok = false;
    u32 width = sf ? 64u : 32u;
    u64 mask = DecodeLogicalMask(N, imms, immr, width, ok);
    if (!ok) return false;
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* lhs = IReg(cache, rn, false);
    Constant* immc = LitConst(cache, mask);
    Constant* dst = IReg(cache, rd, false);
    if (opc == 3) {
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Compare, wty,
            {lhs, immc, LitConst(cache, 2)}));
        if (rd == 31) return true;
    }
    Opcode o = (opc == 1) ? Opcode::Or : (opc == 2 ? Opcode::Xor : Opcode::And);
    bb->Append(cache.builder->CreateInstruction(o, wty, {dst, lhs, immc}));
    return true;
}

bool DecodeMoveWideG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 opc = ExtractBits(word, 30, 29);
    u32 hw = ExtractBits(word, 22, 21);
    u32 imm16 = ExtractBits(word, 20, 5);
    u32 rd = ExtractBits(word, 4, 0);
    if (opc == 1) return false;
    Type wty = sf ? Type::U64() : Type::U32();
    u64 widthmask = sf ? ~0ULL : 0xFFFFFFFFULL;
    u64 val = static_cast<u64>(imm16) << (hw * 16);
    Constant* dst = IReg(cache, rd, false);
    if (opc == 2) {
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Mov, wty, {dst, LitConst(cache, val)}));
    } else if (opc == 0) {
        u64 out = (~val) & widthmask;
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Mov, wty, {dst, LitConst(cache, out)}));
    } else {
        u64 mask = (~(0xFFFFULL << (hw * 16))) & widthmask;
        bb->Append(cache.builder->CreateInstruction(
            Opcode::And, wty, {dst, dst, LitConst(cache, mask)}));
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Or, wty, {dst, dst, LitConst(cache, val)}));
    }
    return true;
}

bool DecodeBitfieldG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 opc = ExtractBits(word, 30, 29);
    u32 immr = ExtractBits(word, 21, 16);
    u32 imms = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    if (opc == 3) return false;
    u32 width = sf ? 64u : 32u;
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* src = IReg(cache, rn, false);
    Constant* dst = IReg(cache, rd, false);
    auto emit1 = [&](Opcode op, Value* a, Value* b) {
        bb->Append(cache.builder->CreateInstruction(op, wty, {dst, a, b}));
    };
    if (opc == 2) {  // UBFM
        if (imms >= immr) {
            u32 shift = immr;
            u32 len = imms - immr + 1;
            if (len >= width) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Mov, wty, {dst, src}));
            } else {
                Value* cur = src;
                if (shift != 0) {
                    emit1(Opcode::Shr, src, LitConst(cache, shift));
                    cur = dst;
                }
                u64 mask = (1ULL << len) - 1ULL;
                emit1(Opcode::And, cur, LitConst(cache, mask));
            }
        } else {
            u32 shift = width - immr;
            if (imms + 1 == immr) {
                if (shift == 0) bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {dst, src}));
                else emit1(Opcode::Shl, src, LitConst(cache, shift));
            } else {
                u32 len = imms + 1;
                emit1(Opcode::Shl, src, LitConst(cache, shift));
                if (len < width) {
                    u64 mask = ((1ULL << len) - 1ULL) << shift;
                    emit1(Opcode::And, dst, LitConst(cache, mask));
                }
            }
        }
        return true;
    }
    if (opc == 0) {  // SBFM
        if (imms >= immr) {
            if (imms == width - 1) {
                if (immr == 0) bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {dst, src}));
                else emit1(Opcode::Sar, src, LitConst(cache, immr));
            } else {
                u32 lshift = width - 1 - imms;
                u32 rshift = lshift + immr;
                emit1(Opcode::Shl, src, LitConst(cache, lshift));
                emit1(Opcode::Sar, dst, LitConst(cache, rshift));
            }
        } else {
            u32 lsb = width - immr;
            u32 len = imms + 1;
            Constant* scratch = cache.Scratch();
            bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {scratch, src}));
            if (len < width) {
                u32 sh = width - len;
                bb->Append(cache.builder->CreateInstruction(Opcode::Shl, wty, {scratch, scratch, LitConst(cache, sh)}));
                bb->Append(cache.builder->CreateInstruction(Opcode::Sar, wty, {scratch, scratch, LitConst(cache, sh)}));
            }
            if (lsb == 0) bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {dst, scratch}));
            else bb->Append(cache.builder->CreateInstruction(Opcode::Shl, wty, {dst, scratch, LitConst(cache, lsb)}));
        }
        return true;
    }
    // BFM
    u32 lsb = 0, len = 0;
    if (imms >= immr) {
        lsb = immr;
        len = imms - immr + 1;
    } else {
        lsb = width - immr;
        len = imms + 1;
    }
    u64 widthmask = sf ? ~0ULL : 0xFFFFFFFFULL;
    u64 field = (len >= 64) ? ~0ULL : ((1ULL << len) - 1ULL);
    u64 mask = (field << lsb) & widthmask;
    Constant* scratch = cache.Scratch();
    bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {scratch, dst}));
    bb->Append(cache.builder->CreateInstruction(Opcode::And, wty, {scratch, scratch, LitConst(cache, (~mask) & widthmask)}));
    bb->Append(cache.builder->CreateInstruction(Opcode::Shl, wty, {dst, src, LitConst(cache, lsb)}));
    bb->Append(cache.builder->CreateInstruction(Opcode::And, wty, {dst, dst, LitConst(cache, mask)}));
    bb->Append(cache.builder->CreateInstruction(Opcode::Or, wty, {dst, dst, scratch}));
    return true;
}

bool DecodeExtrG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 rm = ExtractBits(word, 20, 16);
    u32 lsb = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u32 width = sf ? 64u : 32u;
    lsb &= (width - 1u);
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* src_n = IReg(cache, rn, false);
    Constant* src_m = IReg(cache, rm, false);
    Constant* dst = IReg(cache, rd, false);
    if (lsb == 0) {
        bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {dst, src_m}));
        return true;
    }
    Constant* scratch = cache.Scratch();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Shr, wty, {scratch, src_m, LitConst(cache, lsb)}));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Shl, wty, {dst, src_n, LitConst(cache, width - lsb)}));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Or, wty, {dst, dst, scratch}));
    return true;
}

bool DecodeCondSelectG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 op = ExtractBits(word, 30, 30);
    u32 cond = ExtractBits(word, 15, 12);
    u32 bit10 = ExtractBits(word, 10, 10);
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Type wty = sf ? Type::U64() : Type::U32();
    Constant* dst = IReg(cache, rd, false);
    Constant* rn_c = IReg(cache, rn, false);
    Constant* rm_c = IReg(cache, rm, false);
    Value* false_val = rm_c;
    if (op != 0 || bit10 != 0) {
        Constant* scratch = cache.Scratch();
        bb->Append(cache.builder->CreateInstruction(Opcode::Mov, wty, {scratch, rm_c}));
        if (op == 0 && bit10 == 1) {
            bb->Append(cache.builder->CreateInstruction(Opcode::Add, wty, {scratch, scratch, LitConst(cache, 1)}));
        } else if (op == 1 && bit10 == 0) {
            bb->Append(cache.builder->CreateInstruction(Opcode::Not, wty, {scratch, scratch}));
        } else if (op == 1 && bit10 == 1) {
            bb->Append(cache.builder->CreateInstruction(Opcode::Sub, wty, {scratch, LitConst(cache, 0), scratch}));
        }
        false_val = scratch;
    }
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Select, wty,
        {dst, LitConst(cache, cond), rn_c, false_val}));
    return true;
}

bool DecodeDivG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bool is_signed = ExtractBits(word, 10, 10) != 0;
    Type wty = sf ? Type::U64() : Type::U32();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Div, wty,
        {IReg(cache, rd, false), IReg(cache, rn, false), IReg(cache, rm, false),
         LitConst(cache, is_signed ? 1u : 0u)}));
    return true;
}

bool DecodeMulAddG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 rm = ExtractBits(word, 20, 16);
    u32 ra = ExtractBits(word, 14, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bool sub = ExtractBits(word, 15, 15) != 0;
    Type wty = sf ? Type::U64() : Type::U32();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mul, wty,
        {IReg(cache, rd, false), IReg(cache, rn, false), IReg(cache, rm, false),
         IReg(cache, ra, false), LitConst(cache, sub ? 1u : 0u)}));
    return true;
}

bool DecodeMulAddLongG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    // SMADDL/SMSUBL (op31=001) and UMADDL/UMSUBL (op31=101).
    u32 sf = ExtractBits(word, 31, 31);
    if (!sf) return false;
    u32 op31 = ExtractBits(word, 23, 21);
    u32 rm = ExtractBits(word, 20, 16);
    u32 ra = ExtractBits(word, 14, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    bool sub = ExtractBits(word, 15, 15) != 0;
    u32 mode = (op31 == 5u) ? 1u : 2u;  // 1=unsigned 32x32, 2=signed 32x32
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mul, Type::U64(),
        {IReg(cache, rd, false), IReg(cache, rn, false), IReg(cache, rm, false),
         IReg(cache, ra, false), LitConst(cache, sub ? 1u : 0u),
         LitConst(cache, mode)}));
    return true;
}

bool DecodeVarShiftG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    // LSLV/LSRV/ASRV (variable shift by register).
    u32 sf = ExtractBits(word, 31, 31);
    u32 rm = ExtractBits(word, 20, 16);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u32 kind = ExtractBits(word, 11, 10);
    if (kind > 2u) return false;
    Opcode op = kind == 0u ? Opcode::Shl : kind == 1u ? Opcode::Shr : Opcode::Sar;
    Type wty = sf ? Type::U64() : Type::U32();
    bb->Append(cache.builder->CreateInstruction(
        op, wty, {IReg(cache, rd, false), IReg(cache, rn, false),
                  IReg(cache, rm, false)}));
    return true;
}

bool DecodeRbitG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Type wty = sf ? Type::U64() : Type::U32();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Rbit, wty, {IReg(cache, rd, false), IReg(cache, rn, false)}));
    return true;
}

bool DecodeClzG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Type wty = sf ? Type::U64() : Type::U32();
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Clz, wty, {IReg(cache, rd, false), IReg(cache, rn, false)}));
    return true;
}

bool DecodeRevG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    // REV / REV16 / REV32 (data-processing, one source).
    u32 sf = ExtractBits(word, 31, 31);
    u32 opc = ExtractBits(word, 15, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rd = ExtractBits(word, 4, 0);
    Type wty = sf ? Type::U64() : Type::U32();
    Opcode op;
    if (opc == 1u) {
        op = Opcode::Rev16;
    } else if (opc == 2u) {
        op = sf ? Opcode::Rev32 : Opcode::Rev;
    } else if (opc == 3u && sf) {
        op = Opcode::Rev;
    } else {
        return false;
    }
    bb->Append(cache.builder->CreateInstruction(
        op, wty, {IReg(cache, rd, false), IReg(cache, rn, false)}));
    return true;
}

bool DecodeCcmpCommon(u32 word, ConstantCache& cache, BasicBlock* bb,
                      Value* rhs) {
    u32 sf = ExtractBits(word, 31, 31);
    u32 op = ExtractBits(word, 30, 30);
    u32 cond = ExtractBits(word, 15, 12);
    u32 nzcv = ExtractBits(word, 3, 0);
    u32 rn = ExtractBits(word, 9, 5);
    Type wty = sf ? Type::U64() : Type::U32();
    u32 kind = op ? 0u : 1u;  // bit30=1 CCMP subtract, 0 CCMN add
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Ccmp, wty,
        {IReg(cache, rn, false), rhs,
         LitConst(cache, nzcv), LitConst(cache, cond), LitConst(cache, kind)}));
    return true;
}

bool DecodeCcmpG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    // CCMP/CCMN (register): conditional compare sets NZCV from Rn op Rm
    // when cond holds, else from the 4-bit immediate nzcv.
    u32 rm = ExtractBits(word, 20, 16);
    return DecodeCcmpCommon(word, cache, bb, IReg(cache, rm, false));
}

bool DecodeCcmpImmG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    // CCMP/CCMN (immediate): same as register form with a 5-bit unsigned
    // immediate in place of Rm.
    u32 imm5 = ExtractBits(word, 20, 16);
    return DecodeCcmpCommon(word, cache, bb, LitConst(cache, imm5));
}

bool DecodeLoadStoreUnsignedG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 size = ExtractBits(word, 31, 30);
    u32 V = ExtractBits(word, 26, 26);
    u32 opc = ExtractBits(word, 23, 22);
    u32 imm12 = ExtractBits(word, 21, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    if (!V && size == 3u && opc >= 2u) {
        bb->Append(cache.builder->CreateInstruction(Opcode::Nop, Type::Void(), {}));
        return true;
    }
    Constant* base = IReg(cache, rn, true);
    if (V) {
        if (size == 0u && (opc == 2u || opc == 3u)) {  // 128-bit Q
            Constant* off = LitConst(cache, static_cast<u64>(imm12) * 16u);
            Constant* vreg = cache.VReg(rt, LaneKind::F32x4);
            Type vty = Type::V128(LaneKind::F32x4);
            if (opc == 2u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, vty,
                    {base, vreg, off, LitConst(cache, 0), LitConst(cache, 0)}));
            } else {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, vty,
                    {vreg, base, off, LitConst(cache, 0), LitConst(cache, 0),
                     LitConst(cache, 16), LitConst(cache, 0), LitConst(cache, 0)}));
            }
            return true;
        }
        if (size == 1u) {  // 16-bit scalar H load/store
            Constant* hoff = LitConst(cache, static_cast<u64>(imm12) * 2u);
            if (opc == 0u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, Type::H16(),
                    {base, cache.HReg(rt), hoff, LitConst(cache, 0), LitConst(cache, 0)}));
                return true;
            }
            if (opc == 1u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, Type::H16(),
                    {cache.HReg(rt), base, hoff, LitConst(cache, 0), LitConst(cache, 0),
                     LitConst(cache, 2), LitConst(cache, 0), LitConst(cache, 0)}));
                return true;
            }
            return false;
        }
        u32 access = 0;
        bool isf64 = false;
        if (size == 2) { access = 4; isf64 = false; }
        else if (size == 3) { access = 8; isf64 = true; }
        else return false;
        Constant* off = LitConst(cache, static_cast<u64>(imm12) * access);
        if (opc == 0) {
            Value* v = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
            EmitStoreExt(cache, bb, base, v, off, nullptr, nullptr, isf64 ? Type::F64() : Type::F32());
        } else if (opc == 1) {
            Value* d = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
            EmitLoadExt(cache, bb, d, base, off, nullptr, nullptr, access, 0, true, isf64, false);
        } else return false;
        return true;
    }
    u32 access = 1u << size;
    Constant* off = LitConst(cache, static_cast<u64>(imm12) * access);
    if (opc == 0) {
        Type sty = size == 3 ? Type::U64() : size == 2 ? Type::U32() : size == 1 ? Type::U16() : Type::U8();
        EmitStoreExt(cache, bb, base, IReg(cache, rt, false), off, nullptr, nullptr, sty);
        return true;
    }
    bool sign = opc >= 2;
    bool d32 = (opc == 3) || (opc == 1 && size < 3);
    u32 signbit = sign ? 1u : 0u;
    EmitLoadExt(cache, bb, IReg(cache, rt, false), base, off, nullptr, nullptr,
                access, signbit, false, false, d32);
    return true;
}

bool DecodeLoadStoreUnscaledG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 size = ExtractBits(word, 31, 30);
    u32 V = ExtractBits(word, 26, 26);
    u32 opc = ExtractBits(word, 23, 22);
    u32 imm9 = ExtractBits(word, 20, 12);
    u32 mode = ExtractBits(word, 11, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    if (!V && size == 3u && opc >= 2u) {
        bb->Append(cache.builder->CreateInstruction(Opcode::Nop, Type::Void(), {}));
        return true;
    }
    s64 offset = static_cast<s64>(SignExtend(imm9, 9));
    Constant* base = IReg(cache, rn, true);
    bool post = mode == 1;
    bool pre = mode == 3;
    Constant* addr_off = post ? LitConst(cache, 0) : SConst(cache, offset);
    if (V) {
        if (size == 0u && (opc == 2u || opc == 3u)) {  // 128-bit Q
            Constant* vreg = cache.VReg(rt, LaneKind::F32x4);
            Type vty = Type::V128(LaneKind::F32x4);
            if (opc == 2u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, vty,
                    {base, vreg, addr_off, LitConst(cache, 0), LitConst(cache, 0)}));
            } else {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, vty,
                    {vreg, base, addr_off, LitConst(cache, 0), LitConst(cache, 0),
                     LitConst(cache, 16), LitConst(cache, 0), LitConst(cache, 0)}));
            }
            if (pre || post) EmitWriteback(cache, bb, base, offset);
            return true;
        }
        if (size == 1u) {  // 16-bit scalar H load/store
            if (opc == 0u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, Type::H16(),
                    {base, cache.HReg(rt), addr_off, LitConst(cache, 0), LitConst(cache, 0)}));
            } else if (opc == 1u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, Type::H16(),
                    {cache.HReg(rt), base, addr_off, LitConst(cache, 0), LitConst(cache, 0),
                     LitConst(cache, 2), LitConst(cache, 0), LitConst(cache, 0)}));
            } else {
                return false;
            }
            if (pre || post) EmitWriteback(cache, bb, base, offset);
            return true;
        }
        u32 access = 0;
        bool isf64 = false;
        if (size == 2) { access = 4; isf64 = false; }
        else if (size == 3) { access = 8; isf64 = true; }
        else return false;
        if (opc == 0) {
            Value* v = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
            EmitStoreExt(cache, bb, base, v, addr_off, nullptr, nullptr, isf64 ? Type::F64() : Type::F32());
        } else if (opc == 1) {
            Value* d = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
            EmitLoadExt(cache, bb, d, base, addr_off, nullptr, nullptr, access, 0, true, isf64, false);
        } else return false;
    } else {
        u32 access = 1u << size;
        if (opc == 0) {
            Type sty = size == 3 ? Type::U64() : size == 2 ? Type::U32() : size == 1 ? Type::U16() : Type::U8();
            EmitStoreExt(cache, bb, base, IReg(cache, rt, false), addr_off, nullptr, nullptr, sty);
        } else {
            bool sign = opc >= 2;
            bool d32 = (opc == 3) || (opc == 1 && size < 3);
            EmitLoadExt(cache, bb, IReg(cache, rt, false), base, addr_off, nullptr, nullptr,
                        access, sign ? 1u : 0u, false, false, d32);
        }
    }
    if (pre || post) EmitWriteback(cache, bb, base, offset);
    return true;
}

bool DecodeLoadStoreRegOffsetG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 size = ExtractBits(word, 31, 30);
    u32 V = ExtractBits(word, 26, 26);
    u32 opc = ExtractBits(word, 23, 22);
    u32 rm = ExtractBits(word, 20, 16);
    u32 option = ExtractBits(word, 15, 13);
    u32 S = ExtractBits(word, 12, 12);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    if (!V && size == 3u && opc >= 2u) {
        bb->Append(cache.builder->CreateInstruction(Opcode::Nop, Type::Void(), {}));
        return true;
    }
    Constant* base = IReg(cache, rn, true);
    Constant* idx = IReg(cache, rm, false);
    u32 ext = 0;
    if (option == 2) ext = 1;
    else if (option == 6) ext = 2;
    u32 shift = S ? size : 0;
    Constant* shift_c = LitConst(cache, shift);
    Constant* ext_c = LitConst(cache, ext);
    if (V) {
        if (size == 0u && (opc == 2u || opc == 3u)) {  // 128-bit Q
            Constant* shift_c = LitConst(cache, S ? 4u : 0u);
            Constant* vreg = cache.VReg(rt, LaneKind::F32x4);
            Type vty = Type::V128(LaneKind::F32x4);
            if (opc == 2u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, vty,
                    {base, vreg, idx, shift_c, ext_c}));
            } else {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, vty,
                    {vreg, base, idx, shift_c, ext_c, LitConst(cache, 16),
                     LitConst(cache, 0), LitConst(cache, 0)}));
            }
            return true;
        }
        if (size == 1u) {  // 16-bit scalar H load/store
            if (opc == 0u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, Type::H16(),
                    {base, cache.HReg(rt), idx, shift_c, ext_c}));
            } else if (opc == 1u) {
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, Type::H16(),
                    {cache.HReg(rt), base, idx, shift_c, ext_c,
                     LitConst(cache, 2), LitConst(cache, 0), LitConst(cache, 0)}));
            } else {
                return false;
            }
            return true;
        }
        u32 access = 0;
        bool isf64 = false;
        if (size == 2) { access = 4; isf64 = false; }
        else if (size == 3) { access = 8; isf64 = true; }
        else return false;
        if (opc == 0) {
            Value* v = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
            EmitStoreExt(cache, bb, base, v, idx, shift_c, ext_c, isf64 ? Type::F64() : Type::F32());
        } else if (opc == 1) {
            Value* d = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
            EmitLoadExt(cache, bb, d, base, idx, shift_c, ext_c, access, 0, true, isf64, false);
        } else return false;
        return true;
    }
    u32 access = 1u << size;
    if (opc == 0) {
        Type sty = size == 3 ? Type::U64() : size == 2 ? Type::U32() : size == 1 ? Type::U16() : Type::U8();
        EmitStoreExt(cache, bb, base, IReg(cache, rt, false), idx, shift_c, ext_c, sty);
    } else {
        bool sign = opc >= 2;
        bool d32 = (opc == 3) || (opc == 1 && size < 3);
        EmitLoadExt(cache, bb, IReg(cache, rt, false), base, idx, shift_c, ext_c,
                    access, sign ? 1u : 0u, false, false, d32);
    }
    return true;
}

bool DecodeLoadStorePairG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    u32 opc = ExtractBits(word, 31, 30);
    u32 V = ExtractBits(word, 26, 26);
    u32 mode = ExtractBits(word, 24, 23);
    u32 L = ExtractBits(word, 22, 22);
    u32 imm7 = ExtractBits(word, 21, 15);
    u32 rt2 = ExtractBits(word, 14, 10);
    u32 rn = ExtractBits(word, 9, 5);
    u32 rt = ExtractBits(word, 4, 0);
    u32 scale;
    if (V) {
        if (opc == 0) scale = 4;
        else if (opc == 1) scale = 8;
        else if (opc == 2) scale = 16;
        else return false;
    } else {
        if (opc == 0 || opc == 1) scale = 4;
        else if (opc == 2) scale = 8;
        else return false;
    }
    s64 offset = static_cast<s64>(SignExtend(imm7, 7)) * static_cast<s64>(scale);
    bool post = mode == 1;
    bool pre = mode == 3;
    Constant* writeback_base = IReg(cache, rn, true);
    Constant* base = writeback_base;
    if (L && !V && rn < 31 && (rt == rn || rt2 == rn)) {
        // LDP with Rt/Rt2 == Rn: snapshot the base before the first load
        // overwrites Rn, otherwise the second load reads the new register.
        Constant* snap = cache.Scratch();
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Mov, Type::U64(), {snap, writeback_base}));
        base = snap;
    }
    s64 off1 = post ? 0 : offset;
    s64 off2 = off1 + scale;
    Value* o1 = SConst(cache, off1);
    Value* o2 = SConst(cache, off2);
    if (L) {
        if (V) {
            if (opc == 2) {
                Value* d1 = cache.VReg(rt, LaneKind::F32x4);
                Value* d2 = cache.VReg(rt2, LaneKind::F32x4);
                Type vty = Type::V128(LaneKind::F32x4);
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, vty,
                    {d1, base, o1, LitConst(cache, 0), LitConst(cache, 0),
                     LitConst(cache, 16), LitConst(cache, 0), LitConst(cache, 0)}));
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Load, vty,
                    {d2, base, o2, LitConst(cache, 0), LitConst(cache, 0),
                     LitConst(cache, 16), LitConst(cache, 0), LitConst(cache, 0)}));
            } else {
                bool isf64 = opc == 1;
                Value* d1 = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
                Value* d2 = isf64 ? static_cast<Value*>(cache.DReg(rt2)) : static_cast<Value*>(cache.FReg(rt2));
                EmitLoadExt(cache, bb, d1, base, o1, nullptr, nullptr, scale, 0, true, isf64, false);
                EmitLoadExt(cache, bb, d2, base, o2, nullptr, nullptr, scale, 0, true, isf64, false);
            }
        } else {
            bool sign = opc == 1;
            bool d32 = opc == 0;
            u32 signbit = sign ? 1u : 0u;
            EmitLoadExt(cache, bb, IReg(cache, rt, false), base, o1, nullptr, nullptr, scale, signbit, false, false, d32);
            EmitLoadExt(cache, bb, IReg(cache, rt2, false), base, o2, nullptr, nullptr, scale, signbit, false, false, d32);
        }
    } else {
        if (V) {
            if (opc == 2) {
                Value* v1 = cache.VReg(rt, LaneKind::F32x4);
                Value* v2 = cache.VReg(rt2, LaneKind::F32x4);
                Type vty = Type::V128(LaneKind::F32x4);
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, vty,
                    {base, v1, o1, LitConst(cache, 0), LitConst(cache, 0)}));
                bb->Append(cache.builder->CreateInstruction(
                    Opcode::Store, vty,
                    {base, v2, o2, LitConst(cache, 0), LitConst(cache, 0)}));
            } else {
                bool isf64 = opc == 1;
                Value* v1 = isf64 ? static_cast<Value*>(cache.DReg(rt)) : static_cast<Value*>(cache.FReg(rt));
                Value* v2 = isf64 ? static_cast<Value*>(cache.DReg(rt2)) : static_cast<Value*>(cache.FReg(rt2));
                Type ty = isf64 ? Type::F64() : Type::F32();
                EmitStoreExt(cache, bb, base, v1, o1, nullptr, nullptr, ty);
                EmitStoreExt(cache, bb, base, v2, o2, nullptr, nullptr, ty);
            }
        } else {
            Type sty = scale == 8 ? Type::U64() : Type::U32();
            EmitStoreExt(cache, bb, base, IReg(cache, rt, false), o1, nullptr, nullptr, sty);
            EmitStoreExt(cache, bb, base, IReg(cache, rt2, false), o2, nullptr, nullptr, sty);
        }
    }
    if (pre || post) EmitWriteback(cache, bb, writeback_base, offset);
    return true;
}

bool DecodeLdrLiteralG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    u32 opc = ExtractBits(word, 31, 24);
    u32 imm19 = ExtractBits(word, 23, 5);
    u32 rt = ExtractBits(word, 4, 0);
    s64 off = static_cast<s64>(SignExtend(imm19, 19)) * 4;
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + off);
    Constant* base = LitConst(cache, target);
    if (opc == 0x18) {
        EmitLoadExt(cache, bb, IReg(cache, rt, false), base, nullptr, nullptr, nullptr, 4, 0, false, false, true);
    } else if (opc == 0x58) {
        EmitLoadExt(cache, bb, IReg(cache, rt, false), base, nullptr, nullptr, nullptr, 8, 0, false, false, false);
    } else if (opc == 0x98) {
        EmitLoadExt(cache, bb, IReg(cache, rt, false), base, nullptr, nullptr, nullptr, 4, 1, false, false, false);
    } else if (opc == 0x1C) {
        EmitLoadExt(cache, bb, cache.FReg(rt), base, nullptr, nullptr, nullptr, 4, 0, true, false, false);
    } else if (opc == 0x5C) {
        EmitLoadExt(cache, bb, cache.DReg(rt), base, nullptr, nullptr, nullptr, 8, 0, true, true, false);
    } else return false;
    return true;
}

bool DecodeAdrG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    u32 immlo = ExtractBits(word, 30, 29);
    u32 immhi = ExtractBits(word, 23, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u64 imm = SignExtend((static_cast<u64>(immhi) << 2) | immlo, 21);
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + static_cast<s64>(imm));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mov, Type::U64(), {IReg(cache, rd, false), LitConst(cache, target)}));
    return true;
}

bool DecodeAdrpG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    u32 immlo = ExtractBits(word, 30, 29);
    u32 immhi = ExtractBits(word, 23, 5);
    u32 rd = ExtractBits(word, 4, 0);
    u64 imm = SignExtend((static_cast<u64>(immhi) << 2) | immlo, 21);
    u64 page = (guest_addr & ~0xFFFULL) + (imm << 12);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mov, Type::U64(), {IReg(cache, rd, false), LitConst(cache, page)}));
    return true;
}

bool DecodeBlG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    u32 imm26 = ExtractBits(word, 25, 0);
    s64 offset = static_cast<s64>(SignExtend(static_cast<u64>(imm26) << 2, 28));
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    u32 ret_reg = 30;
    bb->Append(cache.builder->CreateInstruction(
        Opcode::Mov, Type::U64(),
        {cache.Reg(ret_reg), LitConst(cache, guest_addr + 4)}));
    bb->Append(cache.builder->CreateCall(target));
    return true;
}

bool DecodeBrG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    u32 rn = ExtractBits(word, 9, 5);
    bool link = ExtractBits(word, 21, 21) != 0;
    if (link) {
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Mov, Type::U64(),
            {cache.Reg(30), LitConst(cache, guest_addr + 4)}));
    }
    bb->Append(cache.builder->CreateInstruction(
        Opcode::IndirectBranch, Type::Void(),
        {IReg(cache, rn, false), LitConst(cache, link ? 1u : 0u)}));
    return true;
}

bool DecodeCbzG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    u32 sf = ExtractBits(word, 31, 31);
    bool nz = ExtractBits(word, 24, 24) != 0;
    u32 rt = ExtractBits(word, 4, 0);
    u32 imm19 = ExtractBits(word, 23, 5);
    s64 offset = static_cast<s64>(SignExtend(imm19, 19)) * 4;
    u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    Value* rt_c = sf ? static_cast<Value*>(IReg(cache, rt, false))
                     : static_cast<Value*>(cache.builder->CreateConstant(rt, Type::U32()));
    bb->Append(cache.builder->CreateInstruction(
        Opcode::CondBranch, Type::Void(),
        {cache.Imm(nz ? 1u : 0u), cache.builder->CreateConstant(target, Type::U64()), rt_c}));
    return true;
}

bool DecodeAddSubExtendedG(u32 word, u64, ConstantCache& cache,
                           BasicBlock* bb) {
    const u32 sf = ExtractBits(word, 31, 31);
    const u32 op = ExtractBits(word, 30, 30);
    const u32 S = ExtractBits(word, 29, 29);
    const u32 rm = ExtractBits(word, 20, 16);
    const u32 option = ExtractBits(word, 15, 13);
    const u32 imm3 = ExtractBits(word, 12, 10);
    const u32 rn = ExtractBits(word, 9, 5);
    const u32 rd = ExtractBits(word, 4, 0);
    if (imm3 > 4u) return false;
    const Type wty = sf ? Type::U64() : Type::U32();
    Constant* lhs = IReg(cache, rn, true);
    Constant* rhs = IReg(cache, rm, false);
    Constant* dst = IReg(cache, rd, !S);
    const u32 ext_kind = 4u + option;  // 4..7 unsigned, 8..11 signed
    if (S) {
        const u32 kind = op ? 0u : 1u;
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Compare, wty,
            {lhs, rhs, LitConst(cache, kind), LitConst(cache, ext_kind),
             LitConst(cache, imm3), LitConst(cache, 0u)}));
        if (rd == 31u) return true;
    }
    Opcode o = op ? Opcode::Sub : Opcode::Add;
    bb->Append(cache.builder->CreateInstruction(
        o, wty,
        {dst, lhs, rhs, LitConst(cache, ext_kind), LitConst(cache, imm3),
         LitConst(cache, 0u)}));
    return true;
}

bool DecodeMulHighG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    const u32 rm = ExtractBits(word, 20, 16);
    const u32 rn = ExtractBits(word, 9, 5);
    const u32 rd = ExtractBits(word, 4, 0);
    const bool is_signed = ExtractBits(word, 23, 23) == 0;
    bb->Append(cache.builder->CreateInstruction(
        Opcode::MulHigh, Type::U64(),
        {IReg(cache, rd, false), IReg(cache, rn, false), IReg(cache, rm, false),
         LitConst(cache, is_signed ? 1u : 0u)}));
    return true;
}

bool DecodeLoadExclusiveG(u32 word, u64, ConstantCache& cache,
                          BasicBlock* bb) {
    const u32 size = ExtractBits(word, 31, 30);
    const u32 rn = ExtractBits(word, 9, 5);
    const u32 rt = ExtractBits(word, 4, 0);
    const u32 access = 1u << size;
    const bool d32 = size < 3u;
    EmitLoadExt(cache, bb, IReg(cache, rt, false), IReg(cache, rn, true),
                nullptr, nullptr, nullptr, access, 0u, false, false, d32);
    return true;
}

bool DecodeStoreExclusiveG(u32 word, u64, ConstantCache& cache,
                           BasicBlock* bb) {
    const u32 size = ExtractBits(word, 31, 30);
    const u32 rs = ExtractBits(word, 20, 16);
    const u32 rn = ExtractBits(word, 9, 5);
    const u32 rt = ExtractBits(word, 4, 0);
    Type sty = size == 3u ? Type::U64()
             : size == 2u ? Type::U32()
             : size == 1u ? Type::U16() : Type::U8();
    EmitStoreExt(cache, bb, IReg(cache, rn, true), IReg(cache, rt, false),
                 nullptr, nullptr, nullptr, sty);
    if (rs != 31u) {
        bb->Append(cache.builder->CreateInstruction(
            Opcode::Mov, Type::U32(), {IReg(cache, rs, false), LitConst(cache, 0)}));
    }
    return true;
}

bool DecodeLoadAcquireG(u32 word, u64, ConstantCache& cache,
                        BasicBlock* bb) {
    const u32 size = ExtractBits(word, 31, 30);
    const u32 rn = ExtractBits(word, 9, 5);
    const u32 rt = ExtractBits(word, 4, 0);
    const u32 access = 1u << size;
    const bool d32 = size < 3u;
    EmitLoadExt(cache, bb, IReg(cache, rt, false), IReg(cache, rn, true),
                nullptr, nullptr, nullptr, access, 0u, false, false, d32);
    return true;
}

bool DecodeStoreReleaseG(u32 word, u64, ConstantCache& cache,
                         BasicBlock* bb) {
    const u32 size = ExtractBits(word, 31, 30);
    const u32 rn = ExtractBits(word, 9, 5);
    const u32 rt = ExtractBits(word, 4, 0);
    Type sty = size == 3u ? Type::U64()
             : size == 2u ? Type::U32()
             : size == 1u ? Type::U16() : Type::U8();
    EmitStoreExt(cache, bb, IReg(cache, rn, true), IReg(cache, rt, false),
                 nullptr, nullptr, nullptr, sty);
    return true;
}

bool DecodeTbzG(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    const bool nz = ExtractBits(word, 24, 24) != 0;
    const u32 bit = (ExtractBits(word, 31, 31) << 5) | ExtractBits(word, 23, 19);
    const u32 imm14 = ExtractBits(word, 18, 5);
    const u32 rt = ExtractBits(word, 4, 0);
    const s64 offset = static_cast<s64>(SignExtend(imm14, 14)) * 4;
    const u64 target = static_cast<u64>(static_cast<s64>(guest_addr) + offset);
    Value* rt_c = IReg(cache, rt, false);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::CondBranch, Type::Void(),
        {LitConst(cache, nz ? 3u : 2u), LitConst(cache, target), rt_c,
         LitConst(cache, bit)}));
    return true;
}

// ---- System register access (MRS/MSR) ----

bool DecodeMrsG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    const u32 rt = ExtractBits(word, 4, 0);
    const u32 key = word & 0xFFFFFFE0u;
    u32 id = 0;
    switch (key) {
        case 0xD53BD040u: id = 0; break; // tpidr_el0
        case 0xD53BD060u: id = 1; break; // tpidrro_el0
        case 0xD53BE020u: id = 2; break; // cntpct_el0
        case 0xD53B0020u: id = 3; break; // ctr_el0
        case 0xD53B4400u: id = 4; break; // fpcr
        case 0xD53B4420u: id = 5; break; // fpsr
        case 0xD53B4200u: id = 6; break; // nzcv
        default: return false;
    }
    Constant* dst = IReg(cache, rt, false);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::ReadSysReg, Type::U64(),
        {dst, LitConst(cache, id)}));
    return true;
}

bool DecodeMsrG(u32 word, u64, ConstantCache& cache, BasicBlock* bb) {
    const u32 rt = ExtractBits(word, 4, 0);
    const u32 key = word & 0xFFFFFFE0u;
    u32 id = 0;
    switch (key) {
        case 0xD51BD040u: id = 0; break; // tpidr_el0
        case 0xD51BD060u: id = 1; break; // tpidrro_el0
        case 0xD51B4400u: id = 4; break; // fpcr
        case 0xD51B4420u: id = 5; break; // fpsr
        case 0xD51B4200u: id = 6; break; // nzcv
        default: return false;
    }
    Constant* src = IReg(cache, rt, false);
    bb->Append(cache.builder->CreateInstruction(
        Opcode::WriteSysReg, Type::Void(),
        {LitConst(cache, id), src}));
    return true;
}

// ---- Decode Table ----
// {mask, value, opcode, handler}. Ordered from most-specific mask to least so
// that fully-specified encodings (NOP, RET) are checked first. Within a mask
// group, values are distinct so order among them does not matter.

using HandlerFn = bool (*)(u32, u64, ConstantCache&, BasicBlock*);

struct DecodeEntry {
    u32 mask;
    u32 value;
    Opcode opcode;
    HandlerFn handler;
};

// Note: LDR/STR masks exclude the size field (bits 31-30) so both 32/64-bit
// encodings match. CBZ/CBNZ mask includes bit 24 (op) to distinguish them.
// More-specific masks are placed before broader masks that could alias.
const DecodeEntry kDecodeTable[] = {
    // mask, value, primary emitted opcode, handler
    {0x7F000000u, 0x36000000u, Opcode::CondBranch, DecodeTbzG},
    {0x7F000000u, 0x37000000u, Opcode::CondBranch, DecodeTbzG},
    {0xFFF00000u, 0xD5300000u, Opcode::ReadSysReg, DecodeMrsG},
    {0xFFF00000u, 0xD5100000u, Opcode::WriteSysReg, DecodeMsrG},
    {0xFFFFF000u, 0xD5032000u, Opcode::Nop,        DecodeNop},
    {0xFFFFF000u, 0xD5033000u, Opcode::Nop,        DecodeNop},
    {0x3FFF7C00u, 0x085F7C00u, Opcode::Load,       DecodeLoadExclusiveG},
    {0x3FE07C00u, 0x08007C00u, Opcode::Store,      DecodeStoreExclusiveG},
    {0x3FFFFC00u, 0x08DFFC00u, Opcode::Load,       DecodeLoadAcquireG},
    {0x3FFFFC00u, 0x089FFC00u, Opcode::Store,      DecodeStoreReleaseG},
    {0xFFE0FC00u, 0x9BC07C00u, Opcode::MulHigh,    DecodeMulHighG},
    {0xFFE0FC00u, 0x9B407C00u, Opcode::MulHigh,    DecodeMulHighG},
    {0x1F200000u, 0x0B200000u, Opcode::Add,        DecodeAddSubExtendedG},
    {0x7FE00000u, 0x1B000000u, Opcode::Mul,        DecodeMulAddG},
    {0x7FE00000u, 0x1BA00000u, Opcode::Mul,        DecodeMulAddLongG},
    {0x7FE00000u, 0x1B200000u, Opcode::Mul,        DecodeMulAddLongG},
    {0x7FE0FC00u, 0x1AC02000u, Opcode::Shl,        DecodeVarShiftG},
    {0x7FE0FC00u, 0x1AC02400u, Opcode::Shr,        DecodeVarShiftG},
    {0x7FE0FC00u, 0x1AC02800u, Opcode::Sar,        DecodeVarShiftG},
    {0x7FFFFC00u, 0x5AC00000u, Opcode::Rbit,       DecodeRbitG},
    {0x7FFFFC00u, 0x5AC01000u, Opcode::Clz,        DecodeClzG},
    {0x7FFFFC00u, 0x5AC00400u, Opcode::Rev16,      DecodeRevG},
    {0x7FFFFC00u, 0x5AC00800u, Opcode::Rev,        DecodeRevG},
    {0xFFFFFC00u, 0xDAC00C00u, Opcode::Rev,        DecodeRevG},
    {0x7FE00C10u, 0x7A400000u, Opcode::Compare,    DecodeCcmpG},
    {0x7FE00C10u, 0x3A400000u, Opcode::Compare,    DecodeCcmpG},
    {0x7FE00C10u, 0x7A400800u, Opcode::Compare,    DecodeCcmpImmG},
    {0x7FE00C10u, 0x3A400800u, Opcode::Compare,    DecodeCcmpImmG},
    {0x7FE0FC00u, 0x1AC00800u, Opcode::Div,        DecodeDivG},
    {0x7FE0FC00u, 0x1AC00C00u, Opcode::Div,        DecodeDivG},
    {0x3FE00800u, 0x1A800000u, Opcode::Select,     DecodeCondSelectG},
    {0x1F800000u, 0x11000000u, Opcode::Add,        DecodeAddSubImmG},
    {0x1F800000u, 0x12000000u, Opcode::And,        DecodeLogicalImmG},
    {0x1F800000u, 0x12800000u, Opcode::Mov,        DecodeMoveWideG},
    {0x7FA00000u, 0x13800000u, Opcode::Shl,        DecodeExtrG},
    {0x1F800000u, 0x13000000u, Opcode::Shl,        DecodeBitfieldG},
    {0x1F200000u, 0x0B000000u, Opcode::Add,        DecodeAddSubRegG},
    {0x1F000000u, 0x0A000000u, Opcode::And,        DecodeLogicalRegG},
    {0x3E000000u, 0x28000000u, Opcode::Load,       DecodeLoadStorePairG},
    {0x3E000000u, 0x2C000000u, Opcode::Load,       DecodeLoadStorePairG},
    {0x3F200C00u, 0x38200800u, Opcode::Load,       DecodeLoadStoreRegOffsetG},
    {0x3F200C00u, 0x3C200800u, Opcode::Load,       DecodeLoadStoreRegOffsetG},
    {0x3F200000u, 0x38000000u, Opcode::Load,       DecodeLoadStoreUnscaledG},
    {0x3F200000u, 0x3C000000u, Opcode::Load,       DecodeLoadStoreUnscaledG},
    {0x3F000000u, 0x39000000u, Opcode::Load,       DecodeLoadStoreUnsignedG},
    {0x3F000000u, 0x3D000000u, Opcode::Load,       DecodeLoadStoreUnsignedG},
    {0xFF000000u, 0x18000000u, Opcode::Load,       DecodeLdrLiteralG},
    {0xFF000000u, 0x58000000u, Opcode::Load,       DecodeLdrLiteralG},
    {0xFF000000u, 0x98000000u, Opcode::Load,       DecodeLdrLiteralG},
    {0xFF000000u, 0x1C000000u, Opcode::Load,       DecodeLdrLiteralG},
    {0xFF000000u, 0x5C000000u, Opcode::Load,       DecodeLdrLiteralG},
    {0x7F000000u, 0x34000000u, Opcode::CondBranch, DecodeCbzG},
    {0x7F000000u, 0x35000000u, Opcode::CondBranch, DecodeCbzG},
    {0xFFFFFC1Fu, 0xD61F0000u, Opcode::IndirectBranch, DecodeBrG},
    {0xFFFFFC1Fu, 0xD63F0000u, Opcode::IndirectBranch, DecodeBrG},
    {0x9F000000u, 0x10000000u, Opcode::Mov,        DecodeAdrG},
    {0x9F000000u, 0x90000000u, Opcode::Mov,        DecodeAdrpG},
    {0xFC000000u, 0x94000000u, Opcode::Call,       DecodeBlG},
    {0xFFFFFFFFu, 0xD503201Fu, Opcode::Nop,        DecodeNop},
    {0xFFFFFC1Fu, 0xD65F0000u, Opcode::Return,     DecodeRet},
    // RC-FP-001: scalar FP. FMOV register (same mask width as RET).
    {0xFFFFFC1Fu, 0x1E204000u, Opcode::Mov,        DecodeFmovReg},
    // RC-FP-003: FMOV register D (ftype bits23:22=01).
    {0xFFFFFC1Fu, 0x1E604000u, Opcode::Mov,        DecodeFmovRegD},
    // FMOV between GPR and FP registers (bitwise transfers).
    {0xFFFFFC00u, 0x1E260000u, Opcode::Mov,        DecodeFmovToGpr},
    {0xFFFFFC00u, 0x9E660000u, Opcode::Mov,        DecodeFmovToGpr},
    {0xFFFFFC00u, 0x1E270000u, Opcode::Mov,        DecodeFmovFromGpr},
    {0xFFFFFC00u, 0x9E670000u, Opcode::Mov,        DecodeFmovFromGpr},
    // RC-FP-004: FNEG/FABS S and D (1-source family, mask 0xFFFFFC00).
    {0xFFFFFC00u, 0x1E20C000u, Opcode::Abs,        DecodeFAbs},
    {0xFFFFFC00u, 0x1E60C000u, Opcode::Abs,        DecodeFAbs},
    {0xFFFFFC00u, 0x1E214000u, Opcode::Neg,        DecodeFNeg},
    {0xFFFFFC00u, 0x1E614000u, Opcode::Neg,        DecodeFNeg},
    // RC-FP-004: FCSEL S and D (bits11:10 fixed = 11; cond bits15:12 free).
    {0xFFE00C00u, 0x1E200C00u, Opcode::Select,     DecodeFCsel},
    {0xFFE00C00u, 0x1E600C00u, Opcode::Select,     DecodeFCsel},
    // RC-FP-004: FCVT S<->D (1-source opcodes 000101/000100).
    {0xFFFFFC00u, 0x1E22C000u, Opcode::Convert,    DecodeFcvtSToD},
    {0xFFFFFC00u, 0x1E624000u, Opcode::Convert,    DecodeFcvtDToS},
    // RC-FP-005: FSQRT S and D (1-source opcode 000011).
    {0xFFFFFC00u, 0x1E21C000u, Opcode::Sqrt,       DecodeFSqrt},
    {0xFFFFFC00u, 0x1E61C000u, Opcode::Sqrt,       DecodeFSqrt},
    // RC-FP-005: FRINTN (001000), FRINTP (001001), FRINTM (001010),
    // FRINTZ (001011), FRINTA (001100), each S and D.
    {0xFFFFFC00u, 0x1E244000u, Opcode::FrintN,     DecodeFrint<Opcode::FrintN>},
    {0xFFFFFC00u, 0x1E644000u, Opcode::FrintN,     DecodeFrint<Opcode::FrintN>},
    {0xFFFFFC00u, 0x1E24C000u, Opcode::FrintP,     DecodeFrint<Opcode::FrintP>},
    {0xFFFFFC00u, 0x1E64C000u, Opcode::FrintP,     DecodeFrint<Opcode::FrintP>},
    {0xFFFFFC00u, 0x1E254000u, Opcode::FrintM,     DecodeFrint<Opcode::FrintM>},
    {0xFFFFFC00u, 0x1E654000u, Opcode::FrintM,     DecodeFrint<Opcode::FrintM>},
    {0xFFFFFC00u, 0x1E25C000u, Opcode::FrintZ,     DecodeFrint<Opcode::FrintZ>},
    {0xFFFFFC00u, 0x1E65C000u, Opcode::FrintZ,     DecodeFrint<Opcode::FrintZ>},
    {0xFFFFFC00u, 0x1E264000u, Opcode::FrintA,     DecodeFrint<Opcode::FrintA>},
    {0xFFFFFC00u, 0x1E664000u, Opcode::FrintA,     DecodeFrint<Opcode::FrintA>},
    // FMOV immediate: fixed bits 31-24=0x1E, type=00, bit21=1, bits12-5=10000000.
    {0xFFE01FE0u, 0x1E201000u, Opcode::Mov,        DecodeFmovImm},
    // FADD/FSUB/FMUL S: fixed 31-24=0x1E, type=00, bit21=1, bits15-10 fixed.
    {0xFFE0FC00u, 0x1E202800u, Opcode::Add,        DecodeFaddS},
    {0xFFE0FC00u, 0x1E203800u, Opcode::Sub,        DecodeFsubS},
    {0xFFE0FC00u, 0x1E200800u, Opcode::Mul,        DecodeFmulS},
    {0xFFE0FC00u, 0x1E201800u, Opcode::Div,        DecodeFdivS},
    // RC-FP-003: FADD/FSUB/FMUL/FDIV D (ftype=01 -> base 0x1E6x).
    {0xFFE0FC00u, 0x1E602800u, Opcode::Add,        DecodeFaddD},
    {0xFFE0FC00u, 0x1E603800u, Opcode::Sub,        DecodeFsubD},
    {0xFFE0FC00u, 0x1E600800u, Opcode::Mul,        DecodeFmulD},
    {0xFFE0FC00u, 0x1E601800u, Opcode::Div,        DecodeFdivD},
    // SIMD stage 2: MOVI/FMOV Vd.4S,#fpimm (cmode=1111), FDUP Vd.4S,Sn,
    // INS Vd.S[i],Vn (scalar src), UMOV Wd,Vn.S[i], FADD Vd.4S.
    {0xFFF8FC00u, 0x4F00F400u, Opcode::Mov,        DecodeMovi4S},
    {0xFFE7FF00u, 0x4E040400u, Opcode::Broadcast,  DecodeFdup4S},
    {0xFFE7FC00u, 0x6E040400u, Opcode::InsertLane, DecodeInsS},
    {0xFFE7FC00u, 0x0E043C00u, Opcode::ExtractLane,DecodeUmovS},
    {0xFFE0FC00u, 0x4E20D400u, Opcode::Add,        DecodeFadd4S},
    {0x9FF80C00u, 0x0F000400u, Opcode::Mov,        DecodeMoviImm},
    // Vector integer: DUP (general), NEG (vector), USHL (vector), AND/ORR/EOR.
    // DUP leaves imm5 (bits 20:16, element size) free. The bitwise entries fix
    // the size field (bits 23:20): AND=0010, ORR=1010, EOR=0010 with bit29=1.
    {0xBFE0FC00u, 0x0E000C00u, Opcode::DupGpr,     DecodeDupGpr},
    {0xBF3FFC00u, 0x2E20B800u, Opcode::Neg,        DecodeNegVec},
    {0xBF20FC00u, 0x2E204400u, Opcode::Ushl,       DecodeUshlVec},
    {0xBFE0FC00u, 0x0E201C00u, Opcode::And,        DecodeAndVec},
    {0xBFE0FC00u, 0x0EA01C00u, Opcode::Or,         DecodeOrrVec},
    {0xBFE0FC00u, 0x2E201C00u, Opcode::Xor,        DecodeEorVec},
    // RC-FP-002: FCMP Sn,Sm (bits15-10=001000). FCMPE (bit10=1) stays distinct.
    {0xFFE0FC00u, 0x1E202000u, Opcode::Compare,    DecodeFCmp},
    // RC-FP-003: FCMP Dn,Dm.
    {0xFFE0FC00u, 0x1E602000u, Opcode::Compare,    DecodeFCmp},
    // RC-FIX-002: CMP Rn,Rm (SUBS shifted register alias, imm6=0 and Rd=31
    // are encoded in mask/value). Both widths; must be before DecodeSubReg.
    {0xFFE0FFFFu, 0xEB00001Fu, Opcode::Compare,    DecodeCmpReg},
    {0xFFE0FFFFu, 0x6B00001Fu, Opcode::Compare,    DecodeCmpReg},
    // Non-alias SUBS (Rd != 31), imm6=0: Sub lowering, no flags.
    {0xFFE0FFFFu, 0xEB000000u, Opcode::Sub,        DecodeSubsReg},
    {0xFFE0FFFFu, 0x6B000000u, Opcode::Sub,        DecodeSubsReg},
    // LDR/STR S unsigned offset (32-bit FP, bits 31-22 fixed).
    {0xFFC00000u, 0xBD400000u, Opcode::Load,       DecodeLdrS},
    {0xFFC00000u, 0xBD000000u, Opcode::Store,      DecodeStrS},
    // RC-FP-003: LDR/STR D unsigned offset (size bits31:30=11, 8-byte access).
    {0xFFC00000u, 0xFD400000u, Opcode::Load,       DecodeLdrD},
    {0xFFC00000u, 0xFD000000u, Opcode::Store,      DecodeStrD},
    // FCVTZS Wd/Xd, Sn/Dn (bit22 selects double source).
    {0xFFFFFC00u, 0x9E380000u, Opcode::Convert,    DecodeFcvtzs},
    {0xFFFFFC00u, 0x1E380000u, Opcode::Convert,    DecodeFcvtzs},
    {0xFFFFFC00u, 0x9E780000u, Opcode::Convert,    DecodeFcvtzs},
    {0xFFFFFC00u, 0x1E780000u, Opcode::Convert,    DecodeFcvtzs},
    // FCVTZU Wd/Xd, Sn/Dn.
    {0xFFFFFC00u, 0x9E390000u, Opcode::Convert,    DecodeFcvtzu},
    {0xFFFFFC00u, 0x1E390000u, Opcode::Convert,    DecodeFcvtzu},
    {0xFFFFFC00u, 0x9E790000u, Opcode::Convert,    DecodeFcvtzu},
    {0xFFFFFC00u, 0x1E790000u, Opcode::Convert,    DecodeFcvtzu},
    // FCVTZS/FCVTZU Wd/Xd, Sn/Dn, #fbits (fixed-point, bits 23:16 = 0x18/0x19
    // plus bit22 for double source; immh:immb in bits15:10 is free).
    {0xFFFF0000u, 0x9E180000u, Opcode::Convert,    DecodeFcvtzsFixed},
    {0xFFFF0000u, 0x1E180000u, Opcode::Convert,    DecodeFcvtzsFixed},
    {0xFFFF0000u, 0x9E580000u, Opcode::Convert,    DecodeFcvtzsFixed},
    {0xFFFF0000u, 0x1E580000u, Opcode::Convert,    DecodeFcvtzsFixed},
    {0xFFFF0000u, 0x9E190000u, Opcode::Convert,    DecodeFcvtzuFixed},
    {0xFFFF0000u, 0x1E190000u, Opcode::Convert,    DecodeFcvtzuFixed},
    {0xFFFF0000u, 0x9E590000u, Opcode::Convert,    DecodeFcvtzuFixed},
    {0xFFFF0000u, 0x1E590000u, Opcode::Convert,    DecodeFcvtzuFixed},
    // SCVTF/UCVTF Sd/Dd, Wn/Xn, #fbits (fixed-point, bits 23:16 = 0x02/0x03
    // plus bit22 for double destination; immh:immb in bits15:10 is free).
    {0xFFFF0000u, 0x9E020000u, Opcode::Convert,    DecodeScvtfFixed},
    {0xFFFF0000u, 0x1E020000u, Opcode::Convert,    DecodeScvtfFixed},
    {0xFFFF0000u, 0x9E420000u, Opcode::Convert,    DecodeScvtfFixed},
    {0xFFFF0000u, 0x1E420000u, Opcode::Convert,    DecodeScvtfFixed},
    {0xFFFF0000u, 0x9E030000u, Opcode::Convert,    DecodeUcvtfFixed},
    {0xFFFF0000u, 0x1E030000u, Opcode::Convert,    DecodeUcvtfFixed},
    {0xFFFF0000u, 0x9E430000u, Opcode::Convert,    DecodeUcvtfFixed},
    {0xFFFF0000u, 0x1E430000u, Opcode::Convert,    DecodeUcvtfFixed},
    // SCVTF Sd/Dd, Wn/Xn (bit22 selects double destination).
    {0xFFFFFC00u, 0x9E220000u, Opcode::Convert,    DecodeScvtf},
    {0xFFFFFC00u, 0x1E220000u, Opcode::Convert,    DecodeScvtf},
    {0xFFFFFC00u, 0x9E620000u, Opcode::Convert,    DecodeScvtf},
    {0xFFFFFC00u, 0x1E620000u, Opcode::Convert,    DecodeScvtf},
    // UCVTF Sd/Dd, Wn/Xn.
    {0xFFFFFC00u, 0x9E230000u, Opcode::Convert,    DecodeUcvtf},
    {0xFFFFFC00u, 0x1E230000u, Opcode::Convert,    DecodeUcvtf},
    {0xFFFFFC00u, 0x9E630000u, Opcode::Convert,    DecodeUcvtf},
    {0xFFFFFC00u, 0x1E630000u, Opcode::Convert,    DecodeUcvtf},
    // UCVTF Sd, Sn (SIMD scalar, integer): unsigned S register -> F32.
    {0xFFFFFC00u, 0x7E21D800u, Opcode::UcvtfScalar, DecodeUcvtfScalar},
    // SVC #imm16: 1101 0100 000 imm16 00001. Distinct mask, no alias.
    {0xFFE0001Fu, 0xD4000001u, Opcode::Svc,        DecodeSvc},
    // LDP/STP 64-bit (bits 31-22 fixed) — placed before LDR/STR to avoid alias.
    {0xFFC00000u, 0xE8400000u, Opcode::Load,       DecodeLdp},
    {0xFFC00000u, 0xE8000000u, Opcode::Store,      DecodeStp},
    {0xFF000010u, 0x54000000u, Opcode::CondBranch, DecodeBCond},
    // LDR/STR register offset (mask 0x3FC00000) — distinct values from
    // the unsigned-offset variants, checked first.
    {0x3FC00000u, 0x38400000u, Opcode::Load,       DecodeLdrReg},
    {0x3FC00000u, 0x38000000u, Opcode::Store,      DecodeStrReg},
    {0x3FC00000u, 0x39400000u, Opcode::Load,       DecodeLdr},
    {0x3FC00000u, 0x39000000u, Opcode::Store,      DecodeStr},
    {0xFC000000u, 0x14000000u, Opcode::Branch,     DecodeB},
    {0xFC000000u, 0x94000000u, Opcode::Call,       DecodeBl},
    {0x7F000000u, 0x34000000u, Opcode::CondBranch, DecodeCbz},
    {0x7F000000u, 0x35000000u, Opcode::CondBranch, DecodeCbnz},
    // MOVK (0x7F800000 group).
    {0x7F800000u, 0x72800000u, Opcode::And,        DecodeMovk},
    {0x7F800000u, 0x11000000u, Opcode::Add,        DecodeAddImm},
    {0x7F800000u, 0x51000000u, Opcode::Sub,        DecodeSubImm},
    {0x7F800000u, 0x52800000u, Opcode::Add,        DecodeMovz},
    {0x7F800000u, 0x12800000u, Opcode::Not,        DecodeMovn},
    {0x7F800000u, 0x71000000u, Opcode::Sub,        DecodeCmpImm},
    {0x7F800000u, 0x53000000u, Opcode::Shl,        DecodeUbfm}, // LSL/LSR
    {0x7F800000u, 0x13000000u, Opcode::Sar,        DecodeSbfm}, // ASR
    // ADRP (bits 31, 28-24 fixed).
    {0x9F000000u, 0x90000000u, Opcode::Add,        DecodeAdrp},
    {0x7F200000u, 0x0B000000u, Opcode::Add,        DecodeAddReg},
    {0x7F200000u, 0x4B000000u, Opcode::Sub,        DecodeSubReg},
    {0x7F200000u, 0x0A000000u, Opcode::And,        DecodeAnd},
    {0x7F200000u, 0x2A000000u, Opcode::Or,         DecodeOrr},
    {0x7F200000u, 0x4A000000u, Opcode::Xor,        DecodeEor},
};

constexpr usize kDecodeTableSize =
    sizeof(kDecodeTable) / sizeof(kDecodeTable[0]);

// Per-module IRBuilder storage. The builder owns all constants and
// instructions referenced by the module, so it must outlive the module.
std::unordered_map<Module*, std::unique_ptr<IRBuilder>>& BuilderStore() {
    static std::unordered_map<Module*, std::unique_ptr<IRBuilder>> store;
    return store;
}

// Decode a single 32-bit instruction word and append the resulting IR
// instruction to |bb|. Returns false on unimplemented opcodes.
bool DecodeAndEmit(u32 word, u64 guest_addr, ConstantCache& cache, BasicBlock* bb) {
    for (usize i = 0; i < kDecodeTableSize; ++i) {
        const DecodeEntry& entry = kDecodeTable[i];
        if ((word & entry.mask) == entry.value) {
            return entry.handler(word, guest_addr, cache, bb);
        }
    }
    return false;
}

} // namespace

common::Result<std::unique_ptr<ir::Module>> Translate(
    common::span<const u8> code, const TranslateOptions& options) {
    auto module = std::make_unique<Module>();
    auto builder = std::make_unique<IRBuilder>();

    Function* fn = module->AddFunction();
    fn->set_guest_address(options.base_address);
    BasicBlock* bb = fn->AddBlock();

    // RC-PIPE-006: cache register and small-immediate constants for the
    // duration of this translation to avoid repeated heap allocations.
    ConstantCache cache;
    cache.builder = builder.get();

    const usize num_instrs = code.size() / 4;

    // RC-FP-002: ordinal of the first IR instruction emitted by each guest
    // word, used after decoding to resolve B.cond targets to IR ordinals.
    std::vector<size_t> word_first_ir;
    word_first_ir.reserve(num_instrs);

    for (usize i = 0; i < num_instrs; ++i) {
        const u8* p = code.data() + i * 4;
        u32 word = static_cast<u32>(p[0]) |
                   (static_cast<u32>(p[1]) << 8) |
                   (static_cast<u32>(p[2]) << 16) |
                   (static_cast<u32>(p[3]) << 24);

        u64 guest_addr = options.base_address + static_cast<u64>(i) * 4u;

        word_first_ir.push_back(bb->instructions().size());

        if (!DecodeAndEmit(word, guest_addr, cache, bb)) {
            if (!options.strict_decode) {
                static std::unordered_set<u32> seen_undef;
                if (seen_undef.size() < 300 && seen_undef.insert(word).second) {
                    std::fprintf(stderr, "[translator] undefined opcode 0x%08x at 0x%llx\n",
                                 static_cast<unsigned>(word),
                                 static_cast<unsigned long long>(guest_addr));
                }
            }
            if (options.strict_decode) {
                return common::Error{"unimplemented opcode: 0x" +
                                     std::to_string(word)};
            }
            bb->Append(builder->CreateInstruction(
                Opcode::Undefined, Type::Void(), {}));
        }
    }

    // Resolve branch targets that land inside this translation unit to the
    // ordinal of the first IR instruction of the target guest word, so codegen
    // can emit "goto glabel<ordinal>". Targets outside the unit cannot be
    // jumped to locally: an unconditional Branch becomes a TailCall and a
    // conditional branch becomes a CondTailCall to the guest address.
    const u64 code_size = static_cast<u64>(code.size());
    auto target_word_index = [&](u64 addr, u64& index) -> bool {
        if (addr < options.base_address) return false;
        const u64 rel = addr - options.base_address;
        if (rel >= code_size || (rel % 4u) != 0u) return false;
        index = rel / 4u;
        return index < word_first_ir.size();
    };
    for (Instruction* instr : bb->instructions()) {
        // RC-FIX-002: unconditional B is Branch with one U64 target operand.
        if (instr->opcode() == Opcode::Branch) {
            auto& ops = instr->operands();
            if (ops.size() != 1) continue;
            auto* tgt_c = dynamic_cast<Constant*>(ops[0]);
            if (!tgt_c || tgt_c->type().id != TypeId::U64) continue;
            u64 target_word = 0;
            if (!target_word_index(tgt_c->value(), target_word)) {
                instr->set_opcode(Opcode::TailCall);
                continue;
            }
            size_t ir_ordinal = word_first_ir[static_cast<size_t>(target_word)];
            ops[0] = builder->CreateConstant(static_cast<u64>(ir_ordinal),
                                             Type::U64());
            continue;
        }
        if (instr->opcode() != Opcode::CondBranch) continue;
        auto& ops = instr->operands();
        if (ops.size() != 2 && ops.size() != 3 && ops.size() != 4) continue;
        auto* cond_c = dynamic_cast<Constant*>(ops[0]);
        auto* tgt_c = dynamic_cast<Constant*>(ops[1]);
        if (!cond_c || !tgt_c) continue;
        if (cond_c->type().id != TypeId::U32) continue;
        u64 target_word = 0;
        if (!target_word_index(tgt_c->value(), target_word)) {
            instr->set_opcode(Opcode::CondTailCall);
            continue;
        }
        size_t ir_ordinal = word_first_ir[static_cast<size_t>(target_word)];
        ops[1] = builder->CreateConstant(static_cast<u64>(ir_ordinal),
                                         Type::U64());
    }

    // A slice that ends without an unconditional terminator falls through to
    // the next split slice (all split points are registered functions).
    if (options.fallthrough_address != 0) {
        bb->Append(builder->CreateInstruction(
            Opcode::TailCall, Type::Void(),
            {builder->CreateConstant(options.fallthrough_address, Type::U64())}));
    }

    Module* raw = module.get();
    BuilderStore()[raw] = std::move(builder);
    return module;
}

void ReleaseModuleBuilder(ir::Module* module) {
    if (module == nullptr) return;
    BuilderStore().erase(module);
}

} // namespace sr::translator
