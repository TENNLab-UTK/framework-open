// Select the JIT backend from the architecture we're being compiled for
#if defined(__x86_64__)
#define X86
#elif defined(__aarch64__)
#define ARM
#elif defined(__riscv) && (__riscv_xlen == 64)
#define RISCV
#else
#error "crisp: unsupported architecture (supported: x86-64, aarch64, riscv64)"
#endif

#include "crisp.hpp"
#include "framework.hpp"
#include "utils/json_helpers.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__riscv) && defined(__linux__)
#include <sys/auxv.h>
#endif
#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

typedef std::runtime_error SRE;
using namespace std;

size_t fp_to_int_pun(double val) {
    // memcpy instead of a pointer cast, the cast breaks strict aliasing and
    // gcc is free to (and at -O3 does) read garbage
    uint64_t ret;
    memcpy(&ret, &val, sizeof(ret));
    return ret;
}

uint8_t* jit_write_8(uint8_t* jitcode, uint8_t instruction) {
    *(uint8_t*)jitcode = instruction;
    return jitcode + 1;
}

uint8_t* jit_write_16(uint8_t* jitcode, uint16_t instruction) {
    *(uint16_t*)jitcode = instruction;
    return jitcode + 2;
}

uint8_t* jit_write_32(uint8_t* jitcode, uint32_t instruction) {
    *(uint32_t*)jitcode = instruction;
    return jitcode + 4;
}

#ifdef RISCV
enum Register {
    zero = 0,
    ra,
    sp,
    gp,
    tp,
    t0,
    t1,
    t2,
    s0,
    s1,
    a0,
    a1,
    a2,
    a3,
    a4,
    a5,
    a6,
    a7,
    s2,
    s3,
    s4,
    s5,
    s6,
    s7,
    s8,
    s9,
    s10,
    s11,
    t3,
    t4,
    t5,
    t6,
    ft0 = zero,
    ft1,
    ft2,
    ft3,
    ft4,
    ft5,
    ft6,
    ft7,
    fs0,
    fs1,
    fa0,
    fa1,
    fa2,
    fa3,
    fa4,
    fa5,
    fa6,
    fa7,
    fs2,
    fs3,
    fs4,
    fs5,
    fs6,
    fs7,
    fs8,
    fs9,
    fs10,
    fs11,
    ft8,
    ft9,
    ft10,
    ft11
};

constexpr uint32_t jit_itype(uint8_t opcode, uint8_t funct3, Register rd,
                             Register rs1, uint16_t imm) {
    return (uint32_t)(((imm & 0xFFF) << 20) | ((rs1 & 0x1F) << 15) |
                      ((funct3 & 0x7) << 12) | ((rd & 0x1F) << 7) |
                      ((opcode & 0x7F)));
}

const uint8_t jit_addi_opcode = 0x13;
const uint8_t jit_addi_funct3 = 0x0;
constexpr uint32_t jit_addi(Register rd, Register rs1, uint16_t imm) {
    return jit_itype(jit_addi_opcode, jit_addi_funct3, rd, rs1, imm);
}

static_assert(jit_addi(t0, t0, 1) == 0x00128293);

const uint8_t jit_addiw_opcode = 0x1b;
const uint8_t jit_addiw_funct3 = 0x0;
constexpr uint32_t jit_addiw(Register rd, Register rs1, uint16_t imm) {
    return jit_itype(jit_addiw_opcode, jit_addiw_funct3, rd, rs1, imm);
}

static_assert(jit_addiw(t0, t1, 72) == 0x0483029b);

const uint8_t jit_andi_opcode = 0x13;
const uint8_t jit_andi_funct3 = 0x7;
constexpr uint32_t jit_andi(Register rd, Register rs1, uint16_t imm) {
    return jit_itype(jit_andi_opcode, jit_andi_funct3, rd, rs1, imm);
}

static_assert(jit_andi(a0, a6, 127) == 0x07f87513);

const uint8_t jit_slli_opcode = 0x13;
const uint8_t jit_slli_funct3 = 0x1;
constexpr uint32_t jit_slli(Register rd, Register rs1, uint16_t imm) {
    return jit_itype(jit_slli_opcode, jit_slli_funct3, rd, rs1, imm);
}

static_assert(jit_slli(a1, a1, 3) == 0x00359593,
              "jit_slli does not match expected output");

const uint8_t jit_slti_opcode = 0x13;
const uint8_t jit_slti_funct3 = 0x2;
constexpr uint32_t jit_slti(Register rd, Register rs1, uint16_t imm) {
    return jit_itype(jit_slti_opcode, jit_slti_funct3, rd, rs1, imm);
}

static_assert(jit_slti(a7, t0, 72) == 0x0482a893,
              "jit_slti does not match expected output");

constexpr uint32_t jit_btype(uint8_t opcode, uint8_t funct3, Register rs1,
                             Register rs2, int16_t offset) {
    return (uint32_t)((((offset >> 12) & 0x1) << 31) |
                      (((offset >> 5) & 0x1F) << 25) | ((rs2 & 0x1F) << 20) |
                      ((rs1 & 0x1F) << 15) | ((funct3 & 0x7) << 12) |
                      (((offset >> 1) & 0xF) << 8) |
                      (((offset >> 11) & 0x1) << 7) | ((opcode & 0x7F)));
}

const uint8_t jit_bge_opcode = 0x63;
const uint8_t jit_bge_funct3 = 0x5;
constexpr uint32_t jit_bge(Register rs1, Register rs2, int16_t offset) {
    return jit_btype(jit_bge_opcode, jit_bge_funct3, rs1, rs2, offset);
}

static_assert(jit_bge(t0, t1, 44) == 0x0262d663,
              "jit_bge does not match expected output");

const uint8_t jit_blt_opcode = 0x63;
const uint8_t jit_blt_funct3 = 0x4;
constexpr uint32_t jit_blt(Register rs1, Register rs2, int16_t offset) {
    return jit_btype(jit_blt_opcode, jit_blt_funct3, rs1, rs2, offset);
}

static_assert(jit_blt(a0, a1, 42) == 0x02b54563,
              "jit_blt does not match expected output");

constexpr uint32_t jit_jtype(uint8_t opcode, uint8_t rd, int32_t offset) {
    return (uint32_t)((((offset >> 20) & 0x1) << 31) |
                      (((offset >> 1) & 0x3FF) << 21) |
                      (((offset >> 11) & 0x1) << 20) |
                      (((offset >> 12) & 0xFF) << 12) | ((rd & 0x1F) << 7) |
                      (opcode & 0x7F));
}

const uint8_t jit_j_opcode = 0x6F;
constexpr uint32_t jit_j(int32_t offset) {
    return jit_jtype(jit_j_opcode, zero, offset);
}

static_assert(jit_j(44) == 0x02c0006f, "jit_j does not match expected output");
static_assert(jit_j(-44) == 0xfd5ff06f, "jit_j does not match expected output");
static_assert(jit_j(524000) == 0x6e17f06f,
              "jit_j does not match expected output");

constexpr uint32_t jit_rtype(uint8_t opcode, uint8_t funct7, uint8_t funct3,
                             Register rd, Register rs1, Register rs2) {
    return (uint32_t)(((funct7 & 0x7F) << 25) | ((rs2 & 0x1F) << 20) |
                      ((rs1 & 0x1F) << 15) | ((funct3 & 0x7) << 12) |
                      ((rd & 0x1F) << 7) | (opcode & 0x7F));
}

const uint8_t jit_mul_opcode = 0x33;
const uint8_t jit_mul_funct7 = 0x1;
const uint8_t jit_mul_funct3 = 0x0;
constexpr uint32_t jit_mul(Register rd, Register rs1, Register rs2) {
    return jit_rtype(jit_mul_opcode, jit_mul_funct7, jit_mul_funct3, rd, rs1,
                     rs2);
}

static_assert(jit_mul(a0, a1, a2) == 0x02c58533,
              "jit_mul does not match expected output");

constexpr uint32_t jit_utype(uint8_t opcode, Register rd, int32_t imm) {
    return (uint32_t)(((imm & 0xFFFFF) << 12) | ((rd & 0x1F) << 7) |
                      (opcode & 0x7F));
}

const uint8_t jit_lui_opcode = 0x37;
constexpr uint32_t jit_lui(Register rd, int32_t imm) {
    return jit_utype(jit_lui_opcode, rd, imm);
}

static_assert(jit_lui(t6, 43) == 0x0002bfb7,
              "jit_lui does not match expected output");

const uint8_t jit_auipc_opcode = 0x17;
constexpr uint32_t jit_auipc(Register rd, int32_t imm) {
    return jit_utype(jit_auipc_opcode, rd, imm);
}

static_assert(jit_auipc(t0, 0x12345) == 0x12345297,
              "jit_auipc does not match expected output");

const uint8_t jit_jalr_opcode = 0x67;
const uint8_t jit_jalr_funct3 = 0x0;
constexpr uint32_t jit_jalr(Register rd, Register rs1, uint16_t imm) {
    return jit_itype(jit_jalr_opcode, jit_jalr_funct3, rd, rs1, imm);
}

static_assert(jit_jalr(zero, t0, -12) == 0xff428067,
              "jit_jalr does not match expected output");

// j only reaches +-1MiB, which the unrolled per-neuron code of a big network
// easily exceeds. auipc+jalr reaches +-2GiB. offset is relative to the auipc.
void jit_far_j(int32_t offset, Register tmp, uint32_t* instruction_cache) {
    int32_t hi = (offset + 0x800) >> 12;
    int32_t lo = offset - (hi << 12);
    instruction_cache[0] = jit_auipc(tmp, hi);
    instruction_cache[1] = jit_jalr(zero, tmp, lo);
}

constexpr uint32_t jit_fptype(uint8_t opcode, uint8_t funct5, uint8_t fmt,
                              uint8_t rm, Register rd, Register rs1,
                              Register rs2) {
    return (uint32_t)(((funct5 & 0x1F) << 27) | ((fmt & 0x3) << 25) |
                      ((rs2 & 0x1F) << 20) | ((rs1 & 0x1F) << 15) |
                      ((rm & 0x7) << 12) | ((rd & 0x1F) << 7) |
                      (opcode & 0x7F));
}

const uint8_t jit_fmv_d_x_opcode = 0x53;
const uint8_t jit_fmv_d_x_funct5 = 0x1E;
const uint8_t jit_fmv_d_x_fmt = 0x1;
const Register jit_fmv_d_x_rs2 = ft0;
const uint8_t jit_fmv_d_x_rm = 0x0;
constexpr uint32_t jit_fmv_d_x(Register rd, Register rs1) {
    return jit_fptype(jit_fmv_d_x_opcode, jit_fmv_d_x_funct5, jit_fmv_d_x_fmt,
                      jit_fmv_d_x_rm, rd, rs1, jit_fmv_d_x_rs2);
}

static_assert(jit_fmv_d_x(ft7, a6) == 0xF20803d3,
              "jit_fmv_d_x does not match expected output");

// Sign extend the low 12 bits of a value (what addi/addiw do to their imm)
constexpr int64_t sext12(uint64_t v) {
    return (int64_t)((v & 0xFFF) ^ 0x800) - 0x800;
}

void jit_li(uint64_t imm, Register rd, uint32_t* instruction_cache,
            uint8_t* cache_len) {
    if ((int64_t)imm >= -(1 << 11) && (int64_t)imm < (1 << 11)) {
        instruction_cache[0] = jit_addi(rd, zero, imm);
        *cache_len = 1;
    } else if ((int64_t)imm >= INT32_MIN && (int64_t)imm <= INT32_MAX) {
        // 32-bit values (row offsets, thresholds, ...) only need lui+addiw.
        // addiw sign extends its 12-bit immediate, so round the upper part up
        // to compensate, and addiw wraps/sign extends the 32-bit result.
        int64_t lo = sext12(imm);
        uint32_t hi = (((int64_t)imm - lo) >> 12) & 0xFFFFF;
        instruction_cache[0] = jit_lui(rd, hi);
        *cache_len = 1;
        if (lo != 0) {
            instruction_cache[1] = jit_addiw(rd, rd, lo);
            *cache_len = 2;
        }
    } else {
        // imm = (top32 << 32) + (c1 << 20) + (c2 << 8) + c3
        //
        // addi sign extends its 12-bit immediate, so whenever a chunk has its
        // top bit set it really subtracts. Peel chunks off from the bottom
        // and borrow from the chunk above to compensate.
        uint64_t c3 = imm & 0xFF; // only 8 bits, never negative
        uint64_t rest = imm >> 8;
        int64_t c2 = sext12(rest);
        rest = (rest - c2) >> 12;
        int64_t c1 = sext12(rest);
        rest = (rest - c1) >> 12;

        // Top 32 bits are built with lui+addiw, same borrow trick
        int64_t top_lo = sext12(rest);
        uint32_t top_hi = ((rest - top_lo) >> 12) & 0xFFFFF;

        instruction_cache[0] = jit_lui(rd, top_hi);
        instruction_cache[1] = jit_addiw(rd, rd, top_lo);
        instruction_cache[2] = jit_slli(rd, rd, 12);
        instruction_cache[3] = jit_addi(rd, rd, c1);
        instruction_cache[4] = jit_slli(rd, rd, 12);
        instruction_cache[5] = jit_addi(rd, rd, c2);
        instruction_cache[6] = jit_slli(rd, rd, 8);
        instruction_cache[7] = jit_addi(rd, rd, c3);
        *cache_len = 8;
    }
}

void jit_fli(double imm, Register int_temp, Register float_dest,
             uint32_t* instruction_cache, uint8_t* cache_len) {
    if (fp_to_int_pun(imm) == 0) {
        instruction_cache[0] =
            jit_fmv_d_x(float_dest, static_cast<Register>(0));
        *cache_len = 1;
    } else {
        jit_li(fp_to_int_pun(imm), int_temp, instruction_cache, cache_len);
        instruction_cache[*cache_len] = jit_fmv_d_x(float_dest, int_temp);
        *cache_len += 1;
    }
}

const uint8_t jit_add_opcode = 0x33;
const uint8_t jit_add_funct7 = 0x0;
const uint8_t jit_add_funct3 = 0x0;
constexpr uint32_t jit_add(Register rd, Register rs1, Register rs2) {
    return jit_rtype(jit_add_opcode, jit_add_funct7, jit_add_funct3, rd, rs1,
                     rs2);
}

static_assert(jit_add(t0, t4, t5) == 0x01ee82b3,
              "jit_add does not match expected output");

// rd = rs1 + imm. A single addi when imm fits in 12 bits, otherwise imm is
// built in tmp with jit_li and added with a register add.
void jit_addi_large(Register rd, Register rs1, int64_t imm, Register tmp,
                    uint32_t* instruction_cache, uint8_t* cache_len) {
    if (imm >= -(1 << 11) && imm < (1 << 11)) {
        instruction_cache[0] = jit_addi(rd, rs1, imm);
        *cache_len = 1;
    } else {
        jit_li(imm, tmp, instruction_cache, cache_len);
        instruction_cache[*cache_len] = jit_add(rd, rs1, tmp);
        *cache_len += 1;
    }
}

const uint8_t jit_and_opcode = 0x33;
const uint8_t jit_and_funct7 = 0x0;
const uint8_t jit_and_funct3 = 0x7;
constexpr uint32_t jit_and(Register rd, Register rs1, Register rs2) {
    return jit_rtype(jit_and_opcode, jit_and_funct7, jit_and_funct3, rd, rs1,
                     rs2);
}

static_assert(jit_and(t0, t0, a4) == 0x00e2f2b3,
              "jit_and does not match expected output");

constexpr uint32_t jit_stype(uint8_t opcode, uint8_t funct3, Register rs1,
                             Register rs2, int16_t imm) {
    return (uint32_t)((((imm >> 5) & 0x7F) << 25) | ((rs2 & 0x1F) << 20) |
                      ((rs1 & 0x1F) << 15) | ((funct3 & 0x7) << 12) |
                      ((imm & 0x1F) << 7) | (opcode & 0x7F));
}

// Loads/stores with a signed 12-bit offset, rd/rs2 = data, rs1 = base
constexpr uint32_t jit_lh(Register rd, Register rs1, int16_t imm) {
    return jit_itype(0x03, 0x1, rd, rs1, imm);
}
constexpr uint32_t jit_sh(Register rs2, Register rs1, int16_t imm) {
    return jit_stype(0x23, 0x1, rs1, rs2, imm);
}
constexpr uint32_t jit_fld(Register rd, Register rs1, int16_t imm) {
    return jit_itype(0x07, 0x3, rd, rs1, imm);
}
constexpr uint32_t jit_fsd(Register rs2, Register rs1, int16_t imm) {
    return jit_stype(0x27, 0x3, rs1, rs2, imm);
}

static_assert(jit_lh(t1, t6, -2048) == 0x800f9303,
              "jit_lh does not match expected output");
static_assert(jit_sh(t1, t4, 2047) == 0x7e6e9fa3,
              "jit_sh does not match expected output");
static_assert(jit_fld(ft0, t0, 1000) == 0x3e82b007,
              "jit_fld does not match expected output");
static_assert(jit_fsd(ft1, t6, -8) == 0xfe1fbc27,
              "jit_fsd does not match expected output");
constexpr uint32_t jit_ld(Register rd, Register rs1, int16_t imm) {
    return jit_itype(0x03, 0x3, rd, rs1, imm);
}
constexpr uint32_t jit_sd(Register rs2, Register rs1, int16_t imm) {
    return jit_stype(0x23, 0x3, rs1, rs2, imm);
}
static_assert(jit_ld(t1, s2, 2040) == 0x7f893303, "jit_ld");
static_assert(jit_sd(t1, s2, -8) == 0xfe693c23, "jit_sd");
static_assert(jit_lh(a7, t6, -2048) == 0x800f9883, "jit_lh");
static_assert(jit_ld(a7, s6, 2040) == 0x7f8b3883, "jit_ld");
static_assert(jit_fld(fa7, t6, 8) == 0x008fb887, "jit_fld");

// czero.eqz rd, rs1, rs2: rd = rs2 == 0 ? 0 : rs1 / czero.nez: rs2 != 0 ? 0 :
// rs1
constexpr uint32_t jit_czero_eqz(Register rd, Register rs1, Register rs2) {
    return jit_rtype(0x33, 0x07, 0x5, rd, rs1, rs2);
}
constexpr uint32_t jit_czero_nez(Register rd, Register rs1, Register rs2) {
    return jit_rtype(0x33, 0x07, 0x7, rd, rs1, rs2);
}
constexpr uint32_t jit_or(Register rd, Register rs1, Register rs2) {
    return jit_rtype(0x33, 0x00, 0x6, rd, rs1, rs2);
}
constexpr uint32_t jit_sub(Register rd, Register rs1, Register rs2) {
    return jit_rtype(0x33, 0x20, 0x0, rd, rs1, rs2);
}
// snez rd, rs = sltu rd, zero, rs
constexpr uint32_t jit_snez(Register rd, Register rs) {
    return jit_rtype(0x33, 0x00, 0x3, rd, zero, rs);
}
// fmadd.d rd, rs1, rs2, rs3: rd = rs1 * rs2 + rs3 (dynamic rounding)
constexpr uint32_t jit_fmadd_d(Register rd, Register rs1, Register rs2,
                               Register rs3) {
    return 0x02007043 | (rs3 << 27) | (rs2 << 20) | (rs1 << 15) | (rd << 7);
}
static_assert(jit_czero_eqz(t3, a1, a7) == 0x0f15de33, "czero.eqz");
static_assert(jit_czero_nez(t2, t1, a7) == 0x0f1373b3, "czero.nez");
static_assert(jit_or(t1, t2, t3) == 0x01c3e333, "or");
static_assert(jit_sub(t1, t1, a7) == 0x41130333, "sub");
static_assert(jit_snez(t2, t2) == 0x007033b3, "snez");
static_assert(jit_and(t3, s6, a7) == 0x011b7e33, "and");
static_assert(jit_fmadd_d(ft0, fa0, fa7, ft0) == 0x03157043, "fmadd.d");
static_assert(jit_fmadd_d(ft0, ft11, fa7, ft0) == 0x031ff043, "fmadd.d");

// RVV. Vector registers are plain numbers; with LMUL=4 the groups are
// v0 (also the mask register), v4, v8, ... v28.
// vtype: SEW (e16 = 1, e64 = 3), LMUL (m4 = 2), tail/mask agnostic
constexpr uint32_t rv_vtype(uint32_t sew, uint32_t lmul) {
    return 0xc0 | (sew << 3) | lmul;
}
// vsetvli zero, rs1, vtype
constexpr uint32_t jit_vsetvli(Register rs1, uint32_t vtype) {
    return 0x57 | (0x7 << 12) | (rs1 << 15) | (vtype << 20);
}
// vle16.v / vle64.v vd, (rs1) and vse16.v / vse64.v vs3, (rs1)
constexpr uint32_t jit_vle(uint32_t vd, Register rs1, bool e64) {
    return 0x02000007 | (vd << 7) | ((e64 ? 7u : 5u) << 12) | (rs1 << 15);
}
constexpr uint32_t jit_vse(uint32_t vs3, Register rs1, bool e64) {
    return 0x02000027 | (vs3 << 7) | ((e64 ? 7u : 5u) << 12) | (rs1 << 15);
}
// OP-V arithmetic: funct6 | vm | vs2 | vs1/rs1/fs1/imm5 | funct3 | vd
enum { OPIVV = 0, OPFVV = 1, OPIVI = 3, OPIVX = 4, OPFVF = 5 };
constexpr uint32_t jit_vop(uint32_t funct6, bool vm, uint32_t vs2,
                           uint32_t src1, uint32_t funct3, uint32_t vd) {
    return 0x57 | (vd << 7) | (funct3 << 12) | ((src1 & 0x1f) << 15) |
           (vs2 << 20) | ((uint32_t)vm << 25) | (funct6 << 26);
}
static_assert(jit_vsetvli(t0, rv_vtype(1, 2)) == 0x0ca2f057, "vsetvli");
static_assert(jit_vsetvli(t0, rv_vtype(3, 2)) == 0x0da2f057, "vsetvli");
static_assert(jit_vle(4, t0, false) == 0x0202d207, "vle16");
static_assert(jit_vse(12, t1, false) == 0x02035627, "vse16");
static_assert(jit_vle(8, t2, true) == 0x0203f407, "vle64");
static_assert(jit_vse(28, t0, true) == 0x0202fe27, "vse64");
static_assert(jit_vop(0x07, 1, 4, s5, OPIVX, 4) == 0x1e4ac257, "vmax.vx");
static_assert(jit_vop(0x06, 1, 4, ft3, OPFVF, 4) == 0x1a41d257, "vfmax.vf");
static_assert(jit_vop(0x1d, 1, 8, 4, OPIVV, 0) == 0x76820057, "vmsle.vv");
static_assert(jit_vop(0x1b, 1, 8, 4, OPIVV, 0) == 0x6e820057, "vmslt.vv");
static_assert(jit_vop(0x19, 1, 8, 4, OPFVV, 0) == 0x66821057, "vmfle.vv");
static_assert(jit_vop(0x1b, 1, 8, 4, OPFVV, 0) == 0x6e821057, "vmflt.vv");
static_assert(jit_vop(0x17, 0, 4, 0, OPIVI, 12) == 0x5c403657, "vmerge.vim");
static_assert(jit_vop(0x17, 0, 28, 0x1f, OPIVI, 12) == 0x5dcfb657,
              "vmerge.vim");
static_assert(jit_vop(0x17, 0, 28, fa6, OPFVF, 12) == 0x5dc85657,
              "vfmerge.vfm");
static_assert(jit_vop(0x09, 1, 12, 16, OPIVV, 12) == 0x26c80657, "vand.vv");
static_assert(jit_vop(0x00, 1, 8, 12, OPIVV, 8) == 0x02860457, "vadd.vv");
static_assert(jit_vop(0x00, 1, 8, 12, OPFVV, 8) == 0x02861457, "vfadd.vv");
static_assert(jit_vop(0x17, 1, 0, 0, OPIVI, 28) == 0x5e003e57, "vmv.v.i");

// Bytes in one vector register (VLEN / 8), 0 when the CPU (or kernel)
// doesn't support the V extension
static size_t rvv_vlenb() {
#if defined(__riscv) && defined(__linux__)
    if (!(getauxval(AT_HWCAP) & (1UL << ('V' - 'A')))) {
        return 0;
    }
    register long r asm("a0");
    asm volatile(".word 0xc2202573" : "=r"(r)); // csrr a0, vlenb
    return (size_t)r;
#else
    return 0;
#endif
}
#endif

#ifdef ARM
enum Register {
    x0 = 0,
    x1,
    x2,
    x3,
    x4,
    x5,
    x6,
    x7,
    x8,
    x9,
    x10,
    x11,
    x12,
    x13,
    x14,
    x15,
    x16,
    x17,
    x18,
    x19,
    x20,
    x21,
    x22,
    x23,
    x24,
    x25,
    x26,
    x27,
    x28,
    x29,
    x30,
    xzr,
    v0 = 0,
    v1,
    v2,
    v3,
    v4,
    v5,
    v6,
    v7,
    v8,
    v9,
    v10,
    v11,
    v12,
    v13,
    v14,
    v15,
    v16,
    v17,
    v18,
    v19,
    v20,
    v21,
    v22,
    v23,
    v24,
    v25,
    v26,
    v27,
    v28,
    v29,
    v30,
    v31,
};

const uint8_t sf = 1;

const uint8_t b_ident = 0x5;
constexpr uint32_t jit_b(int32_t offset) {
    return (uint32_t)(((b_ident & 0x7) << 26) | ((offset >> 2) & 0x3FFFFFF));
}
static_assert(jit_b(12) == 0x14000003, "jit_b does not match expected "
                                       "output");
static_assert(jit_b(-8) == 0x17fffffe, "jit_b does not match expected output");

const uint8_t movz_opc = 0x2;
const uint8_t movz_ident = 0x25;
constexpr uint32_t jit_movz(Register rd, uint16_t imm) {
    return (uint32_t)(((sf & 0x1) << 31) | ((movz_opc & 0x3) << 29) |
                      ((movz_ident & 0x3F) << 23) | ((imm & 0xFFFF) << 5) |
                      (rd & 0x1F));
}
static_assert(jit_movz(x0, 0xFFFF) == 0xd29fffe0,
              "jit_movz does not match expected output");
static_assert(jit_movz(x13, 0xFF) == 0xd2801fed,
              "jit_movz does not match expected output");

const uint8_t movk_opc = 0x3;
const uint8_t movk_ident = 0x25;
constexpr uint32_t jit_movk(Register rd, uint16_t imm, uint8_t shift) {
    return (uint32_t)(((sf & 0x1) << 31) | ((movk_opc & 0x3) << 29) |
                      ((movk_ident & 0x3F) << 23) | ((shift & 0x3) << 21) |
                      ((imm & 0xFFFF) << 5) | (rd & 0x1F));
}
static_assert(jit_movk(x0, 0xFFFF, 1) == 0xf2bfffe0,
              "jit_movz does not match expected output");

// Only does double to signed int32
const uint8_t fcvtzs_ident = 0x1E;
const uint8_t fcvtzs_ftype = 0x1;
const uint8_t fcvtzs_single = 0x1;
const uint8_t fcvtzs_rmode = 0x3;
const uint8_t fcvtzs_opcode = 0x0;
constexpr uint32_t jit_fcvtzs(Register rd, Register rn) {
    return (
        uint32_t)(((fcvtzs_ident & 0x1F) << 24) | ((fcvtzs_ftype & 0x3) << 22) |
                  ((fcvtzs_single & 0x1) << 21) | ((fcvtzs_rmode & 0x3) << 19) |
                  ((fcvtzs_opcode & 0x7) << 16) | ((rn & 0x1F) << 5) |
                  (rd & 0x1F));
}
static_assert(jit_fcvtzs(x7, v3) == 0x1e780067,
              "jit_fcvtzs does not match expected output");
static_assert(jit_fcvtzs(x3, v0) == 0x1e780003,
              "jit_fcvtzs does not match expected output");

const uint8_t fmov_ident = 0x1E;
const uint8_t fmov_ftype = 0x1;
const uint8_t fmov_mid = 0x13;
const uint8_t fmov_opc = 0x2;
const uint8_t fmov_low = 0x10;
constexpr uint32_t jit_fmov(Register rd, Register rn) {
    return (uint32_t)((1 << 31) | ((fmov_ident & 0x1F) << 24) |
                      ((fmov_ftype & 0x3) << 22) | ((fmov_mid & 0x1F) << 17) |
                      ((fmov_opc & 0x3) << 15) | ((fmov_low & 0x1F) << 18) |
                      ((rn & 0x1F) << 5) | (rd & 0x1F));
}
static_assert(jit_fmov(v0, x0) == 0x9e670000,
              "jit_fmov does not match expected output");
static_assert(jit_fmov(v13, x17) == 0x9e67022d,
              "jit_fmov does not match expected output");

constexpr uint32_t jit_movn(Register rd, int16_t imm) {
    return (uint32_t)((0b100100101 << 23) | ((imm & 0xFFFF) << 5) |
                      (rd & 0x1F));
}
static_assert(jit_movn(x13, 1) == 0x9280002d);

// movz/movn with the 16-bit immediate placed at halfword hw
constexpr uint32_t jit_movz_hw(Register rd, uint16_t imm, uint8_t hw) {
    return 0xd2800000 | ((hw & 0x3) << 21) | ((imm & 0xFFFF) << 5) |
           (rd & 0x1F);
}
constexpr uint32_t jit_movn_hw(Register rd, uint16_t imm, uint8_t hw) {
    return 0x92800000 | ((hw & 0x3) << 21) | ((imm & 0xFFFF) << 5) |
           (rd & 0x1F);
}
static_assert(jit_movz_hw(x9, 0x1234, 1) == 0xd2a24689,
              "jit_movz_hw does not match expected output");
static_assert(jit_movn_hw(x9, 0x1234, 1) == 0x92a24689,
              "jit_movn_hw does not match expected output");
static_assert(jit_movk(x9, 0xFFFF, 2) == 0xf2dfffe9,
              "jit_movk does not match expected output");

// Only emits the halfwords that need it: start from movz (all zeros) or movn
// (all ones), whichever leaves fewer halfwords to patch with movk. Small
// values and row offsets take 1 or 2 instructions instead of 4.
void jit_li(uint64_t imm, Register rd, uint32_t* instruction_cache,
            uint8_t* cache_len) {
    uint16_t h[4];
    int zeros = 0, ones = 0;
    for (int i = 0; i < 4; i++) {
        h[i] = (imm >> (16 * i)) & 0xFFFF;
        zeros += h[i] == 0;
        ones += h[i] == 0xFFFF;
    }
    bool inverted = ones > zeros;
    uint16_t fill = inverted ? 0xFFFF : 0;

    *cache_len = 0;
    for (int i = 0; i < 4; i++) {
        if (h[i] == fill) {
            continue;
        }
        if (*cache_len == 0) {
            instruction_cache[(*cache_len)++] =
                inverted ? jit_movn_hw(rd, ~h[i], i) : jit_movz_hw(rd, h[i], i);
        } else {
            instruction_cache[(*cache_len)++] = jit_movk(rd, h[i], i);
        }
    }
    if (*cache_len == 0) { // 0 or -1
        instruction_cache[(*cache_len)++] =
            inverted ? jit_movn_hw(rd, 0, 0) : jit_movz_hw(rd, 0, 0);
    }
}

void jit_fli(double imm, Register rd, Register tmp, uint32_t* instruction_cache,
             uint8_t* cache_len) {
    uint64_t literal = fp_to_int_pun(imm);
    if (imm == 0) {
        instruction_cache[0] =
            jit_fmov(rd, static_cast<Register>(31)); // xzr is 31
        *cache_len = 1;
    } else if (imm == -0.5) {
        instruction_cache[0] = 0x1e7c1000 | (rd & 0x1F);
        *cache_len = 1;
    } else if (imm == -1.0) {
        instruction_cache[0] = 0x1e7e1000 | (rd & 0x1F);
        *cache_len = 1;
    } else {
        jit_li(literal, tmp, instruction_cache, cache_len);
        instruction_cache[(*cache_len)++] = jit_fmov(rd, tmp);
    }
}

// Loads/stores of a charge cell. The _imm forms take an unsigned 12-bit
// offset that the hardware scales by the access size, the _reg forms add an
// unscaled index register. rt = data, rn = base.
const uint32_t ldrsh_imm = 0x79c00000; // ldrsh wt, [xn, #imm]
const uint32_t strh_imm = 0x79000000;  // strh wt, [xn, #imm]
const uint32_t ldr_d_imm = 0xfd400000; // ldr dt, [xn, #imm]
const uint32_t str_d_imm = 0xfd000000; // str dt, [xn, #imm]
const uint32_t ldrsh_reg = 0x78e06800; // ldrsh wt, [xn, xm]
const uint32_t strh_reg = 0x78206800;  // strh wt, [xn, xm]
const uint32_t ldr_d_reg = 0xfc606800; // ldr dt, [xn, xm]
const uint32_t str_d_reg = 0xfc206800; // str dt, [xn, xm]
constexpr uint32_t jit_ldst_imm(uint32_t op, Register rt, Register rn,
                                uint32_t scaled_imm) {
    return op | ((scaled_imm & 0xFFF) << 10) | ((rn & 0x1F) << 5) | (rt & 0x1F);
}
constexpr uint32_t jit_ldst_reg(uint32_t op, Register rt, Register rn,
                                Register rm) {
    return op | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rt & 0x1F);
}
static_assert(jit_ldst_imm(ldrsh_imm, x13, x17, 4095) == 0x79fffe2d,
              "jit_ldst_imm does not match expected output");
static_assert(jit_ldst_imm(strh_imm, x13, x17, 4095) == 0x793ffe2d,
              "jit_ldst_imm does not match expected output");
static_assert(jit_ldst_imm(ldr_d_imm, v0, x9, 4095) == 0xfd7ffd20,
              "jit_ldst_imm does not match expected output");
static_assert(jit_ldst_imm(str_d_imm, v0, x9, 1) == 0xfd000520,
              "jit_ldst_imm does not match expected output");
static_assert(jit_ldst_reg(ldrsh_reg, x13, x9, x10) == 0x78ea692d,
              "jit_ldst_reg does not match expected output");
static_assert(jit_ldst_reg(strh_reg, x13, x9, x10) == 0x782a692d,
              "jit_ldst_reg does not match expected output");
static_assert(jit_ldst_reg(ldr_d_reg, v0, x9, x10) == 0xfc6a6920,
              "jit_ldst_reg does not match expected output");
static_assert(jit_ldst_reg(str_d_reg, v0, x9, x10) == 0xfc2a6920,
              "jit_ldst_reg does not match expected output");

// 64-bit integer load/store, unsigned offset scaled by 8
constexpr uint32_t ldr_x_imm = 0xf9400000;
constexpr uint32_t str_x_imm = 0xf9000000;
static_assert(jit_ldst_imm(ldr_x_imm, x14, x2, 4095) == 0xf97ffc4e,
              "jit_ldst_imm does not match expected output");
static_assert(jit_ldst_imm(str_x_imm, x14, x2, 1) == 0xf900044e,
              "jit_ldst_imm does not match expected output");
static_assert(jit_ldst_imm(ldrsh_imm, x9, x19, 4095) == 0x79fffe69,
              "jit_ldst_imm does not match expected output");

// Condition codes
enum Cond : uint8_t { c_ge = 0xa, c_lt = 0xb, c_gt = 0xc, c_le = 0xd };

// csel wd, wn, wm, cond: wd = cond ? wn : wm
constexpr uint32_t jit_csel_w(Register rd, Register rn, Register rm,
                              uint8_t cond) {
    return 0x1a800000 | (rm << 16) | (cond << 12) | (rn << 5) | rd;
}
// cset wd, cond: wd = cond ? 1 : 0 (csinc wd, wzr, wzr, !cond)
constexpr uint32_t jit_cset_w(Register rd, uint8_t cond) {
    return 0x1a9f07e0 | ((cond ^ 1) << 12) | rd;
}
// csetm wd, cond: wd = cond ? -1 : 0 (csinv wd, wzr, wzr, !cond)
constexpr uint32_t jit_csetm_w(Register rd, uint8_t cond) {
    return 0x5a9f03e0 | ((cond ^ 1) << 12) | rd;
}
// cmp wn, #imm12 / cmn wn, #imm12 / cmp wn, wm
constexpr uint32_t jit_cmp_w_imm(Register rn, uint32_t imm) {
    return 0x7100001f | (imm << 10) | (rn << 5);
}
constexpr uint32_t jit_cmn_w_imm(Register rn, uint32_t imm) {
    return 0x3100001f | (imm << 10) | (rn << 5);
}
constexpr uint32_t jit_cmp_w(Register rn, Register rm) {
    return 0x6b00001f | (rm << 16) | (rn << 5);
}
// add wd, wn, wm / add xd, xn, xm / add xd, xn, #imm12, lsl 12
constexpr uint32_t jit_add_w(Register rd, Register rn, Register rm) {
    return 0x0b000000 | (rm << 16) | (rn << 5) | rd;
}
constexpr uint32_t jit_add_x(Register rd, Register rn, Register rm) {
    return 0x8b000000 | (rm << 16) | (rn << 5) | rd;
}
constexpr uint32_t jit_add_x_imm_lsl12(Register rd, Register rn, uint32_t imm) {
    return 0x91400000 | (imm << 10) | (rn << 5) | rd;
}
// fcsel dd, dn, dm, cond / fadd dd, dn, dm / fcmp dn, dm / fcmp dn, #0.0
constexpr uint32_t jit_fcsel_d(Register rd, Register rn, Register rm,
                               uint8_t cond) {
    return 0x1e600c00 | (rm << 16) | (cond << 12) | (rn << 5) | rd;
}
constexpr uint32_t jit_fadd_d(Register rd, Register rn, Register rm) {
    return 0x1e602800 | (rm << 16) | (rn << 5) | rd;
}
constexpr uint32_t jit_fcmp_d(Register rn, Register rm) {
    return 0x1e602000 | (rm << 16) | (rn << 5);
}
constexpr uint32_t jit_fcmp_d_zero(Register rn) {
    return 0x1e602008 | (rn << 5);
}
// stp xt, xt2, [sp, #-16]! / ldp xt, xt2, [sp], #16
constexpr uint32_t jit_stp_push(Register rt, Register rt2) {
    return 0xa9bf03e0 | (rt2 << 10) | rt;
}
constexpr uint32_t jit_ldp_pop(Register rt, Register rt2) {
    return 0xa8c103e0 | (rt2 << 10) | rt;
}
static_assert(jit_csel_w(x9, x16, x9, c_lt) == 0x1a89b209, "jit_csel_w");
static_assert(jit_csel_w(x15, x14, xzr, c_ge) == 0x1a9fa1cf, "jit_csel_w");
static_assert(jit_csel_w(x14, x5, x14, c_ge) == 0x1a8ea0ae, "jit_csel_w");
static_assert(jit_csel_w(x9, xzr, x9, c_gt) == 0x1a89c3e9, "jit_csel_w");
static_assert(jit_cset_w(x15, c_gt) == 0x1a9fd7ef, "jit_cset_w");
static_assert((jit_cset_w(x13, c_ge) | 0x80000000) == 0x9a9fb7ed, "jit_cset_w");
static_assert(jit_csetm_w(x15, c_ge) == 0x5a9fb3ef, "jit_csetm_w");
static_assert(jit_cmp_w_imm(x9, 4095) == 0x713ffd3f, "jit_cmp_w_imm");
static_assert(jit_cmn_w_imm(x9, 7) == 0x31001d3f, "jit_cmn_w_imm");
static_assert(jit_cmp_w(x9, x10) == 0x6b0a013f, "jit_cmp_w");
static_assert(jit_add_w(x12, x12, x15) == 0x0b0f018c, "jit_add_w");
static_assert(jit_add_x(x10, x10, x17) == 0x8b11014a, "jit_add_x");
static_assert(jit_add_x_imm_lsl12(x20, x19, 2) == 0x91400a74,
              "jit_add_x_imm_lsl12");
static_assert(jit_add_x_imm_lsl12(x19, x17, 8) == 0x91402233,
              "jit_add_x_imm_lsl12");
static_assert(jit_fcsel_d(v0, v31, v0, c_gt) == 0x1e60cfe0, "jit_fcsel_d");
static_assert(jit_fcsel_d(v2, v1, v31, c_ge) == 0x1e7fac22, "jit_fcsel_d");
static_assert(jit_fadd_d(v3, v3, v2) == 0x1e622863, "jit_fadd_d");
static_assert(jit_fadd_d(v1, v1, v0) == 0x1e602821, "jit_fadd_d");
static_assert(jit_fcmp_d(v0, v30) == 0x1e7e2000, "jit_fcmp_d");
static_assert(jit_fcmp_d_zero(v0) == 0x1e602008, "jit_fcmp_d_zero");
static_assert(jit_stp_push(x19, x20) == 0xa9bf53f3, "jit_stp_push");
static_assert(jit_ldp_pop(x19, x20) == 0xa8c153f3, "jit_ldp_pop");
// madd wd, wn, wm, wa: wd = wa + wn * wm / sub wd, wn, wm
constexpr uint32_t jit_madd_w(Register rd, Register rn, Register rm,
                              Register ra) {
    return 0x1b000000 | (rm << 16) | (ra << 10) | (rn << 5) | rd;
}
constexpr uint32_t jit_sub_w(Register rd, Register rn, Register rm) {
    return 0x4b000000 | (rm << 16) | (rn << 5) | rd;
}
// fmadd dd, dn, dm, da: dd = da + dn * dm
constexpr uint32_t jit_fmadd_d(Register rd, Register rn, Register rm,
                               Register ra) {
    return 0x1f400000 | (rm << 16) | (ra << 10) | (rn << 5) | rd;
}
static_assert(jit_madd_w(x12, x20, x13, x12) == 0x1b0d328c, "jit_madd_w");
// msub wd, wn, wm, wa: wd = wa - wn * wm / sub xd, xn, xm
constexpr uint32_t jit_msub_w(Register rd, Register rn, Register rm,
                              Register ra) {
    return 0x1b008000 | (rm << 16) | (ra << 10) | (rn << 5) | rd;
}
constexpr uint32_t jit_sub_x(Register rd, Register rn, Register rm) {
    return 0xcb000000 | (rm << 16) | (rn << 5) | rd;
}
static_assert(jit_msub_w(x12, x20, x13, x12) == 0x1b0db28c, "jit_msub_w");
static_assert(jit_sub_x(x14, x14, x13) == 0xcb0d01ce, "jit_sub_x");
// NEON three-register ops: <op> vd, vn, vm
constexpr uint32_t neon_smax_8h = 0x4e606400, neon_fmax_2d = 0x4e60f400;
constexpr uint32_t neon_cmgt_8h = 0x4e603400, neon_cmge_8h = 0x4e603c00;
constexpr uint32_t neon_fcmgt_2d = 0x6ee0e400, neon_fcmge_2d = 0x6e60e400;
constexpr uint32_t neon_bic = 0x4e601c00, neon_and = 0x4e201c00;
constexpr uint32_t neon_add_8h = 0x4e608400, neon_fadd_2d = 0x4e60d400;
constexpr uint32_t jit_neon3(uint32_t op, Register rd, Register rn,
                             Register rm) {
    return op | (rm << 16) | (rn << 5) | rd;
}
static_assert(jit_neon3(neon_smax_8h, v1, v1, v29) == 0x4e7d6421, "smax");
static_assert(jit_neon3(neon_fmax_2d, v1, v1, v29) == 0x4e7df421, "fmax");
static_assert(jit_neon3(neon_cmgt_8h, v2, v1, v2) == 0x4e623422, "cmgt");
static_assert(jit_neon3(neon_cmge_8h, v2, v1, v2) == 0x4e623c22, "cmge");
static_assert(jit_neon3(neon_fcmgt_2d, v2, v1, v2) == 0x6ee2e422, "fcmgt");
static_assert(jit_neon3(neon_fcmge_2d, v2, v1, v2) == 0x6e62e422, "fcmge");
static_assert(jit_neon3(neon_bic, v3, v1, v2) == 0x4e621c23, "bic");
static_assert(jit_neon3(neon_and, v3, v3, v0) == 0x4e201c63, "and");
static_assert(jit_neon3(neon_add_8h, v0, v0, v3) == 0x4e638400, "add");
static_assert(jit_neon3(neon_fadd_2d, v0, v0, v3) == 0x4e63d400, "fadd");
// smov xd, vn.h[k] (sign extends the lane) / umov xd, vn.d[k]
constexpr uint32_t jit_smov_x_h(Register rd, Register rn, uint32_t k) {
    return 0x4e002c00 | (((k << 2) | 2) << 16) | (rn << 5) | rd;
}
constexpr uint32_t jit_umov_x_d(Register rd, Register rn, uint32_t k) {
    return 0x4e003c00 | (((k << 4) | 8) << 16) | (rn << 5) | rd;
}
static_assert(jit_smov_x_h(x13, v2, 0) == 0x4e022c4d, "smov");
static_assert(jit_smov_x_h(x13, v2, 7) == 0x4e1e2c4d, "smov");
static_assert(jit_umov_x_d(x13, v2, 0) == 0x4e083c4d, "umov");
static_assert(jit_umov_x_d(x13, v2, 1) == 0x4e183c4d, "umov");
// fmla dd, dn, vm.d[k]: dd += dn * vm[k]
constexpr uint32_t jit_fmla_d_elem(Register rd, Register rn, Register rm,
                                   uint32_t k) {
    return 0x5fc01000 | (k << 11) | (rm << 16) | (rn << 5) | rd;
}
static_assert(jit_fmla_d_elem(v3, v1, v5, 1) == 0x5fc51823, "fmla");
static_assert(jit_fmla_d_elem(v3, v16, v5, 0) == 0x5fc51203, "fmla");
// ldr qt, [xn, #imm] (scaled by 16)
constexpr uint32_t ldr_q_imm = 0x3dc00000;
static_assert(jit_ldst_imm(ldr_q_imm, v1, x17, 4095) == 0x3dfffe21, "ldr q");
static_assert(jit_ldst_imm(ldr_q_imm, v0, x19, 1) == 0x3dc00660, "ldr q");
// str qt, [xn, #imm] (unsigned offset scaled by 16)
constexpr uint32_t str_q_imm = 0x3d800000;
static_assert(jit_ldst_imm(str_q_imm, v31, x17, 4095) == 0x3dbffe3f, "str q");
static_assert(jit_ldst_imm(str_q_imm, v31, x19, 1) == 0x3d80067f, "str q");
static_assert(jit_sub_w(x12, x12, x13) == 0x4b0d018c, "jit_sub_w");
static_assert(jit_fmadd_d(v3, v1, v2, v3) == 0x1f420c23, "jit_fmadd_d");
static_assert(jit_fmadd_d(v3, v16, v2, v3) == 0x1f420e03, "jit_fmadd_d");
static_assert(jit_fcsel_d(v2, v4, v31, c_ge) == 0x1e7fac82, "jit_fcsel_d");

#endif

#ifdef X86
struct Instruction {
    uint8_t bytes[10];
    size_t len;
};

uint8_t* jit_writei(uint8_t* jitcode, Instruction inst) {
    for (size_t i = 0; i < inst.len; i++) {
        *((uint8_t*)jitcode + i) = inst.bytes[i];
    }

    return jitcode + inst.len;
}

enum Register {
    rax,
    rcx,
    rdx,
    rbx,
    rsp,
    rbp,
    rsi,
    rdi,
    r8,
    r9,
    r10,
    r11,
    r12,
    r13,
    r14,
    r15,
    xmm0 = 0,
    xmm1,
    xmm2,
    xmm3,
    xmm4,
    xmm5,
    xmm6,
    xmm7,
    xmm8,
    xmm9,
    xmm10,
    xmm11,
    xmm12,
    xmm13,
    xmm14,
    xmm15,
};

constexpr Instruction jit_andi(Register r, uint32_t imm) {
    return (Instruction){
        .bytes =
            {
                r >= r8 ? (uint8_t)0x49 : (uint8_t)0x48,
                0x81,
                (uint8_t)(0xe0 | ((uint8_t)r & (r >= r8 ? 0x7 : 0xf))),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
            },
        .len = 7};
}
constexpr Instruction andi_test1 = jit_andi(rsi, 0xfff);
constexpr Instruction andi_test2 = jit_andi(r8, 0xfff);
static_assert(andi_test1.len == 7 && andi_test1.bytes[0] == 0x48 &&
                  andi_test1.bytes[1] == 0x81 && andi_test1.bytes[2] == 0xe6 &&
                  andi_test1.bytes[3] == 0xff && andi_test1.bytes[4] == 0x0f &&
                  andi_test1.bytes[5] == 0x00 && andi_test1.bytes[6] == 0x00,
              "jit_andi does not match expected output");
static_assert(andi_test2.len == 7 && andi_test2.bytes[0] == 0x49 &&
                  andi_test2.bytes[1] == 0x81 && andi_test2.bytes[2] == 0xe0 &&
                  andi_test2.bytes[3] == 0xff && andi_test2.bytes[4] == 0x0f &&
                  andi_test2.bytes[5] == 0x00 && andi_test2.bytes[6] == 0x00,
              "jit_andi does not match expected output");

constexpr Instruction jit_muli(Register rd, Register rs1, uint32_t imm) {
    return (Instruction){
        .bytes =
            {
                (uint8_t)(0x48 | ((rd >= r8) << 2) | (rs1 >= r8)),
                0x69,
                (uint8_t)(0b11000000 | ((rd & 0x7) << 3) | (rs1 & 0x7)),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
            },
        .len = 7,
    };
}
constexpr Instruction muli_test1 = jit_muli(rsi, rsi, 0x1194);
constexpr Instruction muli_test2 = jit_muli(r15, rax, 0x1194);
constexpr Instruction muli_test3 = jit_muli(r15, r15, 0x1194);
static_assert(muli_test1.len == 7 && muli_test1.bytes[0] == 0x48 &&
              muli_test1.bytes[1] == 0x69 && muli_test1.bytes[2] == 0xf6 &&
              muli_test1.bytes[3] == 0x94 && muli_test1.bytes[4] == 0x11 &&
              muli_test1.bytes[5] == 0x00 && muli_test1.bytes[6] == 0x00);
static_assert(muli_test2.len == 7 && muli_test2.bytes[0] == 0x4c &&
              muli_test2.bytes[1] == 0x69 && muli_test2.bytes[2] == 0xf8 &&
              muli_test2.bytes[3] == 0x94 && muli_test2.bytes[4] == 0x11 &&
              muli_test2.bytes[5] == 0x00 && muli_test2.bytes[6] == 0x00);
static_assert(muli_test3.len == 7 && muli_test3.bytes[0] == 0x4d &&
              muli_test3.bytes[1] == 0x69 && muli_test3.bytes[2] == 0xff &&
              muli_test3.bytes[3] == 0x94 && muli_test3.bytes[4] == 0x11 &&
              muli_test3.bytes[5] == 0x00 && muli_test3.bytes[6] == 0x00);

constexpr Instruction jit_addi(Register rd, Register rs1, uint32_t imm) {
    return (Instruction){
        .bytes =
            {
                (uint8_t)(0x48 | ((rd >= r8) << 2) | (rs1 >= r8)),
                0x8d,
                (uint8_t)(0b10000000 | ((rd & 0x7) << 3) | (rs1 & 0x7)),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
            },
        .len = 7,
    };
}
constexpr Instruction addi_test1 = jit_addi(rsi, rsi, 0xFFFFFFF);
constexpr Instruction addi_test2 = jit_addi(r8, rsi, 0xFFFFFFF);
constexpr Instruction addi_test3 = jit_addi(r8, r8, 0xFFFFFFF);
static_assert(addi_test1.len == 7 && addi_test1.bytes[0] == 0x48 &&
              addi_test1.bytes[1] == 0x8d && addi_test1.bytes[2] == 0xb6 &&
              addi_test1.bytes[3] == 0xff && addi_test1.bytes[4] == 0xff &&
              addi_test1.bytes[5] == 0xff && addi_test1.bytes[6] == 0x0f);
static_assert(addi_test2.len == 7 && addi_test2.bytes[0] == 0x4c &&
              addi_test2.bytes[1] == 0x8d && addi_test2.bytes[2] == 0x86 &&
              addi_test2.bytes[3] == 0xff && addi_test2.bytes[4] == 0xff &&
              addi_test2.bytes[5] == 0xff && addi_test2.bytes[6] == 0x0f);
static_assert(addi_test3.len == 7 && addi_test3.bytes[0] == 0x4d &&
              addi_test3.bytes[1] == 0x8d && addi_test3.bytes[2] == 0x80 &&
              addi_test3.bytes[3] == 0xff && addi_test3.bytes[4] == 0xff &&
              addi_test3.bytes[5] == 0xff && addi_test3.bytes[6] == 0x0f);

constexpr Instruction jit_li(Register rd, uint64_t imm) {
    return (Instruction){
        .bytes =
            {
                (uint8_t)(rd >= r8 ? 0x49 : 0x48),
                (uint8_t)(0xb8 | (rd & 0x7)),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
                (uint8_t)((imm >> 32) & 0xFF),
                (uint8_t)((imm >> 40) & 0xFF),
                (uint8_t)((imm >> 48) & 0xFF),
                (uint8_t)((imm >> 56) & 0xFF),
            },
        .len = 10,
    };
}
constexpr Instruction li_test1 = jit_li(rsi, 0x123456789A);
constexpr Instruction li_test2 = jit_li(r8, 0xFFFFFFFFFF);
constexpr Instruction li_test3 = jit_li(r15, 0xFFFFFFFFFF);
static_assert(li_test1.len == 10 && li_test1.bytes[0] == 0x48 &&
              li_test1.bytes[1] == 0xbe && li_test1.bytes[2] == 0x9a &&
              li_test1.bytes[3] == 0x78 && li_test1.bytes[4] == 0x56 &&
              li_test1.bytes[5] == 0x34 && li_test1.bytes[6] == 0x12 &&
              li_test1.bytes[7] == 0x00 && li_test1.bytes[8] == 0x00 &&
              li_test1.bytes[9] == 0x00);
static_assert(li_test2.len == 10 && li_test2.bytes[0] == 0x49 &&
              li_test2.bytes[1] == 0xb8 && li_test2.bytes[2] == 0xFF &&
              li_test2.bytes[3] == 0xFF && li_test2.bytes[4] == 0xFF &&
              li_test2.bytes[5] == 0xFF && li_test2.bytes[6] == 0xFF &&
              li_test2.bytes[7] == 0x00 && li_test2.bytes[8] == 0x00 &&
              li_test2.bytes[9] == 0x00);
static_assert(li_test3.len == 10 && li_test3.bytes[0] == 0x49 &&
              li_test3.bytes[1] == 0xbf && li_test3.bytes[2] == 0xFF &&
              li_test3.bytes[3] == 0xFF && li_test3.bytes[4] == 0xFF &&
              li_test3.bytes[5] == 0xFF && li_test3.bytes[6] == 0xFF &&
              li_test3.bytes[7] == 0x00 && li_test3.bytes[8] == 0x00 &&
              li_test3.bytes[9] == 0x00);

constexpr Instruction jit_fcvt(Register rd, Register rs1) {
    return (Instruction){
        .bytes =
            {
                0x66,
                (uint8_t)(0x48 | ((rd >= r8) << 2) | (rs1 >= r8)),
                0x0f,
                0x6e,
                (uint8_t)(0b11000000 | ((rd & 0x7) << 3) | (rs1 & 0x7)),
            },
        .len = 5,
    };
}
constexpr Instruction fcvt_test1 = jit_fcvt(xmm0, rdi);
constexpr Instruction fcvt_test2 = jit_fcvt(xmm0, r8);
constexpr Instruction fcvt_test3 = jit_fcvt(xmm1, r15);
static_assert(fcvt_test1.len == 5 && fcvt_test1.bytes[0] == 0x66 &&
              fcvt_test1.bytes[1] == 0x48 && fcvt_test1.bytes[2] == 0x0f &&
              fcvt_test1.bytes[3] == 0x6e && fcvt_test1.bytes[4] == 0xc7);
static_assert(fcvt_test2.len == 5 && fcvt_test2.bytes[0] == 0x66 &&
              fcvt_test2.bytes[1] == 0x49 && fcvt_test2.bytes[2] == 0x0f &&
              fcvt_test2.bytes[3] == 0x6e && fcvt_test2.bytes[4] == 0xc0);
static_assert(fcvt_test3.len == 5 && fcvt_test3.bytes[0] == 0x66 &&
              fcvt_test3.bytes[1] == 0x49 && fcvt_test3.bytes[2] == 0x0f &&
              fcvt_test3.bytes[3] == 0x6e && fcvt_test3.bytes[4] == 0xcf);

// Memory operands below are always [base + disp32]. This is how we inline
// neuron/output offsets into the instruction stream (the x86 equivalent of
// riscv's addi immediates). A REX prefix is always emitted (0x40 is a no-op
// when no extended registers are used) so every encoding has a fixed length.
//
// rsp/r12 can't be used as a base without a SIB byte, so they're rejected.
constexpr uint8_t jit_rex(bool w, Register reg, Register base) {
    return (uint8_t)(0x40 | (w << 3) | ((reg >= r8) << 2) | (base >= r8));
}

constexpr uint8_t jit_modrm_disp32(Register reg, Register base) {
    return (base & 0x7) == 0x4
               ? throw std::logic_error("rsp/r12 can't be a disp32 base")
               : (uint8_t)(0b10000000 | ((reg & 0x7) << 3) | (base & 0x7));
}

// movsx dst32, WORD PTR [base+disp]
constexpr Instruction jit_movsx16(Register dst, Register base, int32_t disp) {
    return (Instruction){
        .bytes =
            {
                jit_rex(false, dst, base),
                0x0f,
                0xbf,
                jit_modrm_disp32(dst, base),
                (uint8_t)(disp & 0xFF),
                (uint8_t)((disp >> 8) & 0xFF),
                (uint8_t)((disp >> 16) & 0xFF),
                (uint8_t)((disp >> 24) & 0xFF),
            },
        .len = 8,
    };
}
constexpr Instruction movsx16_test1 = jit_movsx16(rax, r11, 0x1234);
constexpr Instruction movsx16_test2 = jit_movsx16(r12, rcx, 0x10);
static_assert(movsx16_test1.len == 8 && movsx16_test1.bytes[0] == 0x41 &&
                  movsx16_test1.bytes[1] == 0x0f &&
                  movsx16_test1.bytes[2] == 0xbf &&
                  movsx16_test1.bytes[3] == 0x83 &&
                  movsx16_test1.bytes[4] == 0x34 &&
                  movsx16_test1.bytes[5] == 0x12 &&
                  movsx16_test1.bytes[6] == 0x00 &&
                  movsx16_test1.bytes[7] == 0x00,
              "jit_movsx16 does not match expected output");
static_assert(movsx16_test2.len == 8 && movsx16_test2.bytes[0] == 0x44 &&
                  movsx16_test2.bytes[1] == 0x0f &&
                  movsx16_test2.bytes[2] == 0xbf &&
                  movsx16_test2.bytes[3] == 0xa1 &&
                  movsx16_test2.bytes[4] == 0x10 &&
                  movsx16_test2.bytes[5] == 0x00 &&
                  movsx16_test2.bytes[6] == 0x00 &&
                  movsx16_test2.bytes[7] == 0x00,
              "jit_movsx16 does not match expected output");

// <op> WORD PTR [base+disp], src16 (0x89 = mov, 0x01 = add)
constexpr Instruction jit_mem16_op(uint8_t opcode, Register base, int32_t disp,
                                   Register src) {
    return (Instruction){
        .bytes =
            {
                0x66,
                jit_rex(false, src, base),
                opcode,
                jit_modrm_disp32(src, base),
                (uint8_t)(disp & 0xFF),
                (uint8_t)((disp >> 8) & 0xFF),
                (uint8_t)((disp >> 16) & 0xFF),
                (uint8_t)((disp >> 24) & 0xFF),
            },
        .len = 8,
    };
}
constexpr Instruction jit_store16(Register base, int32_t disp, Register src) {
    return jit_mem16_op(0x89, base, disp, src);
}
constexpr Instruction jit_add16_mem(Register base, int32_t disp, Register src) {
    return jit_mem16_op(0x01, base, disp, src);
}
constexpr Instruction store16_test1 = jit_store16(r11, 0x1234, rbx);
constexpr Instruction store16_test2 = jit_store16(rcx, 0x10, r12);
constexpr Instruction add16_test1 = jit_add16_mem(r14, 0x1234, rax);
static_assert(store16_test1.len == 8 && store16_test1.bytes[0] == 0x66 &&
                  store16_test1.bytes[1] == 0x41 &&
                  store16_test1.bytes[2] == 0x89 &&
                  store16_test1.bytes[3] == 0x9b &&
                  store16_test1.bytes[4] == 0x34 &&
                  store16_test1.bytes[5] == 0x12 &&
                  store16_test1.bytes[6] == 0x00 &&
                  store16_test1.bytes[7] == 0x00,
              "jit_store16 does not match expected output");
static_assert(store16_test2.len == 8 && store16_test2.bytes[0] == 0x66 &&
                  store16_test2.bytes[1] == 0x44 &&
                  store16_test2.bytes[2] == 0x89 &&
                  store16_test2.bytes[3] == 0xa1 &&
                  store16_test2.bytes[4] == 0x10 &&
                  store16_test2.bytes[5] == 0x00 &&
                  store16_test2.bytes[6] == 0x00 &&
                  store16_test2.bytes[7] == 0x00,
              "jit_store16 does not match expected output");
static_assert(add16_test1.len == 8 && add16_test1.bytes[0] == 0x66 &&
                  add16_test1.bytes[1] == 0x41 &&
                  add16_test1.bytes[2] == 0x01 &&
                  add16_test1.bytes[3] == 0x86 &&
                  add16_test1.bytes[4] == 0x34 &&
                  add16_test1.bytes[5] == 0x12 &&
                  add16_test1.bytes[6] == 0x00 && add16_test1.bytes[7] == 0x00,
              "jit_add16_mem does not match expected output");

// <op> QWORD PTR [base+disp], src64 (0x89 = mov, 0x01 = add)
constexpr Instruction jit_mem64_op(uint8_t opcode, Register base, int32_t disp,
                                   Register src) {
    return (Instruction){
        .bytes =
            {
                jit_rex(true, src, base),
                opcode,
                jit_modrm_disp32(src, base),
                (uint8_t)(disp & 0xFF),
                (uint8_t)((disp >> 8) & 0xFF),
                (uint8_t)((disp >> 16) & 0xFF),
                (uint8_t)((disp >> 24) & 0xFF),
            },
        .len = 7,
    };
}
constexpr Instruction jit_store64(Register base, int32_t disp, Register src) {
    return jit_mem64_op(0x89, base, disp, src);
}
constexpr Instruction jit_add64_mem(Register base, int32_t disp, Register src) {
    return jit_mem64_op(0x01, base, disp, src);
}
constexpr Instruction store64_test1 = jit_store64(r11, 0x1234, rbx);
constexpr Instruction add64_test1 = jit_add64_mem(rdx, 0x10, r13);
static_assert(store64_test1.len == 7 && store64_test1.bytes[0] == 0x49 &&
                  store64_test1.bytes[1] == 0x89 &&
                  store64_test1.bytes[2] == 0x9b &&
                  store64_test1.bytes[3] == 0x34 &&
                  store64_test1.bytes[4] == 0x12 &&
                  store64_test1.bytes[5] == 0x00 &&
                  store64_test1.bytes[6] == 0x00,
              "jit_store64 does not match expected output");
static_assert(add64_test1.len == 7 && add64_test1.bytes[0] == 0x4c &&
                  add64_test1.bytes[1] == 0x01 &&
                  add64_test1.bytes[2] == 0xaa &&
                  add64_test1.bytes[3] == 0x10 &&
                  add64_test1.bytes[4] == 0x00 &&
                  add64_test1.bytes[5] == 0x00 && add64_test1.bytes[6] == 0x00,
              "jit_add64_mem does not match expected output");

// Scalar double ops with a memory operand: f2 0f <op> xmm, [base+disp]
// 0x10 = movsd load, 0x11 = movsd store, 0x58 = addsd
constexpr Instruction jit_sd_mem(uint8_t opcode, Register xmm, Register base,
                                 int32_t disp) {
    return (Instruction){
        .bytes =
            {
                0xf2,
                jit_rex(false, xmm, base),
                0x0f,
                opcode,
                jit_modrm_disp32(xmm, base),
                (uint8_t)(disp & 0xFF),
                (uint8_t)((disp >> 8) & 0xFF),
                (uint8_t)((disp >> 16) & 0xFF),
                (uint8_t)((disp >> 24) & 0xFF),
            },
        .len = 9,
    };
}
constexpr Instruction jit_movsd_load(Register xmm, Register base,
                                     int32_t disp) {
    return jit_sd_mem(0x10, xmm, base, disp);
}
constexpr Instruction jit_movsd_store(Register base, int32_t disp,
                                      Register xmm) {
    return jit_sd_mem(0x11, xmm, base, disp);
}
constexpr Instruction jit_addsd_mem(Register xmm, Register base, int32_t disp) {
    return jit_sd_mem(0x58, xmm, base, disp);
}
constexpr Instruction movsd_test1 = jit_movsd_load(xmm1, r11, 0x1234);
constexpr Instruction movsd_test2 = jit_movsd_store(rbp, 0x10, xmm1);
constexpr Instruction addsd_test1 = jit_addsd_mem(xmm1, rbp, 0x10);
static_assert(movsd_test1.len == 9 && movsd_test1.bytes[0] == 0xf2 &&
                  movsd_test1.bytes[1] == 0x41 &&
                  movsd_test1.bytes[2] == 0x0f &&
                  movsd_test1.bytes[3] == 0x10 &&
                  movsd_test1.bytes[4] == 0x8b &&
                  movsd_test1.bytes[5] == 0x34 &&
                  movsd_test1.bytes[6] == 0x12 &&
                  movsd_test1.bytes[7] == 0x00 && movsd_test1.bytes[8] == 0x00,
              "jit_movsd_load does not match expected output");
static_assert(movsd_test2.len == 9 && movsd_test2.bytes[0] == 0xf2 &&
                  movsd_test2.bytes[1] == 0x40 &&
                  movsd_test2.bytes[2] == 0x0f &&
                  movsd_test2.bytes[3] == 0x11 &&
                  movsd_test2.bytes[4] == 0x8d &&
                  movsd_test2.bytes[5] == 0x10 &&
                  movsd_test2.bytes[6] == 0x00 &&
                  movsd_test2.bytes[7] == 0x00 && movsd_test2.bytes[8] == 0x00,
              "jit_movsd_store does not match expected output");
static_assert(addsd_test1.len == 9 && addsd_test1.bytes[0] == 0xf2 &&
                  addsd_test1.bytes[1] == 0x40 &&
                  addsd_test1.bytes[2] == 0x0f &&
                  addsd_test1.bytes[3] == 0x58 &&
                  addsd_test1.bytes[4] == 0x8d &&
                  addsd_test1.bytes[5] == 0x10 &&
                  addsd_test1.bytes[6] == 0x00 &&
                  addsd_test1.bytes[7] == 0x00 && addsd_test1.bytes[8] == 0x00,
              "jit_addsd_mem does not match expected output");

// mov rd32, imm32 (zero extends into the full 64-bit register)
constexpr Instruction jit_li32(Register rd, uint32_t imm) {
    return (Instruction){
        .bytes =
            {
                jit_rex(false, rax, rd),
                (uint8_t)(0xb8 | (rd & 0x7)),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
            },
        .len = 6,
    };
}
constexpr Instruction li32_test1 = jit_li32(r15, 0x12345678);
constexpr Instruction li32_test2 = jit_li32(rax, 0xfffffffd);
static_assert(li32_test1.len == 6 && li32_test1.bytes[0] == 0x41 &&
                  li32_test1.bytes[1] == 0xbf && li32_test1.bytes[2] == 0x78 &&
                  li32_test1.bytes[3] == 0x56 && li32_test1.bytes[4] == 0x34 &&
                  li32_test1.bytes[5] == 0x12,
              "jit_li32 does not match expected output");
static_assert(li32_test2.len == 6 && li32_test2.bytes[0] == 0x40 &&
                  li32_test2.bytes[1] == 0xb8 && li32_test2.bytes[2] == 0xfd &&
                  li32_test2.bytes[3] == 0xff && li32_test2.bytes[4] == 0xff &&
                  li32_test2.bytes[5] == 0xff,
              "jit_li32 does not match expected output");

// Scalar double op with a RIP-relative memory operand (no REX, xmm0-xmm7):
// <prefix> 0f <op> xmm, [rip+rel32]. rel32 is relative to the end of this
// instruction, which is always 8 bytes long, so it's computed from where the
// instruction is about to be written (pc).
//   66 0f 2e = ucomisd, f2 0f 10 = movsd load
Instruction jit_sd_rip(uint8_t prefix, uint8_t opcode, Register xmm,
                       const uint8_t* pc, const uint8_t* target) {
    int32_t rel = (int32_t)(target - (pc + 8));
    return (Instruction){
        .bytes =
            {
                prefix,
                0x0f,
                opcode,
                (uint8_t)(0b00000101 | ((xmm & 0x7) << 3)),
                (uint8_t)(rel & 0xFF),
                (uint8_t)((rel >> 8) & 0xFF),
                (uint8_t)((rel >> 16) & 0xFF),
                (uint8_t)((rel >> 24) & 0xFF),
            },
        .len = 8,
    };
}

// imul rd32, rs32, imm32
constexpr Instruction jit_imul32i(Register rd, Register rs, uint32_t imm) {
    return (Instruction){
        .bytes =
            {
                jit_rex(false, rd, rs),
                0x69,
                (uint8_t)(0b11000000 | ((rd & 0x7) << 3) | (rs & 0x7)),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
            },
        .len = 7,
    };
}
constexpr Instruction imul32i_test1 = jit_imul32i(rax, r13, 0x12345);
static_assert(imul32i_test1.len == 7 && imul32i_test1.bytes[0] == 0x41 &&
                  imul32i_test1.bytes[1] == 0x69 &&
                  imul32i_test1.bytes[2] == 0xc5 &&
                  imul32i_test1.bytes[3] == 0x45 &&
                  imul32i_test1.bytes[4] == 0x23 &&
                  imul32i_test1.bytes[5] == 0x01 &&
                  imul32i_test1.bytes[6] == 0x00,
              "jit_imul32i does not match expected output");

// cmp r32, imm32
constexpr Instruction jit_cmpi32(Register r, uint32_t imm) {
    return (Instruction){
        .bytes =
            {
                jit_rex(false, rax, r),
                0x81,
                (uint8_t)(0b11111000 | (r & 0x7)),
                (uint8_t)(imm & 0xFF),
                (uint8_t)((imm >> 8) & 0xFF),
                (uint8_t)((imm >> 16) & 0xFF),
                (uint8_t)((imm >> 24) & 0xFF),
            },
        .len = 7,
    };
}
constexpr Instruction cmpi32_test1 = jit_cmpi32(rax, 7);
constexpr Instruction cmpi32_test2 = jit_cmpi32(r12, 0xfffffffe);
static_assert(cmpi32_test1.len == 7 && cmpi32_test1.bytes[0] == 0x40 &&
                  cmpi32_test1.bytes[1] == 0x81 &&
                  cmpi32_test1.bytes[2] == 0xf8 &&
                  cmpi32_test1.bytes[3] == 0x07 &&
                  cmpi32_test1.bytes[4] == 0x00 &&
                  cmpi32_test1.bytes[5] == 0x00 &&
                  cmpi32_test1.bytes[6] == 0x00,
              "jit_cmpi32 does not match expected output");
static_assert(cmpi32_test2.len == 7 && cmpi32_test2.bytes[0] == 0x41 &&
                  cmpi32_test2.bytes[1] == 0x81 &&
                  cmpi32_test2.bytes[2] == 0xfc &&
                  cmpi32_test2.bytes[3] == 0xfe &&
                  cmpi32_test2.bytes[4] == 0xff &&
                  cmpi32_test2.bytes[5] == 0xff &&
                  cmpi32_test2.bytes[6] == 0xff,
              "jit_cmpi32 does not match expected output");

// VEX encoded (AVX/AVX2) instructions for the vectorized neuron pass. Always
// the 3-byte c4 form:
//   c4 [~R 1 ~B mmmmm] [W ~vvvv L pp] opcode modrm [disp32] [imm8]
// map: 1 = 0f, 2 = 0f38. pp: 0 = none, 1 = 66, 2 = f3, 3 = f2. l selects
// ymm (256-bit). vvvv is the second source register; pass xmm0 when the
// instruction has none, which encodes as the required 1111. imm < 0 means no
// immediate byte.
enum { vex_0f = 1, vex_0f38 = 2 };
enum { vex_none = 0, vex_66 = 1, vex_f3 = 2, vex_f2 = 3 };

static Instruction jit_vex_head(uint8_t map, uint8_t pp, bool w, bool l,
                                uint8_t op, Register reg, Register vvvv,
                                Register rm) {
    Instruction i = {};
    i.bytes[0] = 0xc4;
    i.bytes[1] = (uint8_t)(((reg < 8) << 7) | (1 << 6) | ((rm < 8) << 5) | map);
    i.bytes[2] = (uint8_t)((w << 7) | ((~vvvv & 0xf) << 3) | (l << 2) | pp);
    i.bytes[3] = op;
    i.len = 4;
    return i;
}

static void jit_put32(Instruction& i, int32_t v) {
    for (int k = 0; k < 4; k++) {
        i.bytes[i.len++] = (uint8_t)((uint32_t)v >> (8 * k));
    }
}

// op reg, vvvv, rm (all registers)
static Instruction jit_vex_rr(uint8_t map, uint8_t pp, bool w, bool l,
                              uint8_t op, Register reg, Register vvvv,
                              Register rm, int imm = -1) {
    Instruction i = jit_vex_head(map, pp, w, l, op, reg, vvvv, rm);
    i.bytes[i.len++] = (uint8_t)(0xc0 | ((reg & 7) << 3) | (rm & 7));
    if (imm >= 0)
        i.bytes[i.len++] = (uint8_t)imm;
    return i;
}

// op reg, vvvv, [base+disp32] (or the store form, reg is then the source)
static Instruction jit_vex_mem(uint8_t map, uint8_t pp, bool w, bool l,
                               uint8_t op, Register reg, Register vvvv,
                               Register base, int32_t disp, int imm = -1) {
    Instruction i = jit_vex_head(map, pp, w, l, op, reg, vvvv, base);
    i.bytes[i.len++] = jit_modrm_disp32(reg, base);
    jit_put32(i, disp);
    if (imm >= 0)
        i.bytes[i.len++] = (uint8_t)imm;
    return i;
}

// op reg, vvvv, [rip+rel32]. rel32 is relative to the end of the instruction,
// so it's computed from where the instruction is about to be written (pc).
static Instruction jit_vex_rip(uint8_t map, uint8_t pp, bool w, bool l,
                               uint8_t op, Register reg, Register vvvv,
                               const uint8_t* pc, const uint8_t* target,
                               int imm = -1) {
    Instruction i = jit_vex_head(map, pp, w, l, op, reg, vvvv, rax);
    i.bytes[i.len++] = (uint8_t)(0x05 | ((reg & 7) << 3));
    size_t total = i.len + 4 + (imm >= 0);
    jit_put32(i, (int32_t)(target - (pc + total)));
    if (imm >= 0)
        i.bytes[i.len++] = (uint8_t)imm;
    return i;
}
#endif

namespace crisp {
/** Configurable settings for crisp */
static json crisp_spec = {
    {"min_weight", "I"},
    {"fire_like_ravens", "B"},
    {"run_time_inclusive", "B"},
    {"threshold_inclusive", "B"},
    {"max_weight", "I"},
    {"max_delay", "I"},
    {"min_threshold", "I"},
    {"max_threshold", "I"},
    {"min_potential", "I"},
    {"tracked_timesteps", "I"},
    {"leak_mode", "S"},
    {"spike_value_factor", "D"},
    {"discrete", "B"},
    {"nonpositive_threshold_mode", "S"}, /* "legacy", "generative" */
    {"configurable_min_potential", "B"},
    {"Necessary",
     {"min_weight", "max_weight", "max_delay", "min_threshold", "max_threshold",
      "min_potential", "discrete"}},
};

static inline bool is_integer(double v) {
    int iv;

    iv = v;
    return (iv == v);
}

Network::Network(neuro::Network* net, double _min_potential, char _leak,
                 size_t _tracked_timesteps, double _spike_value_factor,
                 bool _discrete, bool _run_time_inclusive,
                 bool _threshold_inclusive, bool _configurable_min_potential) {
    spike_value_factor = _spike_value_factor;
    discrete = _discrete;
    min_potential = _min_potential;
    leak = _leak;
    run_time_inclusive = _run_time_inclusive;
    threshold_inclusive = _threshold_inclusive;
    configurable_min_potential = _configurable_min_potential;

    net->make_sorted_node_vector();
    unordered_map<int, int> neuron_id_to_ind;
    for (size_t i = 0; i < net->sorted_node_vector.size(); i++) {
        neuron_id_to_ind[net->sorted_node_vector[i]->id] = i;
    }

    for (int i = 0; i < net->num_inputs(); i++) {
        input_mappings.push_back(neuron_id_to_ind[net->get_input(i)->id]);
    }

    for (int i = 0; i < net->num_outputs(); i++) {
        output_mappings.push_back(neuron_id_to_ind[net->get_output(i)->id]);
    }

    neuron_count = net->num_nodes();
    num_outputs = net->num_outputs();

    // Pull everything codegen needs out of the framework network once. The
    // framework's properties are string keyed lookups, and keeping our own
    // copy lets us re-JIT later (see grow()) after the caller's network is
    // gone.
    size_t max_delay = 0;
    neurons.resize(neuron_count);
    for (size_t i = 0; i < neuron_count; i++) {
        Node* node = net->sorted_node_vector[i];
        NeuronDesc& d = neurons[i];
        d.index = i;
        d.threshold = node->get("Threshold");
        d.leak = (leak == 'c') ? node->get("Leak") : 0;
        d.min_potential = configurable_min_potential ? -node->get("MinPotAV")
                                                     : _min_potential;
        d.is_input = node->is_input();
        d.is_output = node->is_output();
        d.output_id = node->is_output() ? node->output_id : 0;
        for (Edge* edge : node->outgoing) {
            SynapseDesc syn;
            syn.to = neuron_id_to_ind[edge->to->id];
            syn.weight = edge->get("Weight");
            syn.delay = edge->get("Delay");
            d.outgoing.push_back(syn);
            if (syn.delay > max_delay) {
                max_delay = syn.delay;
            }
        }
    }

    if (max_delay < _tracked_timesteps) {
        max_delay = _tracked_timesteps - 1;
    }

    fire_count = calloc(num_outputs, sizeof(size_t));
    last_fire = calloc(num_outputs, sizeof(int16_t));
    timestep = 0;

    compile((size_t)1 << (int)ceil(log2(max_delay + 1)));

    vtable.compiled_clear_output_tracking(fire_count, last_fire);
}

// Reserve 2 * bytes of address space and map the same shared memory object
// into both halves, so address p + bytes aliases p.
static void* map_mirrored(size_t bytes) {
#ifdef __linux__
    int fd = memfd_create("crisp_charge_table", 0);
#else
    // No memfd outside of Linux (macOS), use a POSIX shared memory object
    // instead, unlinked right away so nothing outlives the mapping
    static std::atomic<unsigned> counter(0);
    char name[32];
    snprintf(name, sizeof(name), "/crisp.%d.%u", (int)getpid(),
             counter.fetch_add(1));
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
        shm_unlink(name);
    }
#endif
    if (fd < 0 || ftruncate(fd, bytes) != 0) {
        throw SRE("crisp: failed to create the charge table shared memory");
    }
    uint8_t* base = (uint8_t*)mmap(NULL, 2 * bytes, PROT_NONE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED ||
        mmap(base, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd,
             0) == MAP_FAILED ||
        mmap(base + bytes, bytes, PROT_READ | PROT_WRITE,
             MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) {
        throw SRE("crisp: failed to map the mirrored charge table");
    }
    close(fd);
    return base;
}

void Network::release() {
    munmap(jitcode, jitsize + sysconf(_SC_PAGESIZE));
    munmap(charge_table, 2 * table_bytes);
}

void Network::grow(size_t time) {
    // risp accepts spikes arbitrarily far in the future. Rather than throwing,
    // re-JIT with a table tall enough to hold the spike and move every
    // pending charge to its row in the new table (the row index of an
    // absolute timestep changes with the table height).
    size_t old_rows = tracked_timesteps;
    size_t new_rows = old_rows;
    while (new_rows <= time) {
        new_rows <<= 1;
    }

    vector<double> pending(old_rows * neuron_count);
    for (size_t k = 0; k < old_rows; k++) {
        for (size_t i = 0; i < neuron_count; i++) {
            pending[k * neuron_count + i] =
                vtable.compiled_neuron_charge(charge_table, timestep + k, i);
        }
    }

    release();
    compile(new_rows);

    for (size_t k = 0; k < old_rows; k++) {
        for (size_t i = 0; i < neuron_count; i++) {
            if (pending[k * neuron_count + i] != 0) {
                vtable.compiled_apply_spike(charge_table, timestep, i, k,
                                            pending[k * neuron_count + i]);
            }
        }
    }
}

void Network::compile(size_t table_rows) {
    tracked_timesteps = table_rows;

    size_t data_size = discrete ? 2 : 8;
    size_t data_size_log = discrete ? 1 : 3;

    vector<NeuronDesc*> nodes;
    for (NeuronDesc& d : neurons) {
        nodes.push_back(&d);
    }

    // Bytes between consecutive rows of the charge table
    row_stride = neuron_count * data_size;

    // The charge table is mapped twice, back to back, so that row
    // (internal_ts + d) for any d < table_rows is just
    // current_row + d * row_stride with no wraparound. That lets every
    // synapse address its destination with an inlined offset off the current
    // row instead of recomputing ((internal_ts + d) & mask) * width. Mapping
    // the same pages twice needs the table to be a whole number of pages, so
    // rows are padded until it is (table_rows is a power of two, so this is a
    // power of two pad).
#ifdef X86
    // The neuron pass reads/writes whole 32-byte vectors of cells, so with
    // AVX2 every row is a whole number of vectors (the extra cells are never
    // targeted and stay 0). CRISP_NO_AVX2 forces the scalar code.
    bool use_avx2 =
        __builtin_cpu_supports("avx2") && getenv("CRISP_NO_AVX2") == NULL;
#endif
    {
        size_t page = sysconf(_SC_PAGESIZE);
        size_t pad = table_rows < page ? page / table_rows : 1;
#ifdef X86
        // both powers of two, so the larger is a multiple of the other
        if (use_avx2)
            pad = max(pad, (size_t)32);
#endif
#ifdef ARM
        // the run loop clears rows 16 bytes (one q register) at a time
        pad = max(pad, (size_t)16);
#endif
        row_stride = (max(row_stride, (size_t)1) + pad - 1) / pad * pad;
        table_bytes = table_rows * row_stride;
        table_bytes = (table_bytes + page - 1) / page * page;
        charge_table = map_mirrored(table_bytes); // fresh pages are zeroed
    }
    // Cells (not bytes) between rows, rows can be padded past neuron_count
    size_t row_cells = row_stride / data_size;
    (void)row_cells;

    uint32_t li_instruction_cache[9] = {0};
    uint8_t li_instruction_cache_len = 0;
#ifdef X86
    // x86 has 64-bit immediates and scaled addressing, neither is needed
    (void)li_instruction_cache;
    (void)li_instruction_cache_len;
    (void)data_size_log;
#endif

    // Size the code buffer from the network. These are generous upper bounds
    // on the bytes emitted per neuron/synapse on any backend (the largest
    // being riscv when every immediate needs a full 8 instruction li), plus
    // room for the fixed helper functions. Pages are only backed once
    // touched so overestimating is cheap.
    size_t edge_count = 0;
    for (NeuronDesc& d : neurons) {
        edge_count += d.outgoing.size();
    }
    size_t page_size = sysconf(_SC_PAGESIZE);
    jitsize = 64 * 1024 + neuron_count * 512 + edge_count * 256;
    jitsize = (jitsize + page_size - 1) / page_size * page_size;

    // One extra PROT_NONE guard page so overrunning the estimate faults
    // immediately instead of scribbling over whatever is mapped next
#if defined(__APPLE__) && defined(__aarch64__)
    // Apple Silicon refuses to make ordinary pages executable, JIT memory has
    // to be MAP_JIT and is flipped between writable and executable per thread.
    // Best effort, untested on real hardware.
    jitcode = (uint8_t*)mmap(NULL, jitsize + page_size,
                             PROT_READ | PROT_WRITE | PROT_EXEC,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (jitcode != MAP_FAILED) {
        pthread_jit_write_protect_np(0); // writable for this thread
    }
#else
    jitcode = (uint8_t*)mmap(NULL, jitsize + page_size, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
#endif
    if (jitcode == MAP_FAILED) {
        throw SRE("crisp: failed to mmap " + to_string(jitsize) +
                  " bytes for jit code");
    }
    if (mprotect(jitcode + jitsize, page_size, PROT_NONE) != 0) {
        throw SRE("crisp: failed to mprotect jit guard page");
    }
    uint8_t* jit_pc = jitcode;

#ifdef RISCV
    vtable.compiled_apply_spike =
        (void (*)(void*, size_t, size_t, size_t, double))jit_pc;

    // clang-format off
    // Apply Spike
    vtable.compiled_apply_spike =
        (void (*)(void*, size_t, size_t, size_t, double))jit_pc;
    jit_pc = jit_write_16(jit_pc, 0x95b6); // add a1, a1, a3
    jit_li(table_rows - 1, t1, li_instruction_cache, &li_instruction_cache_len); // t1 = table_mask (can be wider than andi's 12 bits after a grow)
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, jit_and(a1, a1, t1)); // and a1, a1, t1 | (timestep + time) & table_mask
    jit_li(row_stride, t1, li_instruction_cache, &li_instruction_cache_len);
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x026585b3); // mul a1, a1, t1 | row offset in bytes
    jit_pc = jit_write_32(jit_pc, jit_slli(a2, a2, data_size_log)); // slli a2, a2, data_size
    jit_pc = jit_write_16(jit_pc, 0x95b2); // add a1, a1, a2
    jit_pc = jit_write_16(jit_pc, 0x95aa); // add a1, a1, a0
    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x00059283); // lh t0, 0(a1)
        jit_pc = jit_write_32(jit_pc, 0xc2257353); // fcvt.l.d t1, fa0 | Convert fp charge into int
        jit_pc = jit_write_16(jit_pc, 0x929a); //     add t0, t0, t1   | add charge update
        jit_pc = jit_write_32(jit_pc, 0x00559023); // sh t0, 0(a1)
    } else {
        jit_pc = jit_write_32(jit_pc, 0x0005b007); // fld ft0, 0(a1)
        jit_pc = jit_write_32(jit_pc, 0x02a07053); // fadd.d ft0, ft0, fa0
        jit_pc = jit_write_32(jit_pc, 0x0005b027); // fsd ft0, 0(a1)
    }
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret

    // Output Count
    vtable.compiled_output_count =
        (size_t (*)(void*, size_t))jit_pc;
    jit_pc = jit_write_16(jit_pc, 0x058e); // slli a1, a1, 3 (output_count data type width)
    jit_pc = jit_write_16(jit_pc, 0x952e); // add a0, a0, a1
    jit_pc = jit_write_16(jit_pc, 0x6108); // ld a0, 0(a0)
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret

    // Output Last Fire
    vtable.compiled_output_last_fire =
        (ssize_t (*)(void*, size_t))jit_pc;
    jit_pc = jit_write_16(jit_pc, 0x0586); // slli a1, a1, 1 (last_fire data type width)
    jit_pc = jit_write_16(jit_pc, 0x952e); // add a0, a0, a1
    jit_pc = jit_write_32(jit_pc, 0x00051503); // lh a0, 0(a0)
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret

    // Neuron Charge
    vtable.compiled_neuron_charge =
        (double (*)(void*, size_t, size_t))jit_pc;
    jit_li(table_rows - 1, t1, li_instruction_cache, &li_instruction_cache_len); // t1 = table_mask
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, jit_and(a1, a1, t1)); // and a1, a1, t1 | timestep & table_mask
    jit_li(row_stride, t1, li_instruction_cache, &li_instruction_cache_len);
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x026585b3); // mul a1, a1, t1 | row offset in bytes
    jit_pc = jit_write_32(jit_pc, jit_slli(a2, a2, data_size_log)); // slli a2, a2, data_size
    jit_pc = jit_write_16(jit_pc, 0x95b2); // add a1, a1, a2
    jit_pc = jit_write_16(jit_pc, 0x952e); // add a0, a0, a1
    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x00051283); // lh t0, 0(a0)
        jit_pc = jit_write_32(jit_pc, 0xd222f553); // fcvt.d.l fa0, t0
    } else {
        jit_pc = jit_write_16(jit_pc, 0x2108); // fld fa0, 0(a0)
    }
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret

    // Clear Output Tracking
    vtable.compiled_clear_output_tracking =
        (void (*)(void*, void*))jit_pc;
    jit_li(num_outputs, t0, li_instruction_cache, &li_instruction_cache_len);
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_16(jit_pc, 0x4301); // li t1, 0
    jit_pc = jit_write_16(jit_pc, 0x53fd); // li t2, -1
    jit_pc = jit_write_32(jit_pc, jit_bge(t1, t0, 22)); // bge t1, t0, loop end
    jit_pc = jit_write_32(jit_pc, 0x00053023); // sd zero, 0(a0)
    jit_pc = jit_write_32(jit_pc, 0x00759023); // sh t2, 0(a1)
    jit_pc = jit_write_16(jit_pc, 0x0305); // addi t1, t1, 1
    jit_pc = jit_write_16(jit_pc, 0x0521); // addi a0, a0, 8
    jit_pc = jit_write_16(jit_pc, 0x0589); // aadi a1, a1, 2
    jit_pc = jit_write_32(jit_pc, jit_j(-18)); // j loop top
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret

    // Clear Activity
    vtable.compiled_clear_activity =
        (void (*)(void*))jit_pc;
    jit_li(table_bytes, t0, li_instruction_cache, &li_instruction_cache_len); // t0 = table size (one copy of the mirror)
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_16(jit_pc, 0x92aa); // c.add t0, a0
    if (!discrete) {
        jit_pc = jit_write_32(jit_pc, 0xf2000053); // fmv.d.x ft0, zero
    }
    jit_pc = jit_write_32(jit_pc, jit_bge(a0, t0, 16));
    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x00051023); // sh zero, 0(a0)
    } else {
        jit_pc = jit_write_32(jit_pc, 0x00053027); // fsd ft0, 0(a0)
    }
    jit_pc = jit_write_32(jit_pc, jit_addi(a0, a0, data_size)); // addi a0, a0, data_size
    jit_pc = jit_write_32(jit_pc, jit_j(-12)); // j loop top
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret

    size_t vlenb = rvv_vlenb();
    bool use_rvv = vlenb != 0 && getenv("CRISP_NO_RVV") == NULL;
    if (use_rvv) {
    ////////////////////////////////////////////////////////////////////////
    // Run, with the V extension
    ////////////////////////////////////////////////////////////////////////
    // Every timestep:
    //   1. Vector pass over the current row, one LMUL=4 chunk at a time:
    //      load, clamp, compare against the thresholds (constant pool),
    //      add the carry over into the next row, and write each neuron's
    //      fired flag back into its (now consumed) current row cell: 0/-1
    //      (discrete) or 0.0/1.0 (non-discrete).
    //   2. Scalar pass over the neurons with synapses or output tracking:
    //      one load for the flag, then 3 instructions per synapse
    //      (load, add the masked weight / fmadd weight * flag, store).
    //   3. Clear the current row with vector stores.
    // Every cell is at a constant offset from the current row, addressed
    // from a window base register (row + 2048 + k * 4096) so the signed
    // 12-bit offsets reach 4 KiB per register.
    auto emit = [&](uint32_t instruction) { jit_pc = jit_write_32(jit_pc, instruction); };
    auto emit_cache = [&]() {
        for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
            jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
        }
    };
    auto emit_li = [&](uint64_t v, Register r) {
        jit_li(v, r, li_instruction_cache, &li_instruction_cache_len);
        emit_cache();
    };
    bool e64 = !discrete;
    uint32_t vtype = rv_vtype(discrete ? 1 : 3, 2);
    size_t lanes = vlenb * 4 / data_size; // one LMUL=4 register group
    size_t chunks = (neuron_count + lanes - 1) / lanes;

    vector<NeuronDesc*> by_index(neuron_count, NULL);
    for (NeuronDesc* n : nodes) {
        by_index[n->index] = n;
    }
    // Charges start at 0 >= min_potential and only move through synapses and
    // input spikes, so a chunk with no input and no negative incoming
    // weight never needs the min potential clamp
    vector<bool> may_go_below_min(neuron_count, false);
    for (NeuronDesc* n : nodes) {
        if (n->is_input) {
            may_go_below_min[n->index] = true;
        }
        for (SynapseDesc& e : n->outgoing) {
            if (e.weight < 0) {
                may_go_below_min[e.to] = true;
            }
        }
    }
    auto has_synapses = [](NeuronDesc* n) {
        for (SynapseDesc& e : n->outgoing) {
            if (e.weight != 0) return true;
        }
        return false;
    };
    struct Chunk {
        bool any_clamp = false, any_carry = false, all_carry = true, any_scalar = false;
        size_t count = 0, thr_off = 0, carry_off = 0, min_off = 0;
        string thr, carry, minp;
    };
    vector<Chunk> chunk_info(chunks);
    for (size_t c = 0; c < chunks; c++) {
        Chunk& ci = chunk_info[c];
        ci.count = min(lanes, neuron_count - c * lanes);
        for (size_t k = 0; k < ci.count; k++) {
            NeuronDesc* n = by_index[c * lanes + k];
            bool carry = (leak == 'n') || (leak == 'c' && n->leak == 0);
            ci.any_clamp |= may_go_below_min[n->index];
            ci.any_carry |= carry;
            ci.all_carry &= carry;
            ci.any_scalar |= has_synapses(n) || n->is_output;
            if (discrete) {
                int16_t t = (int16_t)n->threshold;
                uint16_t m = carry ? 0xFFFF : 0;
                int16_t mp = (int16_t)max((int32_t)n->min_potential, (int32_t)INT16_MIN);
                ci.thr.append((const char*)&t, 2);
                ci.carry.append((const char*)&m, 2);
                ci.minp.append((const char*)&mp, 2);
            } else {
                double t = n->threshold;
                uint64_t m = carry ? ~(uint64_t)0 : 0;
                double mp = n->min_potential;
                ci.thr.append((const char*)&t, 8);
                ci.carry.append((const char*)&m, 8);
                ci.minp.append((const char*)&mp, 8);
            }
        }
    }

    // Constant pool right before the run code, addressed from a5:
    // non-discrete weights first (so most are in fld's offset range), then
    // the per chunk threshold and leak flag vectors
    jit_pc = (uint8_t*)(((uintptr_t)jit_pc + 7) & ~(uintptr_t)7);
    uint8_t* pool = jit_pc;
    map<uint64_t, size_t> dpool;
    if (!discrete) {
        for (NeuronDesc* n : nodes) {
            for (SynapseDesc& e : n->outgoing) {
                uint64_t bits = fp_to_int_pun(e.weight);
                if (e.weight != 0 && dpool.count(bits) == 0) {
                    memcpy(jit_pc, &bits, 8);
                    dpool[bits] = jit_pc - pool;
                    jit_pc += 8;
                }
            }
        }
    }
    map<string, size_t> vpool;
    auto add_vec = [&](const string& v) {
        if (vpool.count(v) == 0) {
            memcpy(jit_pc, v.data(), v.size());
            vpool[v] = jit_pc - pool;
            jit_pc += (v.size() + 7) & ~(size_t)7;
        }
        return vpool[v];
    };
    for (Chunk& ci : chunk_info) {
        ci.thr_off = add_vec(ci.thr);
        if (ci.any_carry && !ci.all_carry) ci.carry_off = add_vec(ci.carry);
        if (configurable_min_potential && ci.any_clamp) ci.min_off = add_vec(ci.minp);
    }

    // Window base registers
    const uint64_t window = 4096;
    static const Register window_regs[] = {t6, s6, s7, s8, s9, s10, s11, s0};
    uint64_t max_off = 2 * row_stride;
    for (NeuronDesc* n : nodes) {
        for (SynapseDesc& e : n->outgoing) {
            max_off = max(max_off, (uint64_t)e.delay * row_stride + (uint64_t)(e.to + 1) * data_size);
        }
    }
    size_t windows_used = max((size_t)1, min((size_t)((max_off + window - 1) / window), (size_t)8));

    // Discrete: the weights used by the most neurons (other than 0 / +-1,
    // which need no register) go in the window registers left over.
    // Non-discrete: in free caller saved float registers.
    map<int16_t, Register> weight_reg;
    map<uint64_t, Register> fweight_reg;
    {
        map<uint64_t, size_t> uses; // neurons using each weight
        for (NeuronDesc* n : nodes) {
            set<uint64_t> ws;
            for (SynapseDesc& e : n->outgoing) {
                if (e.weight == 0) continue;
                if (discrete) {
                    int16_t w = (int16_t)e.weight;
                    if (w != 1 && w != -1) ws.insert((uint64_t)(int64_t)w);
                } else {
                    ws.insert(fp_to_int_pun(e.weight));
                }
            }
            for (uint64_t w : ws) uses[w]++;
        }
        vector<pair<size_t, uint64_t>> order;
        for (auto& u : uses) order.push_back(make_pair(u.second, u.first));
        sort(order.rbegin(), order.rend());
        static const Register fregs[] = {fa0, fa1, fa2, fa3, fa4, fa5, ft2, ft4, ft5, ft6, ft7, ft8}; // ft0, ft9-ft11: synapse temps
        for (size_t i = 0; i < order.size(); i++) {
            if (discrete && windows_used + i < 8) {
                weight_reg[(int16_t)(int64_t)order[i].second] = window_regs[windows_used + i];
            } else if (!discrete && i < sizeof(fregs) / sizeof(fregs[0])) {
                fweight_reg[order[i].second] = fregs[i];
            }
        }
    }

    // a0 = duration, a1 = *charge_table, a2 = *fire_count, a3 = *last_fire,
    // a4 = *timestep
    vtable.compiled_run =
        (void (*)(size_t, void*, void*, void*, size_t*))jit_pc;

    // Prologue: save s0-s11
    // Prologue: save s0-s11 and ra (ra is a synapse temp below)
    static const Register saved[] = {s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11, ra};
    emit(jit_addi(sp, sp, -112));
    for (size_t i = 0; i < 13; i++) {
        emit(jit_sd(saved[i], sp, i * 8));
    }
    emit(jit_add(s1, a1, zero)); // mv s1, a1 | s1 = *charge_table
    emit(jit_add(s2, a2, zero)); // mv s2, a2 | s2 = *fire_count
    emit(jit_add(s3, a3, zero)); // mv s3, a3 | s3 = *last_fire
    emit(jit_add(s4, a4, zero)); // mv s4, a4 | s4 = *timestep
    emit(jit_addi(a1, zero, 0)); // a1 = 0, outer loop (ts)
    emit_li(row_stride, a3);     // a3 = row stride in bytes
    emit_li(table_rows - 1, a4); // a4 = table_mask
    if (discrete) {
        // s5 = min_potential (charges are int16, a lower one never clamps)
        emit_li((uint64_t)(int64_t)max((int32_t)min_potential, (int32_t)INT16_MIN), s5);
    } else {
        jit_fli(min_potential, t2, ft3, li_instruction_cache, &li_instruction_cache_len); // ft3 = min_potential
        emit_cache();
        jit_fli(1.0, t2, fa6, li_instruction_cache, &li_instruction_cache_len); //          fa6 = 1.0
        emit_cache();
    }
    emit_li((uint64_t)(uintptr_t)pool, a5); // a5 = constant pool
    emit_li(window, a6);                    // a6 = window size
    for (auto& wr : weight_reg) {
        emit_li((uint64_t)(int64_t)wr.first, wr.second); // weight register
    }
    for (auto& wr : fweight_reg) {
        size_t off = dpool[wr.first];
        if (off < 2048) {
            emit(jit_fld(wr.second, a5, off)); // fld fW, off(a5)
        } else {
            double w;
            memcpy(&w, &wr.first, 8);
            jit_fli(w, t2, wr.second, li_instruction_cache, &li_instruction_cache_len);
            emit_cache();
        }
    }
    emit_li(lanes, t0);
    emit(jit_vsetvli(t0, vtype));                  // vsetvli zero, t0, e16/e64, m4, ta, ma
    emit(jit_vop(0x17, 1, 0, 0, OPIVI, 28));       // vmv.v.i v28, 0

    // Outer Loop
    uint8_t* outer_loop_branch_backwards_jump_target = jit_pc;
    if (run_time_inclusive) {
        emit(jit_bge(a0, a1, 12)); // bge a0, a1, +12 | skip the far jump below
    } else {
        emit(jit_blt(a1, a0, 12)); // blt a1, a0, +12 | skip the far jump below
    }
    uint8_t* outer_loop_branch_patch_point = jit_pc;
    emit(0); // far jump patch-point (auipc t0)
    emit(0); // far jump patch-point (jalr zero, t0)
    emit(0x000a3603);            // ld a2, 0(s4)    | a2 = *timestep
    emit(jit_add(a2, a2, a1));   // add a2, a2, a1  | internal_ts = timestep + ts
    emit(jit_and(a2, a2, a4));   // and a2, a2, a4  | internal_ts &= table_mask
    emit(jit_mul(t1, a2, a3));   // mul t1, a2, a3  | row offset
    emit(jit_add(t6, s1, t1));   // add t6, s1, t1  | start of current row
    emit(jit_addi(t6, t6, 1024)); // window 0 = row + 2048
    emit(jit_addi(t6, t6, 1024));
    for (size_t k = 1; k < windows_used; k++) {
        emit(jit_add(window_regs[k], window_regs[k - 1], a6)); // next window
    }

    // Address of row + off: a window register and its offset. Windows past
    // the registers go through t4, rebuilt only when the window changes
    // (the body is straight line code, so tracking it here is exact).
    int64_t t4_window = -1;
    auto addr = [&](uint64_t off, Register* base, int16_t* imm) {
        uint64_t k = off / window;
        *imm = (int16_t)((int64_t)(off % window) - 2048);
        if (k < windows_used) {
            *base = window_regs[k];
            return;
        }
        if ((int64_t)k != t4_window) {
            jit_addi_large(t4, t6, k * window, t5, li_instruction_cache, &li_instruction_cache_len);
            emit_cache();
            t4_window = k;
        }
        *base = t4;
    };
    auto row_ptr = [&](uint64_t off, Register r) { // r = row + off
        Register b;
        int16_t i;
        addr(off, &b, &i);
        emit(jit_addi(r, b, i));
    };
    auto pool_ptr = [&](size_t off, Register r) { // r = pool + off
        jit_addi_large(r, a5, off, r, li_instruction_cache, &li_instruction_cache_len);
        emit_cache();
    };
    long cur_vl = -1;
    auto set_vl = [&](size_t count) {
        if ((long)count != cur_vl) {
            emit_li(count, t0);
            emit(jit_vsetvli(t0, vtype));
            cur_vl = count;
        }
    };

    // 1. Vector pass
    uint32_t cmp_f6 = threshold_inclusive ? (discrete ? 0x1d : 0x19) : 0x1b; // vmsle / vmfle : vmslt / vmflt
    uint32_t cmp_f3 = discrete ? OPIVV : OPFVV;
    for (size_t c = 0; c < chunks; c++) {
        Chunk& ci = chunk_info[c];
        uint64_t off = c * lanes * data_size;
        set_vl(ci.count);
        row_ptr(off, t0);
        emit(jit_vle(4, t0, e64)); //                                      v4 = charges
        if (ci.any_clamp) {
            if (configurable_min_potential) {
                pool_ptr(ci.min_off, t1);
                emit(jit_vle(8, t1, e64)); //                              v8 = min potentials (v8 is reloaded with the thresholds below)
                emit(discrete ? jit_vop(0x07, 1, 4, 8, OPIVV, 4)   //      vmax.vv v4, v4, v8
                              : jit_vop(0x06, 1, 4, 8, OPFVV, 4)); //      vfmax.vv v4, v4, v8
            } else {
                emit(discrete ? jit_vop(0x07, 1, 4, s5, OPIVX, 4)   //      vmax.vx v4, v4, s5
                              : jit_vop(0x06, 1, 4, ft3, OPFVF, 4)); //    vfmax.vf v4, v4, ft3
            }
        }
        pool_ptr(ci.thr_off, t1);
        emit(jit_vle(8, t1, e64)); //                                      v8 = thresholds
        emit(jit_vop(cmp_f6, 1, 8, 4, cmp_f3, 0)); //                      v0 = thr <= / < charge (fired)
        if (ci.any_carry) {
            emit(jit_vop(0x17, 0, 4, 0, OPIVI, 12)); //                    vmerge.vim v12, v4, 0, v0 | fired ? 0 : charge
            if (!ci.all_carry) {
                pool_ptr(ci.carry_off, t1);
                emit(jit_vle(16, t1, e64)); //                             v16 = leak flags
                emit(jit_vop(0x09, 1, 12, 16, OPIVV, 12)); //              vand.vv v12, v12, v16
            }
            row_ptr(row_stride + off, t2);
            emit(jit_vle(16, t2, e64)); //                                 v16 = next row
            emit(jit_vop(0x00, 1, 16, 12, discrete ? OPIVV : OPFVV, 16)); // vadd.vv / vfadd.vv v16, v16, v12
            emit(jit_vse(16, t2, e64)); //                                 store next row
        }
        if (ci.any_scalar) {
            if (discrete) {
                emit(jit_vop(0x17, 0, 28, 0x1f, OPIVI, 12)); //            vmerge.vim v12, v28, -1, v0 | fired ? -1 : 0
            } else {
                emit(jit_vop(0x17, 0, 28, fa6, OPFVF, 12)); //             vfmerge.vfm v12, v28, fa6, v0 | fired ? 1.0 : 0.0
            }
            emit(jit_vse(12, t0, e64)); //                                 flags into the current row
        }
    }

    // 2. Scalar pass
    for (size_t idx = 0; idx < neuron_count; idx++) {
        NeuronDesc* n = by_index[idx];
        bool syn = has_synapses(n);
        if (!syn && !n->is_output) {
            continue;
        }
        Register fb;
        int16_t fi;
        addr(idx * data_size, &fb, &fi);
        // a7 = fired: -1 / 0 (discrete) or 1 / 0 (non-discrete outputs),
        // fa7 = 1.0 / 0.0 (non-discrete synapses)
        if (discrete) {
            emit(jit_lh(a7, fb, fi)); //                     lh a7, flag
        } else {
            if (syn) {
                emit(jit_fld(fa7, fb, fi)); //               fld fa7, flag
            }
            if (n->is_output) {
                emit(jit_ld(a7, fb, fi)); //                 ld a7, flag
                emit(jit_snez(a7, a7)); //                   snez a7, a7
            }
        }

        // Output tracking: fire_count[id] += fired, last_fire[id] = fired ? ts : last_fire[id]
        if (n->is_output) {
            uint64_t id = n->output_id;
            Register cb = s2, lb = s3;
            int16_t co = id * 8, lo = id * 2;
            if (id * 8 >= 2048) {
                emit_li(id * 8, t5);
                emit(jit_add(t5, s2, t5));
                cb = t5, co = 0;
                t4_window = -1; // keep it simple: t4/t5 were reused
            }
            emit(jit_ld(t1, cb, co)); //                     ld t1, fire_count[id]
            emit(discrete ? jit_sub(t1, t1, a7) : jit_add(t1, t1, a7)); // += fired
            emit(jit_sd(t1, cb, co)); //                     sd t1, fire_count[id]
            if (id * 2 >= 2048) {
                emit_li(id * 2, t5);
                emit(jit_add(t5, s3, t5));
                lb = t5, lo = 0;
            }
            emit(jit_lh(t1, lb, lo)); //                     lh t1, last_fire[id]
            emit(jit_czero_eqz(t3, a1, a7)); //              t3 = fired ? ts : 0
            emit(jit_czero_nez(t2, t1, a7)); //              t2 = fired ? 0 : last fire
            emit(jit_or(t1, t2, t3)); //                     or t1, t2, t3
            emit(jit_sh(t1, lb, lo)); //                     sh t1, last_fire[id]
        }

        // Synapses. Sorted by window (only those past the window registers,
        // which need t4 rebuilt), then weight (one masked weight / weight
        // load per group), then address. Emitted in batches of up to 4: all
        // the loads first, then the adds and stores, so the in-order core
        // doesn't stall on each load (a neuron's destinations are distinct,
        // so the batch is independent).
        size_t stride = row_stride;
        auto dest_of = [&](const SynapseDesc& e) { return (uint64_t)e.delay * stride + (uint64_t)e.to * data_size; };
        auto win_key = [&](const SynapseDesc& e) -> uint64_t {
            uint64_t k = dest_of(e) / window;
            return k < windows_used ? 0 : k;
        };
        std::sort(n->outgoing.begin(), n->outgoing.end(), [&](const SynapseDesc& a, const SynapseDesc& c) {
            if (win_key(a) != win_key(c)) {
                return win_key(a) < win_key(c);
            }
            if (a.weight != c.weight) {
                return a.weight < c.weight;
            }
            return dest_of(a) < dest_of(c);
        });
        vector<SynapseDesc*> live;
        for (SynapseDesc& e : n->outgoing) {
            if (e.weight != 0) live.push_back(&e); // weight 0: no effect, no code
        }
        static const Register itmp[] = {t1, t0, a2, ra};
        static const Register ftmp[] = {ft0, ft9, ft10, ft11};
        double last_weight = 0.0;
        bool has_last_weight = false;
        for (size_t first = 0; first < live.size();) {
            size_t end = first + 1;
            while (end < live.size() && end - first < 4 && win_key(*live[end]) == win_key(*live[first])) {
                end++;
            }
            Register base[4];
            int16_t imm[4];
            for (size_t j = first; j < end; j++) {
                addr(dest_of(*live[j]), &base[j - first], &imm[j - first]);
                emit(discrete ? jit_lh(itmp[j - first], base[j - first], imm[j - first])     // lh tmp, dest
                              : jit_fld(ftmp[j - first], base[j - first], imm[j - first])); // fld tmp, dest
            }
            for (size_t j = first; j < end; j++) {
                double weight = live[j]->weight;
                bool new_weight = !has_last_weight || weight != last_weight;
                Register b = base[j - first];
                int16_t i = imm[j - first];
                if (discrete) {
                    Register v = itmp[j - first];
                    int16_t w = (int16_t)weight;
                    if (new_weight && w != 1 && w != -1) {
                        if (weight_reg.count(w)) {
                            emit(jit_and(t3, weight_reg[w], a7)); // t3 = fired ? weight : 0
                        } else {
                            emit_li((uint64_t)(int64_t)w, t2);
                            emit(jit_and(t3, t2, a7)); //            t3 = fired ? weight : 0
                        }
                    }
                    if (w == 1) {
                        emit(jit_sub(v, v, a7)); //                  sub tmp, tmp, a7 (a7 = -1 if fired)
                    } else if (w == -1) {
                        emit(jit_add(v, v, a7)); //                  add tmp, tmp, a7
                    } else {
                        emit(jit_add(v, v, t3)); //                  add tmp, tmp, t3
                    }
                    emit(jit_sh(v, b, i)); //                        sh tmp, dest
                } else {
                    Register v = ftmp[j - first];
                    Register wr = ft1;
                    auto it = fweight_reg.find(fp_to_int_pun(weight));
                    if (it != fweight_reg.end()) {
                        wr = it->second;
                    } else if (new_weight) {
                        size_t off = dpool[fp_to_int_pun(weight)];
                        if (off < 2048) {
                            emit(jit_fld(ft1, a5, off)); //          fld ft1, weight
                        } else {
                            jit_fli(weight, t2, ft1, li_instruction_cache, &li_instruction_cache_len);
                            emit_cache();
                        }
                    }
                    // weight * 1.0 / 0.0 is exact, so this rounds exactly like an add
                    emit(jit_fmadd_d(v, wr, fa7, v)); //             fmadd.d tmp, fW, fa7, tmp
                    emit(jit_fsd(v, b, i)); //                       fsd tmp, dest
                }
                last_weight = weight;
                has_last_weight = true;
            }
            first = end;
        }
    }

    // 3. Clear the current row
    for (size_t c = 0; c < chunks; c++) {
        set_vl(chunk_info[c].count);
        row_ptr(c * lanes * data_size, t0);
        emit(jit_vse(28, t0, e64)); // vse v28, (t0)
    }

    emit(jit_addi(a1, a1, 1)); // outer loop (ts)
    uint32_t far_j_cache[2];
    jit_far_j(-(jit_pc - outer_loop_branch_backwards_jump_target), t0, far_j_cache);
    emit(far_j_cache[0]);
    emit(far_j_cache[1]);
    jit_far_j(jit_pc - outer_loop_branch_patch_point, t0, far_j_cache);
    jit_write_32(outer_loop_branch_patch_point, far_j_cache[0]);
    jit_write_32(outer_loop_branch_patch_point + 4, far_j_cache[1]);

    // Outer Loop End
    emit(0x000a3303);          // ld t1, 0(s4)
    emit(jit_add(t1, t1, a0)); // add t1, t1, a0
    if (run_time_inclusive) {
        emit(jit_addi(t1, t1, 1));
    }
    emit(0x006a3023);          // sd t1, 0(s4)

    // Epilogue
    for (size_t i = 0; i < 13; i++) {
        emit(jit_ld(saved[i], sp, i * 8));
    }
    emit(jit_addi(sp, sp, 112));
    emit(0x00008067); // ret
    } else {
    // Run
    // a0 = duration
    // a1 = *charge_table
    // a2 = *fire_count
    // a3 = *last_fire
    // a4 = *timestep
    vtable.compiled_run =
        (void (*)(size_t, void*, void*, void*, size_t*))jit_pc;
    jit_pc = jit_write_16(jit_pc, 0x7179); // addi sp, sp, -48
    jit_pc = jit_write_16(jit_pc, 0xe026); // sd s1, 0(sp)
    jit_pc = jit_write_16(jit_pc, 0xe44a); // sd s2, 8(sp)
    jit_pc = jit_write_16(jit_pc, 0xe84e); // sd s3, 16(sp)
    jit_pc = jit_write_16(jit_pc, 0xec52); // sd s4, 24(sp)
    jit_pc = jit_write_16(jit_pc, 0xf056); // sd s5, 32(sp)
    jit_pc = jit_write_16(jit_pc, 0x84ae); // mv s1, a1 | s1 = *charge_table
    jit_pc = jit_write_16(jit_pc, 0x8932); // mv s2, a2 | s2 = *fire_count
    jit_pc = jit_write_16(jit_pc, 0x89b6); // mv s3, a3 | s3 = *last_fire
    jit_pc = jit_write_16(jit_pc, 0x8a3a); // mv s4, a4 | s4 = *timestep
    jit_pc = jit_write_32(jit_pc, jit_addi(a1, zero, 0)); // a1 = 0, outer loop (ts)
    jit_pc = jit_write_32(jit_pc, 0x000a3603); // ld a2, 0(s4) | a2 = *timestep
    jit_li(row_stride, a3, li_instruction_cache, &li_instruction_cache_len); // a3 = row stride in bytes
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_li(table_rows - 1, a4, li_instruction_cache, &li_instruction_cache_len); // a4 = table_mask
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }

    // Load network-wide min_potential once, nothing else in run touches it
    if (discrete) {
        jit_li((int16_t)min_potential, s5, li_instruction_cache, &li_instruction_cache_len); // s5 = min_potential
    } else {
        jit_fli(min_potential, t2, ft3, li_instruction_cache, &li_instruction_cache_len); //   ft3 = min_potential
    }
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }

    // Outer Loop:
    uint8_t* outer_loop_branch_backwards_jump_target = jit_pc;
    if (run_time_inclusive) {
        jit_pc = jit_write_32(jit_pc, jit_bge(a0, a1, 12)); // bge a0, a1, +12 | skip the far jump below
    } else {
        jit_pc = jit_write_32(jit_pc, jit_blt(a1, a0, 12)); // blt a1, a0, +12 | skip the far jump below
    }
    uint8_t* outer_loop_branch_patch_point = jit_pc;
    jit_pc = jit_write_32(jit_pc, 0); // far jump patch-point (auipc t0)
    jit_pc = jit_write_32(jit_pc, 0); // far jump patch-point (jalr zero, t0)
    jit_pc = jit_write_32(jit_pc, 0x000a3603); // ld a2, 0(s4)         | a2 = *timestep, load fresh each time TODO see if this can be eliminated
    jit_pc = jit_write_16(jit_pc, 0x962e); // add a2, a2, a1           | internal_ts = timestep + ts
    jit_pc = jit_write_16(jit_pc, 0x8e79); // and a2, a2, a4           | internal_ts &= table_mask
    jit_pc = jit_write_16(jit_pc, 0x82a6); // mv t0, s1                | t0 = charge_table
    jit_pc = jit_write_32(jit_pc, 0x02d60333); // mul t1, a2, a3       | t1 = internal_ts * row_stride (row offset)
    jit_pc = jit_write_16(jit_pc, 0x929a); //add t0, t0, t1            | t0 = charge_table + row offset
    jit_pc = jit_write_16(jit_pc, 0x8796); // mv a5, t0                | a5 = start of current row

    // There's no separate min potential reset loop, the clamp is folded
    // into each neuron's charge load below. Every synapse has a delay >= 1 so
    // nothing writes to the current row while we walk it.

    // a5 = current neuron's cell in the current row (advances per neuron)
    // a6 = current neuron's cell in the next row (advances per neuron)
    // a7 = neuron fired bool
    // t6 = start of current row, stays put. The charge table is mirrored so
    //      row (internal_ts + d) is always t6 + d * row_stride, no wraparound
    jit_pc = jit_write_32(jit_pc, jit_add(t6, a5, zero)); // mv t6, a5 | t6 = start of current row
    jit_pc = jit_write_32(jit_pc, jit_add(a6, a5, a3)); // add a6, a5, a3 | next row, never wraps thanks to the mirror

    // Begin Individual Neuron Code
    double last_threshold = 0.0;
    bool has_last_threshold = false;
    double last_min = 0.0;
    bool has_last_min = false;

    if (!discrete) {
       jit_pc = jit_write_32(jit_pc, 0xf20002d3);  // fmv.d.x. ft5, zero | for zeroing out charge table cells
    }

    // A synapse's destination cell is t6 + delay * row_stride + to * data_size,
    // all known now. Most of the time that fits straight into the load/store's
    // 12-bit offset. Otherwise t4 = t6 + delay * row_stride is built once per
    // run of synapses sharing a delay (they're sorted by delay), and only if
    // the column still doesn't fit is the full address built in t0.
    int64_t delay_base = -1; // delay t4 currently points at, -1 = none
    auto synapse_addr = [&](const SynapseDesc* e, Register* base, int16_t* disp) {
        int64_t row_off = (int64_t)e->delay * row_stride;
        int64_t cell_off = (int64_t)e->to * data_size;
        if (row_off + cell_off < 2048) {
            *base = t6;
            *disp = row_off + cell_off;
            return;
        }
        if (delay_base != e->delay) {
            jit_addi_large(t4, t6, row_off, t5, li_instruction_cache, &li_instruction_cache_len); // t4 = row of this delay
            for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
            }
            delay_base = e->delay;
        }
        if (cell_off < 2048) {
            *base = t4;
            *disp = cell_off;
            return;
        }
        jit_addi_large(t0, t4, cell_off, t5, li_instruction_cache, &li_instruction_cache_len); // t0 = full address
        for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
            jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
        }
        *base = t0;
        *disp = 0;
    };

    for (NeuronDesc* n : nodes) {
        delay_base = -1; // t4 is reused for output tracking below
        // Carry over the charge of a neuron that didn't fire unless it leaks
        bool carry_over = (leak == 'n') || (leak == 'c' && n->leak == 0);

        if (discrete) {
            // t0 = neuron charge
            // x0 = zero, for zeroing out cell
            // a7 = neuron fired
            // t6 = charge_table_addr

            if (configurable_min_potential) {
                // s5 = this neuron's min_potential (charges are int16, a lower one never clamps)
                jit_li((uint64_t)(int64_t)max((int32_t)n->min_potential, (int32_t)INT16_MIN), s5, li_instruction_cache, &li_instruction_cache_len);
                for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                    jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                }
            }
            jit_pc = jit_write_32(jit_pc, 0x00079283); // lh t0, 0(a5)         | load neuron charge into t0
            jit_pc = jit_write_32(jit_pc, 0x0152af33); // slt t5, t0, s5       | t5 = charge < min_potential
            jit_pc = jit_write_32(jit_pc, 0x405a8e33); // sub t3, s5, t0       | t3 = min_potential - charge
            jit_pc = jit_write_32(jit_pc, 0x0fee5e33); // czero.eqz t3, t3, t5 | t3 = below_min ? delta : 0
            jit_pc = jit_write_16(jit_pc, 0x92f2); //     add t0, t0, t3       | charge = max(charge, min_potential)

            // In both cases we're asking is (charge < threshold)
            // If this is true, we don't fire
            // Therefore, afterwards we need to flip the condition
            if (threshold_inclusive) {
                jit_pc = jit_write_32(jit_pc, jit_slti(a7, t0, (int16_t)n->threshold)); // using <= for inclusive comparison (subtracting 1 from threshold lowers the bar to fire)
            } else {
                jit_pc = jit_write_32(jit_pc, jit_slti(a7, t0, (int16_t)n->threshold + 1)); // using < for exclusive comparison
            }

            jit_pc = jit_write_32(jit_pc, 0x0018b893); // stliu a7, a7, 1 | Fliping the condition from above

            if (carry_over) {
                jit_pc = jit_write_32(jit_pc, 0x0f12f3b3); // czero.nez t2, t0, a7 | move charge into register if not fired, otherwise 0
                jit_pc = jit_write_32(jit_pc, 0x00081303); // lh t1, 0(a6)         | load next row charge
                jit_pc = jit_write_16(jit_pc, 0x931e); //     add t1, t1, t2       | add either 0 or carry-over charge
                jit_pc = jit_write_32(jit_pc, 0x00681023); // sh t1, 0(a6)         | store next row charge
            }

            jit_pc = jit_write_32(jit_pc, 0x00079023); // sh zero, 0(a5) | zero out cell in charge table

            if (n->is_output) {
                // Fire Count
                // t0 = fire_count
                // t4 = output_id (offset into fire_count array)

                jit_pc = jit_write_16(jit_pc, 0x82ca); // mv t0, s2

                jit_li(n->output_id, t4, li_instruction_cache, &li_instruction_cache_len);
                for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                    jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                }
                jit_pc = jit_write_32(jit_pc, jit_slli(t1, t4, 3)); // Shift to absolute offset

                jit_pc = jit_write_16(jit_pc, 0x929a); // add t0, t0, t1
                jit_pc = jit_write_32(jit_pc, 0x0002b303); // ld t1, 0(t0)
                jit_pc = jit_write_16(jit_pc, 0x9346); // add t1, t1, a7
                jit_pc = jit_write_32(jit_pc, 0x0062b023); // sd t1, 0(t0)

                // Last Fire
                // t0 = last_fire
                // t1 = output_id (offset into last_fire array)
                jit_pc = jit_write_16(jit_pc, 0x82ce); // mv t0, s3
                // Shift to absolute offset
                jit_pc = jit_write_32(jit_pc, jit_slli(t1, t4, 1));

                jit_pc = jit_write_16(jit_pc, 0x929a); // add t0, t0, t1
                jit_pc = jit_write_32(jit_pc, 0x00029303); // lh t1, 0(t0)
                jit_pc = jit_write_32(jit_pc, 0x406583b3); // sub t2, a1, t1 | t2 = ts - loaded_val (ts is relative to the start of run)
                jit_pc = jit_write_32(jit_pc, 0x0f13de33); // czero.eqz t3, t2, a7 | t3 = fired ? t2 : 0
                jit_pc = jit_write_16(jit_pc, 0x9372); // add t1, t1, t3 | add offset from above
                jit_pc = jit_write_32(jit_pc, 0x00629023); // sh t1, 0(t0) | store back
            }

            int16_t last_weight = 0;
            bool has_last_weight = false;

            std::sort(n->outgoing.begin(), n->outgoing.end(), [](const SynapseDesc& a_ref, const SynapseDesc& b_ref) { const SynapseDesc *a = &a_ref, *b = &b_ref;
                if (a->delay == b->delay) {
                    return a->weight < b->weight;
                } else {
                    return a->delay < b->delay;
                }
            });
            for (SynapseDesc& e_ref : n->outgoing) { SynapseDesc* e = &e_ref;
                if (e->weight == 0) continue; // no effect, don't emit code for it

                // t1 = destination charge
                // t2 = weight
                // t3 = fired ? weight : 0
                Register base;
                int16_t disp;
                synapse_addr(e, &base, &disp);

                jit_pc = jit_write_32(jit_pc, jit_lh(t1, base, disp)); // lh t1, disp(base) | load destination cell charge

                int16_t weight = e->weight;

                if (!has_last_weight || (has_last_weight && weight != last_weight)) {
                    jit_li(weight, t2, li_instruction_cache, &li_instruction_cache_len);
                    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                    }
                }

                jit_pc = jit_write_32(jit_pc, 0x0f13de33); // czero.eqz t3, t2, a7 | move weight if we fired, else move 0
                jit_pc = jit_write_16(jit_pc, 0x9372);     // add t1, t1, t3       | Add cmov result
                jit_pc = jit_write_32(jit_pc, jit_sh(t1, base, disp)); // sh t1, disp(base) | store back

                last_weight = weight;
                has_last_weight = true;
            }
        } else {
            // ft1 = neuron charge
            // ft2 = zero, for zeroing out cell
            // ft4 = neuron threshold
            // ft5 = zero, for zeroing out cell
            // a7 = neuron fired

            // Load threshold into ft4
            double threshold = n->threshold;

            if (!has_last_threshold || (has_last_threshold && threshold != last_threshold)) {
                jit_fli(threshold, t0, ft4, li_instruction_cache, &li_instruction_cache_len);
                for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                    jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                }
            }
            last_threshold = threshold;
            has_last_threshold = true;

            if (configurable_min_potential && (!has_last_min || n->min_potential != last_min)) {
                jit_fli(n->min_potential, t0, ft3, li_instruction_cache, &li_instruction_cache_len); // ft3 = this neuron's min_potential
                for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                    jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                }
                last_min = n->min_potential;
                has_last_min = true;
            }
            jit_pc = jit_write_32(jit_pc, 0x0007b087); // fld ft1, 0(a5)       | load neuron charge into ft1
            jit_pc = jit_write_32(jit_pc, 0x2a3090d3); // fmax.d ft1, ft1, ft3 | charge = max(charge, min_potential)
            if (threshold_inclusive) {
                jit_pc = jit_write_32(jit_pc, 0xa21208d3); // fle.d a7, ft4, ft1 | use <= for inclusive comparison
            } else {
                jit_pc = jit_write_32(jit_pc, 0xa21218d3); // flt.d a7, ft4, ft1 | use < for exclusive comparison
            }

            if (carry_over) {
                jit_pc = jit_write_32(jit_pc, 0xe20082d3); // fmv.x.d t0, ft1      | move charge into integer register
                jit_pc = jit_write_32(jit_pc, 0x0f12f3b3); // czero.nez t2, t0, a7 | move charge into register if not fired, otherwise 0
                jit_pc = jit_write_32(jit_pc, 0xf20380d3); // fmv.d.x ft1, t2      | move back into ft1
                jit_pc = jit_write_32(jit_pc, 0x00083107); // fld ft2, 0(a6)       | load next row
                jit_pc = jit_write_32(jit_pc, 0x0220f0d3); // fadd.d ft1, ft1, ft2 | add to next row
                jit_pc = jit_write_32(jit_pc, 0x00183027); // fsd ft1, 0(a6)       | store back
            }

            jit_pc = jit_write_32(jit_pc, 0x0057b027); // fsd ft5, 0(a5), Zero out neuron charge

            if (n->is_output) {
                // Fire Count
                // t0 = fire_count
                // t4 = output_id (offset into fire_count array)

                jit_pc = jit_write_16(jit_pc, 0x82ca); // mv t0, s2

                jit_li(n->output_id, t4, li_instruction_cache, &li_instruction_cache_len);
                for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                    jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                }
                jit_pc = jit_write_32(jit_pc, jit_slli(t1, t4, 3)); // Shift to absolute offset

                jit_pc = jit_write_16(jit_pc, 0x929a); // add t0, t0, t1
                jit_pc = jit_write_32(jit_pc, 0x0002b303); // ld t1, 0(t0)
                jit_pc = jit_write_16(jit_pc, 0x9346); // add t1, t1, a7
                jit_pc = jit_write_32(jit_pc, 0x0062b023); // sd t1, 0(t0)

                // Last Fire
                // t0 = last_fire
                // t1 = output_id (offset into last_fire array)
                jit_pc = jit_write_16(jit_pc, 0x82ce); // mv t0, s3

                // Shift to absolute offset
                jit_pc = jit_write_32(jit_pc, jit_slli(t1, t4, 1));

                jit_pc = jit_write_16(jit_pc, 0x929a); // add t0, t0, t1
                jit_pc = jit_write_32(jit_pc, 0x00029303); // lh t1, 0(t0)
                jit_pc = jit_write_32(jit_pc, 0x406583b3); // sub t2, a1, t1 | t2 = ts - loaded_val (ts is relative to the start of run)
                jit_pc = jit_write_32(jit_pc, 0x0f13de33); // czero.eqz t3, t2, a7 | t3 = fired ? t2 : 0
                jit_pc = jit_write_16(jit_pc, 0x9372); // add t1, t1, t3 | add offset from above
                jit_pc = jit_write_32(jit_pc, 0x00629023); // sh t1, 0(t0) | store back
            }

            double last_weight = 0.0;
            bool has_last_weight = false;

            std::sort(n->outgoing.begin(), n->outgoing.end(), [](const SynapseDesc& a_ref, const SynapseDesc& b_ref) { const SynapseDesc *a = &a_ref, *b = &b_ref;
                if (a->delay == b->delay) {
                    return a->weight < b->weight;
                } else {
                    return a->delay < b->delay;
                }
            });
            for (SynapseDesc& e_ref : n->outgoing) { SynapseDesc* e = &e_ref;
                if (e->weight == 0) continue; // no effect, don't emit code for it

                Register base;
                int16_t disp;
                synapse_addr(e, &base, &disp);
                jit_pc = jit_write_32(jit_pc, jit_fld(ft0, base, disp)); // fld ft0, disp(base) | load destination cell charge

                // Leaving this in an integer register so we can use a cmov next
                double weight = e->weight;

                if (!has_last_weight || (has_last_weight && weight != last_weight)) {
                    jit_li(fp_to_int_pun(weight), t1, li_instruction_cache, &li_instruction_cache_len);
                    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
                        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
                    }
                }

                jit_pc = jit_write_32(jit_pc, 0x0f1353b3); // czero.eqz t2, t1, a7, move weight if we fired, else move 0
                jit_pc = jit_write_32(jit_pc, jit_fmv_d_x(ft1, t2)); // Move whatever we got from cmov into ft1
                jit_pc = jit_write_32(jit_pc, 0x021070d3); // fadd.d ft1, ft0, ft1 | Add cmov result
                jit_pc = jit_write_32(jit_pc, jit_fsd(ft1, base, disp)); // fsd ft1, disp(base) | store back

                last_weight = weight;
                has_last_weight = true;
            }
        }

        // Advance to next neuron in row
        jit_pc = jit_write_32(jit_pc, jit_addi(a5, a5, data_size));
        jit_pc = jit_write_32(jit_pc, jit_addi(a6, a6, data_size));
    }
    // End Individual Neuron Code
    jit_pc = jit_write_16(jit_pc, 0x0585); // add a1, a1, 1 | outer loop (ts)
    // Far jumps, the unrolled neuron code can be larger than j's +-1MiB range
    uint32_t far_j_cache[2];
    jit_far_j(-(jit_pc - outer_loop_branch_backwards_jump_target), t0, far_j_cache);
    jit_pc = jit_write_32(jit_pc, far_j_cache[0]);
    jit_pc = jit_write_32(jit_pc, far_j_cache[1]);
    jit_far_j(jit_pc - outer_loop_branch_patch_point, t0, far_j_cache);
    jit_write_32(outer_loop_branch_patch_point, far_j_cache[0]);
    jit_write_32(outer_loop_branch_patch_point + 4, far_j_cache[1]);

    // Outer Loop End
    jit_pc = jit_write_32(jit_pc, 0x000a3303); // ld t1, 0(s4)
    jit_pc = jit_write_16(jit_pc, 0x932a); // add t1, t1, a0
    if (run_time_inclusive) {
        jit_pc = jit_write_16(jit_pc, 0x0305); // addi t1, t1, 1
    }
    jit_pc = jit_write_32(jit_pc, 0x006a3023); // sd t1, 0(s4)

    // No min potential clamp here. Clamping the next row would also clamp the
    // synapse events already waiting in it (and anything apply_spike adds
    // before the next run), unlike risp which only clamps integrated charge.
    // The next timestep's per-neuron clamp takes care of it instead.

    // Epilogue
    jit_pc = jit_write_16(jit_pc, 0x7a82); // ld s5, 32(sp)
    jit_pc = jit_write_16(jit_pc, 0x6a62); // ld s4, 24(sp)
    jit_pc = jit_write_16(jit_pc, 0x69c2); // ld s3, 16(sp)
    jit_pc = jit_write_16(jit_pc, 0x6922); // ld s2, 8(sp)
    jit_pc = jit_write_16(jit_pc, 0x6482); // ld s1, 0(sp)
    jit_pc = jit_write_16(jit_pc, 0x6145); // addi sp, sp, 48
    jit_pc = jit_write_16(jit_pc, 0x8082); // ret
    }

   // for (uint8_t* i = (uint8_t*)(void*)vtable.compiled_apply_spike; i < jit_pc; i++) {
   //     fwrite(i, 1, 1, stderr);
   // }
    // clang-format on

#endif

#ifdef ARM
    // clang-format off
    // Apply Spike
    vtable.compiled_apply_spike =
        (void (*)(void*, size_t, size_t, size_t, double))jit_pc;
    jit_pc = jit_write_32(jit_pc, 0x8b030021); // add x1, x1, x3           | timestep + time
    jit_li(table_rows - 1, x9, li_instruction_cache, &li_instruction_cache_len); // load table mask
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x8a090021); // and x1, x1, x9           | % table height
    jit_li(row_stride, x10, li_instruction_cache, &li_instruction_cache_len); // load row stride in bytes
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x9b0a7c21); // mul x1, x1, x10          | row offset in bytes
    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x8b020421); // add x1, x1, x2, lsl 1 | + neuron_id * data size
    } else {
        jit_pc = jit_write_32(jit_pc, 0x8b020c21); // add x1, x1, x2, lsl 3 | + neuron_id * data size
    }

    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x1e780003); // fcvtzs w3, d0     | convert value to int16
        jit_pc = jit_write_32(jit_pc, 0x78616802); // ldrh w2, [x0, x1] | load from x0 offset by x1
        jit_pc = jit_write_32(jit_pc, 0x0b030042); // add w2, w2, w3    | add spike
        jit_pc = jit_write_32(jit_pc, 0x78216802); // strh w2, [x0, x1] | store to x0 offset by x1
    } else {
        jit_pc = jit_write_32(jit_pc, 0xfc61681f); // ldr d31, [x0, x1] | load from x0 offset by x1
        jit_pc = jit_write_32(jit_pc, 0x1e602bff); // fadd d31, d31, d0 | add spike
        jit_pc = jit_write_32(jit_pc, 0xfc21681f); // str d31, [x0, x1] | store to x0 offset by x1
    }

    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // Output Count
    vtable.compiled_output_count =
        (size_t (*)(void*, size_t))jit_pc;
    jit_pc = jit_write_32(jit_pc, 0xf8617800); // ldr x0, [x0, x1, lsl #3]
    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // Last Fire
    vtable.compiled_output_last_fire =
        (ssize_t (*)(void*, size_t))jit_pc;
    jit_pc = jit_write_32(jit_pc, 0x78a17800); // ldrsh x0, [x0, x1, lsl #1]
    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // Neuron Charge
    vtable.compiled_neuron_charge =
        (double (*)(void*, size_t, size_t))jit_pc;
    jit_li(table_rows - 1, x9, li_instruction_cache, &li_instruction_cache_len); // table mask
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_li(row_stride, x10, li_instruction_cache, &li_instruction_cache_len); // row stride in bytes
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x8a09002b); // and x11, x1, x9          | timestep % (table_rows)
    jit_pc = jit_write_32(jit_pc, 0x9b0a016c); // madd x12, x11, x10, x0   | row * row_stride + base_addr

    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x78e2798d); // ldrsh w13, [x12, x2, lsl #1] | load from x12 offset by (x2 << 1)
        jit_pc = jit_write_32(jit_pc, 0x1e6201a0); // scvtf d0, w13                | convert charge to fp
    } else {
        jit_pc = jit_write_32(jit_pc, 0xfc627980); // ldr d0, [x12, x2, lsl #3] | load from x12 offset by (x2 << 3)
    }

    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // Clear Output Tracking
    // x0 = output count (size_t*)
    // x1 = output last fire (int16_t*)
    vtable.compiled_clear_output_tracking =
        (void (*)(void*, void*))jit_pc;
    jit_li(num_outputs, x9, li_instruction_cache, &li_instruction_cache_len); // get output count for loop
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x9280000a); // mov x10, -1            | load -1 for olf reset value
    jit_pc = jit_write_32(jit_pc, 0xaa1f03eb); // mov x11, xzr           | load 0 for loop var
    jit_pc = jit_write_32(jit_pc, 0xeb09017f); // cmp x11, x9            | for loop
    jit_pc = jit_write_32(jit_pc, 0x540000ea); // b.ge +7                | branch to end
    jit_pc = jit_write_32(jit_pc, 0xf900001f); // str xzr, [x0]          | reset output count to 0
    jit_pc = jit_write_32(jit_pc, 0x7900002a); // strh w10, [x1]         | reset output last fire to -1
    jit_pc = jit_write_32(jit_pc, 0x91002000); // add x0, x0, 8          | advance pointer
    jit_pc = jit_write_32(jit_pc, 0x91000821); // add x1, x1, 2          | advance pointer
    jit_pc = jit_write_32(jit_pc, 0x9100056b); // add x11, x11, 1        | advance loop var
    jit_pc = jit_write_32(jit_pc, 0x17fffff9); // b -7                   | top of for loop
    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // Clear Activity
    vtable.compiled_clear_activity =
        (void (*)(void*))jit_pc;
    jit_li(table_bytes, x9, li_instruction_cache, &li_instruction_cache_len); // table size (one copy of the mirror)
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_pc = jit_write_32(jit_pc, 0x8b000129); // add x9, x9, x0         | charge_table + size

    jit_pc = jit_write_32(jit_pc, 0xeb09001f); // cmp x0, x9             | for loop
    jit_pc = jit_write_32(jit_pc, 0x5400008a); // b.ge +5                | for loop

    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x7900001f); // strh wzr, [x0]     | store 0
        jit_pc = jit_write_32(jit_pc, 0x91000800); // add x0, x0, 2      | advance ptr
    } else {
        jit_pc = jit_write_32(jit_pc, 0xf900001f); // str wzr, [x0]      | store 0
        jit_pc = jit_write_32(jit_pc, 0x91002000); // add x0, x0, 8      | advance ptr
    }

    jit_pc = jit_write_32(jit_pc, 0x17fffffc); // b -5                   | top of loop
    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // Run
    // Neuron pass blocks: 8 int16 or 2 double cells (one q register) per
    // block, in index order. Each block's thresholds (and leak flags, when
    // they differ within the block) are 16-byte constants in a pool right
    // before the run code, read with one pc-relative ldr (literal). Lanes
    // past neuron_count are row padding: always 0, a threshold that never
    // fires.
    size_t lanes = 16 / (discrete ? 2 : 8);
    size_t blocks = (neuron_count + lanes - 1) / lanes;
    vector<NeuronDesc*> by_index(neuron_count, NULL);
    for (NeuronDesc* n : nodes) {
        by_index[n->index] = n;
    }
    // Charges start at 0 >= min_potential and only move through synapses and
    // input spikes, so a block with no input and no negative incoming weight
    // never needs the min potential clamp
    vector<bool> may_go_below_min(neuron_count, false);
    for (NeuronDesc* n : nodes) {
        if (n->is_input) {
            may_go_below_min[n->index] = true;
        }
        for (SynapseDesc& e : n->outgoing) {
            if (e.weight < 0) {
                may_go_below_min[e.to] = true;
            }
        }
    }
    struct Block {
        bool any_clamp = false, any_carry = false, all_carry = true;
        uint8_t thr[16], carry[16], minp[16];
    };
    vector<Block> block_info(blocks);
    for (size_t b = 0; b < blocks; b++) {
        Block& bi = block_info[b];
        for (size_t k = 0; k < lanes; k++) {
            size_t idx = b * lanes + k;
            NeuronDesc* n = idx < neuron_count ? by_index[idx] : NULL;
            bool carry = n != NULL && ((leak == 'n') || (leak == 'c' && n->leak == 0));
            if (n != NULL) {
                bi.any_clamp |= may_go_below_min[idx];
                bi.any_carry |= carry;
                bi.all_carry &= carry;
            }
            if (discrete) {
                int16_t t = n != NULL ? (int16_t)n->threshold : INT16_MAX;
                uint16_t c = carry ? 0xFFFF : 0;
                int16_t m = n != NULL ? (int16_t)max((int32_t)n->min_potential, (int32_t)INT16_MIN) : 0;
                memcpy(bi.thr + 2 * k, &t, 2);
                memcpy(bi.carry + 2 * k, &c, 2);
                memcpy(bi.minp + 2 * k, &m, 2);
            } else {
                double t = n != NULL ? n->threshold : INFINITY;
                uint64_t c = carry ? ~(uint64_t)0 : 0;
                double m = n != NULL ? n->min_potential : 0.0;
                memcpy(bi.thr + 8 * k, &t, 8);
                memcpy(bi.carry + 8 * k, &c, 8);
                memcpy(bi.minp + 8 * k, &m, 8);
            }
        }
    }
    map<string, uint8_t*> vliteral; // 16-byte constants
    map<uint64_t, uint8_t*> literal; // non-discrete weights
    jit_pc = (uint8_t*)(((uintptr_t)jit_pc + 15) & ~(uintptr_t)15);
    auto add_vliteral = [&](const uint8_t* v) {
        string key((const char*)v, 16);
        if (vliteral.count(key) == 0) {
            memcpy(jit_pc, v, 16);
            vliteral[key] = jit_pc;
            jit_pc += 16;
        }
    };
    for (Block& bi : block_info) {
        add_vliteral(bi.thr);
        if (bi.any_carry && !bi.all_carry) add_vliteral(bi.carry);
        if (configurable_min_potential && bi.any_clamp) add_vliteral(bi.minp);
    }
    if (!discrete) {
        for (NeuronDesc* n : nodes) {
            for (SynapseDesc& e : n->outgoing) {
                uint64_t bits = fp_to_int_pun(e.weight);
                if (e.weight != 0 && literal.count(bits) == 0) {
                    memcpy(jit_pc, &bits, 8);
                    literal[bits] = jit_pc;
                    jit_pc += 8;
                }
            }
        }
    }

    vtable.compiled_run =
        (void (*)(size_t, void*, void*, void*, size_t*))jit_pc;
    // x0 = duration
    // x1 = *charge_table
    // x2 = *fire_count
    // x3 = *last_fire
    // x4 = *timestep
    // x5 = outer_loop (ts)
    // x6 = row_stride (bytes)
    // x7 = table_rows - 1 (mask)
    // d31 = 0.0
    // Every cell the run loop touches is at a constant byte offset from x17,
    // the start of the current row: a neuron's cell at index * size, its
    // carry over cell one row_stride further, and a synapse destination at
    // delay * row_stride + to * size. Loads/stores take an unsigned 12-bit
    // offset scaled by the access size, so one base register covers a
    // 4096-cell window. x17 is the first window and x19-x28 (callee saved,
    // set once per timestep) the next ten. Offsets past those go through x11.
    size_t data_size_arm = discrete ? 2 : 8;
    const uint64_t window = 4096 * data_size_arm;
    static const Register window_regs[] = {x17, x19, x20, x21, x22, x23, x24, x25, x26, x27, x28};
    uint64_t max_off = 2 * row_stride;
    for (NeuronDesc* n : nodes) {
        for (SynapseDesc& e : n->outgoing) {
            max_off = max(max_off, (uint64_t)e.delay * row_stride + (uint64_t)(e.to + 1) * data_size_arm);
        }
    }
    size_t windows_used = min((size_t)((max_off + window - 1) / window), (size_t)11);
    windows_used = max(windows_used, (size_t)1);
    // Discrete: the weights used by the most neurons (other than 0 / +-1,
    // which need no register) get the callee saved registers the windows
    // don't use, loaded once per call, so selecting fired ? weight : 0 is a
    // single csel
    map<int16_t, Register> weight_reg;
    size_t extra_regs = 0;
    if (discrete) {
        map<int16_t, size_t> uses; // neurons using each weight
        for (NeuronDesc* n : nodes) {
            set<int16_t> ws;
            for (SynapseDesc& e : n->outgoing) {
                int16_t w = (int16_t)e.weight;
                if (w != 0 && w != 1 && w != -1) ws.insert(w);
            }
            for (int16_t w : ws) uses[w]++;
        }
        vector<pair<size_t, int16_t>> order;
        for (auto& u : uses) order.push_back(make_pair(u.second, u.first));
        sort(order.rbegin(), order.rend());
        size_t free_regs = 11 - windows_used; // x(18 + windows_used) .. x28
        for (size_t i = 0; i < order.size() && i < free_regs; i++) {
            weight_reg[order[i].second] = (Register)(x19 + windows_used - 1 + i);
        }
        extra_regs = weight_reg.size();
    }
    size_t saved_pairs = (windows_used - 1 + extra_regs + 1) / 2; // x19.. used, saved in pairs
    // emit(cell_op(...)): the argument is evaluated (and any address setup
    // it emits written) before jit_pc is read
    auto emit = [&](uint32_t instruction) { jit_pc = jit_write_32(jit_pc, instruction); };
    auto emit_li = [&](uint64_t v, Register r) {
        jit_li(v, r, li_instruction_cache, &li_instruction_cache_len);
        for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
            jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
        }
    };
    for (size_t p = 0; p < saved_pairs; p++) {
        jit_pc = jit_write_32(jit_pc, jit_stp_push((Register)(x19 + 2 * p), (Register)(x20 + 2 * p))); // stp x19+2p, x20+2p, [sp, #-16]!
    }
    for (auto& wr : weight_reg) {
        emit_li((uint64_t)(int64_t)wr.first, wr.second); // weight register
    }
    // One instruction ldr (literal) when the pool is in range, else build it
    auto load_double = [&](double v, Register vd, Register tmp) {
        auto it = literal.find(fp_to_int_pun(v));
        if (it != literal.end()) {
            int64_t words = (it->second - jit_pc) / 4;
            if (words >= -(1 << 18) && words < (1 << 18)) {
                emit(0x5c000000 | (uint32_t)((words & 0x7ffff) << 5) | vd); // ldr dN, literal
                return;
            }
        }
        jit_fli(v, vd, tmp, li_instruction_cache, &li_instruction_cache_len);
        for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
            jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
        }
    };

    // qN = 16-byte constant: one ldr (literal) when in range, else through
    // its absolute address
    auto load_vec = [&](const uint8_t* v, Register vd) {
        uint8_t* at = vliteral[string((const char*)v, 16)];
        int64_t words = (at - jit_pc) / 4;
        if (words >= -(1 << 18) && words < (1 << 18)) {
            emit(0x9c000000 | (uint32_t)((words & 0x7ffff) << 5) | vd); // ldr qN, literal
            return;
        }
        emit_li((uint64_t)(uintptr_t)at, x10);
        emit(jit_ldst_imm(ldr_q_imm, vd, x10, 0)); // ldr qN, [x10]
    };

    // Non-discrete: d4 = 1.0, and the weights used by the most neurons get
    // the free caller saved vector registers, loaded once per call
    map<uint64_t, Register> fweight_reg;
    if (!discrete) {
        jit_pc = jit_write_32(jit_pc, 0x6f03f604); // fmov v4.2d, #1.0
        static const Register fregs[] = {v6, v7, v16, v17, v18, v19, v20, v21, v22, v23, v24, v25, v26, v27, v28};
        map<uint64_t, size_t> uses; // neurons using each weight
        for (NeuronDesc* n : nodes) {
            set<uint64_t> ws;
            for (SynapseDesc& e : n->outgoing) {
                if (e.weight != 0) ws.insert(fp_to_int_pun(e.weight));
            }
            for (uint64_t w : ws) uses[w]++;
        }
        vector<pair<size_t, uint64_t>> order;
        for (auto& u : uses) order.push_back(make_pair(u.second, u.first));
        sort(order.rbegin(), order.rend());
        for (size_t i = 0; i < order.size() && i < sizeof(fregs) / sizeof(fregs[0]); i++) {
            double w;
            memcpy(&w, &order[i].second, 8);
            load_double(w, fregs[i], x10);
            fweight_reg[order[i].second] = fregs[i];
        }
    }
    jit_pc = jit_write_32(jit_pc, 0xaa1f03e5); // mov x5, xzr              | outer_loop counter (ts)
    jit_li(row_stride, x6, li_instruction_cache, &li_instruction_cache_len); // load row stride in bytes
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    jit_li(table_rows - 1, x7, li_instruction_cache, &li_instruction_cache_len); // load (table_rows - 1)
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    if (!discrete) {
        jit_pc = jit_write_32(jit_pc, 0x9e6703ff); // fmov d31, xzr            | d31 = 0.0 (and v31 = 0)
    } else {
        jit_pc = jit_write_32(jit_pc, 0x6f00e41f); // movi v31.2d, #0          | v31 = 0, for clearing rows
    }

    // Load network-wide minimum potential once, nothing else in run touches it
    // x16 = min_potential (discrete)
    // d29 = min_potential (non-discrete)
    // v29 = min_potential in every lane
    if (discrete) {
        // charges are int16, a lower min_potential can never clamp anything
        jit_li((uint64_t)(int64_t)max((int32_t)min_potential, (int32_t)INT16_MIN), x16, li_instruction_cache, &li_instruction_cache_len);
    } else {
        jit_fli(min_potential, v29, x16, li_instruction_cache, &li_instruction_cache_len);
    }
    for (uint8_t i = 0; i < li_instruction_cache_len; i++) {
        jit_pc = jit_write_32(jit_pc, li_instruction_cache[i]);
    }
    if (discrete) {
        jit_pc = jit_write_32(jit_pc, 0x4e020e1d); // dup v29.8h, w16
    } else {
        jit_pc = jit_write_32(jit_pc, 0x4e0807bd); // dup v29.2d, v29.d[0]
    }

    ////////////////
    // Outer Loop //
    ////////////////
    uint8_t* outer_loop_branch_backwards_jump_target = jit_pc;
    jit_pc = jit_write_32(jit_pc, 0xeb0000bf); // cmp x5, x0               | compare ts with duration
    if (run_time_inclusive) {
        jit_pc = jit_write_32(jit_pc, 0x5400004d); // b.le +4
    } else {
        jit_pc = jit_write_32(jit_pc, 0x5400004b); // b.lt +4
    }

    uint8_t* outer_loop_branch_patch_point = jit_pc;
    jit_pc = jit_write_32(jit_pc, 0);

    ////////////////////////
    // Current Row Lookup //
    ////////////////////////
    // There's no separate min potential reset loop, the clamp is folded into
    // each neuron's charge load below. Every synapse has a delay >= 1 so
    // nothing writes to the current row while we walk it.
    //
    // x8 = internal_timestep
    // x11 = start of charge_table row
    jit_pc = jit_write_32(jit_pc, 0xf9400088); // ldr x8, [x4]        | load timestep
    jit_pc = jit_write_32(jit_pc, 0x8b050108); // add x8, x8, x5      | timestep + ts
    jit_pc = jit_write_32(jit_pc, 0x8a070108); // and x8, x8, x7      | (timestep + ts) % table_rows
    jit_pc = jit_write_32(jit_pc, 0xaa0103eb); // mov x11, x1         | x11 = charge_table
    jit_pc = jit_write_32(jit_pc, 0x9b067d0a); // mul x10, x8, x6     | x10 = ((timestep + ts) % table_rows) * row_stride
    jit_pc = jit_write_32(jit_pc, 0x8b0a016b); // add x11, x11, x10   | charge_table + offset
    jit_pc = jit_write_32(jit_pc, 0xaa0b03f1); // mov x17, x11        | x17 = start of current row, stays put

    //////////////////////////////////
    // Begin Individual Neuron Code //
    //////////////////////////////////
    // x9  =
    // x10 =
    // x11 = current neuron's cell in the current row (advances per neuron)
    // x12 = current neuron's cell in the next row, for carryover
    // x13 =
    // x15 =
    // x16 = min_potential
    // x17 = start of current row. The charge table is mirrored so row
    //       (internal_ts + d) is always x17 + d * row_stride, no wraparound
    // Window base registers, one 4096-cell window apart, so every cell
    // below is a plain scaled immediate off one of them
    for (size_t k = 1; k < windows_used; k++) {
        jit_pc = jit_write_32(jit_pc, jit_add_x_imm_lsl12(window_regs[k], window_regs[k - 1], window >> 12)); // add xk, xk-1, #window
    }
    int64_t x11_window = -1; // window x11 points at, -1 = none (reset every timestep, the body is straight line code)
    // Load/store op for the cell at byte offset off from x17. A window past
    // the base registers gets x11, rebuilt only when the window changes.
    auto cell_op = [&](uint32_t op, Register rt, uint64_t off, uint64_t scale = 0) -> uint32_t {
        uint64_t k = off / window, imm = (off % window) / (scale ? scale : data_size_arm);
        if (k < windows_used) {
            return jit_ldst_imm(op, rt, window_regs[k], imm);
        }
        if ((int64_t)k != x11_window) {
            emit_li(k * window, x11);
            jit_pc = jit_write_32(jit_pc, jit_add_x(x11, x11, x17)); // add x11, x11, x17
            x11_window = k;
        }
        return jit_ldst_imm(op, rt, x11, imm);
    };

    // NEON neuron pass, one block (q register) at a time, all branchless:
    //   v1 = charges, clamped to min potential (v29)
    //   v2 = fired lanes (all ones), from comparing against the thresholds
    //   next row += v1 & ~v2 (& leak flags), the carry over
    // The current row is cleared at the end of the timestep. Then every
    // neuron in the block that has synapses or tracks output gets its lane:
    //   discrete:     x13 = 0 / -1 (smov), synapses do dest -= weight * x13
    //   non-discrete: v5 = 1.0 / 0.0 lanes, synapses fmla straight from the
    //                 lane (dest += weight * v5[k]), exact since the product
    //                 is the weight or 0
    uint32_t cmp_op = discrete ? (threshold_inclusive ? neon_cmge_8h : neon_cmgt_8h)
                               : (threshold_inclusive ? neon_fcmge_2d : neon_fcmgt_2d);
    for (size_t b = 0; b < blocks; b++) {
        Block& bi = block_info[b];
        uint64_t off = b * 16;
        uint64_t next = row_stride + off;
        bool any_scalar = false, any_synapses = false;
        for (size_t k = 0; k < lanes && b * lanes + k < neuron_count; k++) {
            NeuronDesc* n = by_index[b * lanes + k];
            for (SynapseDesc& e : n->outgoing) {
                any_synapses |= (e.weight != 0);
            }
            any_scalar |= any_synapses || n->is_output;
        }

        emit(cell_op(ldr_q_imm, v1, off, 16)); //                        ldr q1, [row + off]   | charges
        if (bi.any_clamp) {
            Register minp = v29;
            if (configurable_min_potential) {
                load_vec(bi.minp, v0); //                                ldr q0, [min potentials] | v0 is free until the carry over below
                minp = v0;
            }
            emit(jit_neon3(discrete ? neon_smax_8h : neon_fmax_2d, v1, v1, minp)); // smax/fmax v1, v1, minp | clamp
        }
        load_vec(bi.thr, v2); //                                         ldr q2, [thresholds]
        emit(jit_neon3(cmp_op, v2, v1, v2)); //                          cmge/cmgt v2, v1, v2  | fired lanes
        if (bi.any_carry) {
            emit(jit_neon3(neon_bic, v3, v1, v2)); //                    bic v3, v1, v2        | fired ? 0 : charge
            if (!bi.all_carry) {
                load_vec(bi.carry, v0); //                               ldr q0, [leak flags]
                emit(jit_neon3(neon_and, v3, v3, v0)); //                and v3, v3, v0
            }
            emit(cell_op(ldr_q_imm, v0, next, 16)); //                   ldr q0, [next row + off]
            emit(jit_neon3(discrete ? neon_add_8h : neon_fadd_2d, v0, v0, v3)); // add/fadd v0, v0, v3
            emit(cell_op(str_q_imm, v0, next, 16)); //                   str q0, [next row + off]
        }
        if (!any_scalar) {
            continue;
        }
        if (!discrete && any_synapses) {
            emit(jit_neon3(neon_and, v5, v2, v4)); //                    and v5, v2, v4        | fired ? 1.0 : 0.0
        }

        for (size_t k = 0; k < lanes && b * lanes + k < neuron_count; k++) {
            NeuronDesc* n = by_index[b * lanes + k];
            bool has_synapses = false;
            for (SynapseDesc& e : n->outgoing) {
                has_synapses |= (e.weight != 0);
            }
            if (!has_synapses && !n->is_output) {
                continue;
            }
            if (discrete) {
                emit(jit_smov_x_h(x13, v2, k)); //                       smov x13, v2.h[k]     | fired ? -1 : 0
            } else if (n->is_output) {
                emit(jit_umov_x_d(x13, v2, k)); //                       umov x13, v2.d[k]     | fired ? -1 : 0
            }

            /////////////////////////////
            // Output Tracking Metrics //
            /////////////////////////////
            // fire_count[id] += fired, last_fire[id] = fired ? ts : last_fire[id]
            if (n->is_output) {
                uint64_t id = n->output_id;
                Register fc = x2, lf = x3;
                uint64_t fci = id, lfi = id;
                if (id > 4095) {
                    emit_li(id * 8, x10);
                    emit(jit_add_x(x10, x10, x2)); //                     add x10, x10, x2
                    emit_li(id * 2, x11);
                    emit(jit_add_x(x11, x11, x3)); //                     add x11, x11, x3
                    fc = x10, lf = x11, fci = 0, lfi = 0;
                    x11_window = -1;
                }
                emit(jit_ldst_imm(ldr_x_imm, x14, fc, fci)); //          ldr x14, [fire_count + id*8]
                emit(jit_sub_x(x14, x14, x13)); //                       sub x14, x14, x13     | += fired
                emit(jit_ldst_imm(str_x_imm, x14, fc, fci)); //          str x14, [fire_count + id*8]
                emit(jit_ldst_imm(ldrsh_imm, x14, lf, lfi)); //          ldrsh w14, [last_fire + id*2]
                emit(0xea0d01bf); //                                     tst x13, x13
                emit(jit_csel_w(x14, x5, x14, 0x1)); //                  csel w14, w5, w14, ne | fired ? ts : last fire
                emit(jit_ldst_imm(strh_imm, x14, lf, lfi)); //           strh w14, [last_fire + id*2]
            }

            ///////////////////////////
            // Neuron Outgoing Edges //
            ///////////////////////////
            // Equal weights are grouped (one weight load for those not kept
            // in a register), then destinations go in address order
            size_t stride = row_stride;
            std::sort(n->outgoing.begin(), n->outgoing.end(), [&](const SynapseDesc& a, const SynapseDesc& c) {
                if (a.weight != c.weight) {
                    return a.weight < c.weight;
                }
                return (size_t)a.delay * stride + a.to < (size_t)c.delay * stride + c.to;
            });
            double last_weight = 0.0;
            bool has_last_weight = false;
            for (SynapseDesc& e : n->outgoing) {
                if (e.weight == 0) continue; // no effect, don't emit code for it
                double weight = e.weight;
                uint64_t dest = (uint64_t)e.delay * row_stride + (uint64_t)e.to * data_size_arm;
                bool new_weight = !has_last_weight || weight != last_weight;
                if (discrete) {
                    int16_t w = (int16_t)weight;
                    uint32_t op;
                    if (w == 1) {
                        op = jit_sub_w(x12, x12, x13); //                    sub w12, w12, w13
                    } else if (w == -1) {
                        op = jit_add_w(x12, x12, x13); //                    add w12, w12, w13
                    } else if (weight_reg.count(w)) {
                        op = jit_msub_w(x12, weight_reg[w], x13, x12); //    msub w12, wR, w13, w12
                    } else {
                        if (new_weight) {
                            emit_li((uint64_t)(int64_t)w, x14); //           w14 = weight
                        }
                        op = jit_msub_w(x12, x14, x13, x12); //              msub w12, w14, w13, w12
                    }
                    emit(cell_op(ldrsh_imm, x12, dest)); //                  ldrsh w12, [dest]
                    emit(op);
                    emit(cell_op(strh_imm, x12, dest)); //                   strh w12, [dest]
                } else {
                    Register wr = v1;
                    auto it = fweight_reg.find(fp_to_int_pun(weight));
                    if (it != fweight_reg.end()) {
                        wr = it->second;
                    } else if (new_weight) {
                        load_double(weight, v1, x14); //                     d1 = weight
                    }
                    emit(cell_op(ldr_d_imm, v3, dest)); //                   ldr d3, [dest]
                    emit(jit_fmla_d_elem(v3, wr, v5, k)); //                 fmla d3, dW, v5.d[k]
                    emit(cell_op(str_d_imm, v3, dest)); //                   str d3, [dest]
                }
                last_weight = weight;
                has_last_weight = true;
            }
        }
    }

    // Clear the current row 16 bytes at a time. Nothing reads it after its
    // neuron's load (every synapse has a delay >= 1), and doing it here
    // instead of a narrow store per neuron keeps the neuron pass free of
    // stores right next to the following loads.
    for (uint64_t off = 0; off < (uint64_t)neuron_count * data_size_arm; off += 16) {
        emit(cell_op(str_q_imm, v31, off, 16)); // str q31, [row + off]
    }

    ////////////////////////////////
    // End Individual Neuron Code //
    ////////////////////////////////
    jit_pc = jit_write_32(jit_pc, 0x910004a5); // add x5, x5, 1
    jit_pc = jit_write_32(jit_pc, jit_b(-(jit_pc - outer_loop_branch_backwards_jump_target)));
    jit_write_32(outer_loop_branch_patch_point, jit_b(jit_pc - outer_loop_branch_patch_point));

    ////////////////////
    // Outer Loop End //
    ////////////////////
    jit_pc = jit_write_32(jit_pc, 0xf9400089); // ldr x9, [x4]      | Load timestep
    jit_pc = jit_write_32(jit_pc, 0x8b000129); // add x9, x9, x0    | Add duration
    if (run_time_inclusive) {
        jit_pc = jit_write_32(jit_pc, 0x91000529); // add x9, x9, 1 | Add duration
    }
    jit_pc = jit_write_32(jit_pc, 0xf9000089); // str x9, [x4]      | Store timestep


    // No min potential clamp here. Clamping the next row would also clamp the
    // synapse events already waiting in it (and anything apply_spike adds
    // before the next run), unlike risp which only clamps integrated charge.
    // The next timestep's per-neuron clamp takes care of it instead.

    for (size_t p = saved_pairs; p-- > 0;) {
        jit_pc = jit_write_32(jit_pc, jit_ldp_pop((Register)(x19 + 2 * p), (Register)(x20 + 2 * p))); // ldp x19+2p, x20+2p, [sp], #16
    }
    jit_pc = jit_write_32(jit_pc, 0xd65f03c0); // ret

    // FILE* fp = fopen("out.bin", "w");
    // for (uint8_t* i = (uint8_t*)(void*)vtable.compiled_apply_spike; i < jit_pc; i++) {
    //     fwrite(i, 1, 1, fp);
    // }
    // fclose(fp);

    // clang-format on
#endif

#ifdef X86
    // clang-format off

    vtable.compiled_apply_spike =
        (void (*)(void *, size_t, size_t, size_t, double))jit_pc;

    jit_pc = jit_writei(
        jit_pc, {{0x48, 0x01, 0xce}, 3}); //                            add rsi, rcx                      | timestep + time
    jit_pc = jit_writei(jit_pc, jit_andi(rsi, table_rows-1)); //                                          | mod by table height
    jit_pc = jit_writei(jit_pc, jit_muli(rsi, rsi, row_stride)); //                                       | row offset in bytes
    jit_pc = jit_writei(jit_pc, {{0x48,0x01,0xfe},3}); //               add rsi, rdi                      | rsi = start of row
    if (discrete) {
        jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x2c,0xc0},4}); //      cvttsd2si eax, xmm0               | convert spike value to int
        jit_pc = jit_writei(jit_pc, {{0x66,0x01,0x04,0x56},4}); //      add WORD PTR [rsi+rdx*2],ax       | add spike to charge at id*2
    } else {
        jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x58,0x04,0xd6},5}); // addsd xmm0, QWORD PTR [rsi+rdx*8] | add charge from offset + id*8
        jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x11,0x04,0xd6},5}); // movsd QWORD PTR [rsi+rdx*8], xmm0 | store new charge back
    }
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //                     ret

    vtable.compiled_output_count =
        (size_t (*)(void*, size_t))jit_pc;
    jit_pc = jit_writei(jit_pc, {{0x48,0x8b,0x04,0xf7},4}); // mov rax, QWORD PTR [rdi+rsi*8]
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //                ret

    vtable.compiled_output_last_fire =
        (ssize_t (*)(void*, size_t))jit_pc;
    jit_pc = jit_writei(jit_pc, {{0x48,0x0f,0xbf,0x04,0x77},5}); // movsx rax, WORD PTR [rdi+rsi*2]
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //                     ret

    vtable.compiled_neuron_charge =
        (double (*)(void*, size_t, size_t))jit_pc;
    jit_pc = jit_writei(jit_pc, jit_andi(rsi, table_rows-1)); //                                          | timestep % table_rows
    jit_pc = jit_writei(jit_pc, jit_muli(rsi, rsi, row_stride)); //                                       | row offset in bytes
    jit_pc = jit_writei(jit_pc, {{0x48,0x01,0xfe},3}); //               add rsi, rdi                      | rsi = start of row
    if (discrete) {
        jit_pc = jit_writei(jit_pc, {{0x0f,0xbf,0x04,0x56},4}); //      movsx eax, WORD PTR [rsi+rdx*2]   | load
        jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x2a,0xc0},4}); //      cvtsi2sd xmm0, eax                | convert int16_t to double
    } else {
        jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x10,0x04,0xd6},5}); // movsd xmm0, QWORD PTR [rsi+rdx*8] | move charge to ret register
    }
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //                         ret

    vtable.compiled_clear_output_tracking =
        (void (*)(void*, void*))jit_pc;
    jit_pc = jit_writei(jit_pc, jit_li(rdx, num_outputs));
    jit_pc = jit_writei(jit_pc, {{0x48,0x85,0xd2},3}); //                          test rdx, rdx
    jit_pc = jit_writei(jit_pc, {{0x74,0x18},2}); //                               je bottom
    jit_pc = jit_writei(jit_pc, {{0x31,0xc0},2}); //                               xor eax, eax
    jit_pc = jit_writei(jit_pc, {{0x48,0xc7,0x04,0xc7,0x00,0x00,0x00,0x00},8}); // mov QWORD PTR [rdi+rax*8], 0x0
    jit_pc = jit_writei(jit_pc, {{0x66,0xc7,0x04,0x46,0xff,0xff},6}); //           mov WORD PTR [rsi+rax*2], 0xFFFF
    jit_pc = jit_writei(jit_pc, {{0x48,0xff,0xc0},3}); //                          inc rax
    jit_pc = jit_writei(jit_pc, {{0x48,0x39,0xc2},3}); //                          cmp rdx, rax
    jit_pc = jit_writei(jit_pc, {{0x75, 0xea},2}); //                              jne top
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //                                    ret

    vtable.compiled_clear_activity =
        (void (*)(void*))jit_pc;
    jit_pc = jit_writei(jit_pc, jit_li(rsi, table_bytes / data_size)); //             | cells in one copy of the table (incl. padding)
    jit_pc = jit_writei(jit_pc, {{0x31,0xc0}, 2}); //                                  xor eax, eax
    jit_pc = jit_writei(jit_pc, {{0x48,0x39,0xc6}, 3}); //                             cmp rsi, rax
    if (discrete) {
        jit_pc = jit_writei(jit_pc, {{0x74, 0x0b},2}); //                              je end
        jit_pc = jit_writei(jit_pc, {{0x66,0xc7,0x04,0x47,0x00,0x00},6}); //           mov WORD PTR [rdi+rax*2],0x0
        jit_pc = jit_writei(jit_pc, {{0x48,0xff,0xc0},3}); //                          inc rax
        jit_pc = jit_writei(jit_pc, {{0xeb,0xf0},2}); //                               jmp top
    } else {
        jit_pc = jit_writei(jit_pc, {{0x74,0x0d},2}); //                               je end
        jit_pc = jit_writei(jit_pc, {{0x48,0xc7,0x04,0xc7,0x00,0x00,0x00,0x00},8}); // mov QWORD PTR [rdi+rax*8], 0x0
        jit_pc = jit_writei(jit_pc, {{0x48,0xff,0xc0},3}); //                          inc rax
        jit_pc = jit_writei(jit_pc, {{0xeb,0xee},2}); //                               jmp top
    }
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //                                        ret

    // Run
    // rdi = duration
    // rsi = *charge_table
    // rdx = *fire_count
    // rcx = *last_fire
    // r8  = *timestep
    vtable.compiled_run =
         (void (*)(size_t, void*, void*, void*, size_t*))jit_pc;

    //////////////
    // Prologue //
    //////////////
    jit_pc = jit_writei(jit_pc, {{0x53}, 1}); //       push rbx
    jit_pc = jit_writei(jit_pc, {{0x41, 0x54}, 2}); // push r12
    jit_pc = jit_writei(jit_pc, {{0x41, 0x55}, 2}); // push r13
    jit_pc = jit_writei(jit_pc, {{0x41, 0x56}, 2}); // push r14
    jit_pc = jit_writei(jit_pc, {{0x41, 0x57}, 2}); // push r15

    ///////////
    // Start //
    ///////////
    // rax  = scratch (charge (discrete) / weight)
    // rbx  = 0 for the whole run (cmov source & for zeroing out cells)
    // r9   = outer loop (ts)
    // r10  = internal_ts
    // r11  = start of current charge_table row. The table is mapped twice
    //        back to back so row (internal_ts + d) is always at
    //        r11 + d * row_stride, no wraparound. Carry over (d = 1) and every
    //        synapse address their cell with one inlined displacement off r11.
    // r12  = scratch (last fire)
    // r13  = neuron fired (0/1 for output tracking, then 0/-1 mask for synapses)
    //        (AVX2: always the 0/-1 mask)
    // r14  = fired bits of the current vector of neurons (AVX2)
    // r15  = min_potential (discrete)
    // xmm0 = min_potential (non-discrete)
    // xmm1 = neuron charge (non-discrete)
    // xmm3 = fired ? weight : 0 (non-discrete)
    // xmm4 = destination charge (non-discrete)
    // xmm5 = fired mask (non-discrete)
    // AVX2 neuron pass:
    // ymm0 = min_potential in every lane (non-discrete)
    // ymm1 = charges, ymm2 = fired (or not fired) mask, ymm3 = carry over
    // ymm6 = min_potential in every lane (discrete), ymm7 = 0
    jit_pc = jit_writei(jit_pc, {{0x31,0xdb}, 2}); //      xor ebx, ebx
    jit_pc = jit_writei(jit_pc, {{0x45,0x31,0xc9}, 3}); // xor r9d, r9d

    // Load network-wide min potential into a register, nothing else touches it
    if (discrete) {
        jit_pc = jit_writei(jit_pc, jit_li32(r15, (int32_t)min_potential));
    } else {
        jit_pc = jit_writei(jit_pc, jit_li(rax, fp_to_int_pun(min_potential)));
        jit_pc = jit_writei(jit_pc, jit_fcvt(xmm0, rax)); // movq xmm0, rax
    }
    if (use_avx2) {
        jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0xef, xmm7, xmm7, xmm7)); //            vpxor ymm7, ymm7, ymm7
        if (discrete) {
            // Charges are int16, a lower min_potential can never clamp anything
            int32_t mp = max((int32_t)min_potential, (int32_t)INT16_MIN);
            jit_pc = jit_writei(jit_pc, jit_li32(rax, (uint32_t)mp));
            jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 0, 0x6e, xmm6, xmm0, rax)); //         vmovd xmm6, eax
            jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f38, vex_66, 0, 1, 0x79, xmm6, xmm0, xmm6)); //      vpbroadcastw ymm6, xmm6
        } else {
            jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f38, vex_66, 0, 1, 0x19, xmm0, xmm0, xmm0)); //      vbroadcastsd ymm0, xmm0
        }
    }

    ////////////////
    // Outer Loop //
    ////////////////
    uint8_t* outer_loop_branch_backwards_jump_target = jit_pc;
    jit_pc = jit_writei(jit_pc, {{0x49,0x39,0xf9}, 3}); // cmp r9, rdi
    uint8_t* outer_loop_branch_patch_point = jit_pc;
    if (run_time_inclusive) {
        jit_pc = jit_writei(jit_pc, {{0x0f,0x87,0x00,0x00,0x00,0x00}, 6}); // ja end  | patched below
    } else {
        jit_pc = jit_writei(jit_pc, {{0x0f,0x83,0x00,0x00,0x00,0x00}, 6}); // jae end | patched below
    }

    jit_pc = jit_writei(jit_pc, {{0x4d,0x8b,0x10}, 3}); // mov r10, QWORD PTR [r8] | load timestep
    jit_pc = jit_writei(jit_pc, {{0x4d,0x01,0xca}, 3}); // add r10, r9             | timestep + ts
    jit_pc = jit_writei(jit_pc, jit_andi(r10, table_rows-1)); //                   | internal_ts = (timestep + ts) % table_rows
    jit_pc = jit_writei(jit_pc, jit_muli(r11, r10, row_stride)); //                | row offset in bytes
    jit_pc = jit_writei(jit_pc, {{0x49,0x01,0xf3}, 3}); // add r11, rsi            | r11 = start of current row

    //////////////////////////////////
    // Begin Individual Neuron Code //
    //////////////////////////////////
    // Unlike riscv/arm there's no separate min potential reset loop, the clamp
    // is folded into each neuron's charge load below. Every synapse has a
    // delay >= 1, so nothing can write to the current row while we walk it,
    // and the clamped value is only ever used for the threshold check and
    // carry over (the cell is zeroed right after).
    // Constant pool for the non-discrete thresholds/weights, read RIP-relative.
    // It grows down from the end of the code buffer while code grows up.
    uint8_t *pool_low = jitcode + jitsize;
    map<uint64_t, uint8_t *> pool;
    auto pool_const = [&](double v) -> uint8_t * {
        uint64_t bits = fp_to_int_pun(v);
        auto it = pool.find(bits);
        if (it != pool.end()) {
            return it->second;
        }
        pool_low -= 8;
        memcpy(pool_low, &bits, 8);
        pool[bits] = pool_low;
        return pool_low;
    };

    // Charges start at 0 >= min_potential and only move through synapses and
    // input spikes, so a neuron that isn't an input and has no negative
    // incoming weights can never drop below min_potential: skip its clamp
    vector<bool> may_go_below_min(neuron_count, false);
    for (NeuronDesc* n : nodes) {
        if (n->is_input) {
            may_go_below_min[n->index] = true;
        }
        for (SynapseDesc& e_ref : n->outgoing) { SynapseDesc* e = &e_ref;
            if (e->weight < 0) {
                may_go_below_min[e->to] = true;
            }
        }
    }

    // 32-byte (32-byte aligned) constant pool entries for the AVX2 pass
    map<string, uint8_t *> vpool;
    auto pool_vec = [&](const void *data) -> uint8_t * {
        string key((const char *)data, 32);
        auto it = vpool.find(key);
        if (it != vpool.end()) {
            return it->second;
        }
        pool_low = (uint8_t *)((uintptr_t)(pool_low - 32) & ~(uintptr_t)31);
        memcpy(pool_low, data, 32);
        vpool[key] = pool_low;
        return pool_low;
    };

    if (use_avx2) {
        // AVX2: neurons are handled a vector at a time (16 int16 or 4 double
        // cells, in index order). Load, clamp, threshold compare, carry over
        // into the next row and clearing the cell are all done for the whole
        // vector, branchless, with the per-neuron thresholds and leak flags
        // coming from the constant pool. The fired lanes then go to r14 as a
        // bitmask, and each neuron that has outputs tracking or synapses turns
        // its bit into the 0/-1 mask r13 (bt + sbb) for the scalar synapse
        // adds, still unconditional.
        //
        // Lanes past neuron_count are row padding: they stay 0 and get a
        // threshold that never fires.
        //
        // Carry over now lands for a whole vector before that vector's
        // synapses rather than interleaved neuron by neuron. The discrete
        // int16 adds are exact in any order.
        vector<NeuronDesc *> by_index(neuron_count, NULL);
        for (NeuronDesc *n : nodes) {
            by_index[n->index] = n;
        }
        size_t lanes = 32 / data_size;
        size_t blocks = (neuron_count + lanes - 1) / lanes;
        uint8_t mov_pp = discrete ? vex_f3 : vex_66;   // vmovdqu / vmovupd
        uint8_t load_op = discrete ? 0x6f : 0x10;
        uint8_t store_op = discrete ? 0x7f : 0x11;
        bool inverted = discrete && threshold_inclusive; // ymm2 = not fired

        for (size_t b = 0; b < blocks; b++) {
            int32_t off = b * 32;
            bool any_clamp = false, any_carry = false, all_carry = true, any_scalar = false;
            int16_t thr16[16], min16[16];
            double thr64[4], min64[4];
            uint16_t carry16[16];
            uint64_t carry64[4];
            for (size_t k = 0; k < lanes; k++) {
                size_t idx = b * lanes + k;
                NeuronDesc *n = idx < neuron_count ? by_index[idx] : NULL;
                bool carry = false;
                if (n != NULL) {
                    carry = (leak == 'n') || (leak == 'c' && n->leak == 0);
                    any_carry |= carry;
                    all_carry &= carry;
                    any_clamp |= may_go_below_min[idx];
                    bool has_synapses = false;
                    for (SynapseDesc &e : n->outgoing) {
                        has_synapses |= (e.weight != 0);
                    }
                    any_scalar |= has_synapses || n->is_output;
                }
                if (discrete) {
                    thr16[k] = n != NULL ? (int16_t)n->threshold : INT16_MAX;
                    min16[k] = n != NULL ? (int16_t)max((int32_t)n->min_potential, (int32_t)INT16_MIN) : 0;
                    carry16[k] = carry ? 0xFFFF : 0;
                } else {
                    thr64[k] = n != NULL ? n->threshold : INFINITY;
                    min64[k] = n != NULL ? n->min_potential : 0.0;
                    carry64[k] = carry ? ~(uint64_t)0 : 0;
                }
            }
            uint8_t *thr = pool_vec(discrete ? (void *)thr16 : (void *)thr64);

            // Load charges, clamp to min potential, compare to thresholds
            jit_pc = jit_writei(jit_pc, jit_vex_mem(vex_0f, mov_pp, 0, 1, load_op, xmm1, xmm0, r11, off)); //          vmovdq/upd ymm1, [r11+off]
            if (any_clamp) {
                if (configurable_min_potential) {
                    uint8_t *mp = pool_vec(discrete ? (void *)min16 : (void *)min64);
                    jit_pc = jit_writei(jit_pc, jit_vex_rip(vex_0f, vex_66, 0, 1, discrete ? 0xee : 0x5f, xmm1, xmm1, jit_pc, mp)); // vpmaxsw/vmaxpd ymm1, ymm1, [min]
                } else if (discrete) {
                    jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0xee, xmm1, xmm1, xmm6)); //          vpmaxsw ymm1, ymm1, ymm6
                } else {
                    jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0x5f, xmm1, xmm1, xmm0)); //          vmaxpd ymm1, ymm1, ymm0
                }
            }
            if (discrete && !threshold_inclusive) {
                jit_pc = jit_writei(jit_pc, jit_vex_rip(vex_0f, vex_66, 0, 1, 0x65, xmm2, xmm1, jit_pc, thr)); //      vpcmpgtw ymm2, ymm1, [thr]   | fired = charge > thr
            } else if (discrete) {
                jit_pc = jit_writei(jit_pc, jit_vex_rip(vex_0f, vex_f3, 0, 1, 0x6f, xmm2, xmm0, jit_pc, thr)); //      vmovdqu ymm2, [thr]
                jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0x65, xmm2, xmm2, xmm1)); //              vpcmpgtw ymm2, ymm2, ymm1    | not fired = thr > charge
            } else {
                jit_pc = jit_writei(jit_pc, jit_vex_rip(vex_0f, vex_66, 0, 1, 0xc2, xmm2, xmm1, jit_pc, thr,
                                                        threshold_inclusive ? 0x1d : 0x1e)); //                       vcmppd ymm2, ymm1, [thr], ge/gt_oq | fired
            }

            // Zero out the current cells
            jit_pc = jit_writei(jit_pc, jit_vex_mem(vex_0f, mov_pp, 0, 1, store_op, xmm7, xmm0, r11, off)); //         vmovdq/upd [r11+off], ymm7

            // Carry over: next row += fired ? 0 : charge (for neurons that don't leak)
            if (any_carry) {
                if (inverted) {
                    jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0xdb, xmm3, xmm2, xmm1)); //          vpand ymm3, ymm2, ymm1
                } else if (discrete) {
                    jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0xdf, xmm3, xmm2, xmm1)); //          vpandn ymm3, ymm2, ymm1
                } else {
                    jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0x55, xmm3, xmm2, xmm1)); //          vandnpd ymm3, ymm2, ymm1
                }
                if (!all_carry) {
                    uint8_t *cm = pool_vec(discrete ? (void *)carry16 : (void *)carry64);
                    jit_pc = jit_writei(jit_pc, jit_vex_rip(vex_0f, vex_66, 0, 1, discrete ? 0xdb : 0x54, xmm3, xmm3, jit_pc, cm)); // vpand/vandpd ymm3, ymm3, [carry]
                }
                jit_pc = jit_writei(jit_pc, jit_vex_mem(vex_0f, vex_66, 0, 1, discrete ? 0xfd : 0x58, xmm3, xmm3, r11, row_stride + off)); // vpaddw/vaddpd ymm3, ymm3, [r11+stride+off]
                jit_pc = jit_writei(jit_pc, jit_vex_mem(vex_0f, mov_pp, 0, 1, store_op, xmm3, xmm0, r11, row_stride + off)); //   vmovdq/upd [r11+stride+off], ymm3
            }

            if (!any_scalar) {
                continue;
            }

            // Fired bits: one per lane (vmovmskpd) or two per int16 lane (vpmovmskb)
            if (discrete) {
                jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0xd7, r14, xmm0, xmm2)); //               vpmovmskb r14d, ymm2
                if (inverted) {
                    jit_pc = jit_writei(jit_pc, {{0x41, 0xf7, 0xd6}, 3}); //                                          not r14d
                }
            } else {
                jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 1, 0x50, r14, xmm0, xmm2)); //               vmovmskpd r14d, ymm2
            }

            for (size_t k = 0; k < lanes; k++) {
                size_t idx = b * lanes + k;
                NeuronDesc *n = idx < neuron_count ? by_index[idx] : NULL;
                if (n == NULL) {
                    continue;
                }
                bool has_synapses = false;
                for (SynapseDesc &e : n->outgoing) {
                    has_synapses |= (e.weight != 0);
                }
                if (!has_synapses && !n->is_output) {
                    continue;
                }

                uint8_t bit = discrete ? 2 * k : k;
                jit_pc = jit_writei(jit_pc, {{0x41, 0x0f, 0xba, 0xe6, bit}, 5}); //   bt r14d, bit   | CF = fired
                jit_pc = jit_writei(jit_pc, {{0x4d, 0x19, 0xed}, 3}); //              sbb r13, r13   | r13 = fired ? -1 : 0 (CF unchanged)

                if (n->is_output) {
                    int32_t output_id = n->output_id;
                    jit_pc = jit_writei(jit_pc, jit_movsx16(r12, rcx, output_id * 2)); //   movsx r12d, [rcx+id*2]  | load last fire
                    jit_pc = jit_writei(jit_pc, {{0x45, 0x0f, 0x42, 0xe1}, 4}); //          cmovc r12d, r9d         | fired ? ts : last_fire
                    jit_pc = jit_writei(jit_pc, jit_store16(rcx, output_id * 2, r12)); //   mov [rcx+id*2], r12w    | store last fire
                    jit_pc = jit_writei(jit_pc, jit_mem64_op(0x29, rdx, output_id * 8, r13)); // sub [rdx+id*8], r13 | fire_count += fired
                }
                if (!has_synapses) {
                    continue;
                }

                if (!discrete) {
                    jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 1, 0, 0x6e, xmm5, xmm0, r13)); // vmovq xmm5, r13 | mask in an xmm register
                }

                // Same order as the scalar code: equal weights grouped, then
                // destinations in address order
                size_t stride = row_stride;
                std::sort(n->outgoing.begin(), n->outgoing.end(), [&](const SynapseDesc &a, const SynapseDesc &c) {
                    if (a.weight != c.weight) {
                        return a.weight < c.weight;
                    }
                    return (size_t)a.delay * stride + a.to < (size_t)c.delay * stride + c.to;
                });
                bool has_last_weight = false;
                double last_weight = 0.0;
                for (SynapseDesc &e : n->outgoing) {
                    if (e.weight == 0) continue;
                    int32_t dest_offset = (int32_t)(e.delay * row_stride + e.to * data_size);
                    double weight = e.weight;
                    bool new_weight = !has_last_weight || weight != last_weight;
                    if (discrete) {
                        if (new_weight) {
                            jit_pc = jit_writei(jit_pc, jit_imul32i(rax, r13, (uint32_t)(-(int32_t)(int16_t)weight))); // imul eax, r13d, -weight | fired ? weight : 0
                        }
                        jit_pc = jit_writei(jit_pc, jit_add16_mem(r11, dest_offset, rax)); //                              add [r11+delay*stride+dest*2], ax
                    } else {
                        if (new_weight) {
                            jit_pc = jit_writei(jit_pc, jit_vex_rip(vex_0f, vex_f2, 0, 0, 0x10, xmm3, xmm0, jit_pc, pool_const(weight))); // vmovsd xmm3, [w]
                            jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_66, 0, 0, 0x54, xmm3, xmm3, xmm5)); //                       vandpd xmm3, xmm3, xmm5 | fired ? w : 0.0
                        }
                        jit_pc = jit_writei(jit_pc, jit_vex_mem(vex_0f, vex_f2, 0, 0, 0x10, xmm4, xmm0, r11, dest_offset)); // vmovsd xmm4, [dest]
                        jit_pc = jit_writei(jit_pc, jit_vex_rr(vex_0f, vex_f2, 0, 0, 0x58, xmm4, xmm4, xmm3)); //              vaddsd xmm4, xmm4, xmm3
                        jit_pc = jit_writei(jit_pc, jit_vex_mem(vex_0f, vex_f2, 0, 0, 0x11, xmm4, xmm0, r11, dest_offset)); // vmovsd [dest], xmm4
                    }
                    last_weight = weight;
                    has_last_weight = true;
                }
            }
        }
    } else
    for (NeuronDesc* n : nodes) {
        // Carry over the charge of a neuron that didn't fire unless it leaks
        bool carry_over = (leak == 'n') || (leak == 'c' && n->leak == 0);

        int32_t charge_offset = n->index * data_size;
        bool clamp = may_go_below_min[n->index];

        bool has_synapses = false;
        for (SynapseDesc& e_ref : n->outgoing) { SynapseDesc* e = &e_ref;
            has_synapses |= (e->weight != 0);
        }

        // Nothing can observe whether this neuron fires (no synapses, not an
        // output) and it doesn't keep its charge, so just clear its cell
        if (!has_synapses && !n->is_output && !carry_over) {
            if (discrete) {
                jit_pc = jit_writei(jit_pc, jit_store16(r11, charge_offset, rbx)); // mov [r11+off], bx
            } else {
                jit_pc = jit_writei(jit_pc, jit_store64(r11, charge_offset, rbx)); // mov [r11+off], rbx
            }
            continue;
        }

        // Load Charge, Clamp to min potential, Compare to threshold
        if (discrete) {
            jit_pc = jit_writei(jit_pc, jit_movsx16(rax, r11, charge_offset)); // movsx eax, WORD PTR [r11+off] | load charge
            if (clamp) {
                if (configurable_min_potential) {
                    jit_pc = jit_writei(jit_pc, jit_li32(r15, (int32_t)n->min_potential)); // mov r15d, min_potential | this neuron's min potential
                }
                jit_pc = jit_writei(jit_pc, {{0x44,0x39,0xf8}, 3}); //       cmp eax, r15d                      | charge < min_potential
                jit_pc = jit_writei(jit_pc, {{0x41,0x0f,0x4c,0xc7}, 4}); //  cmovl eax, r15d                    | charge = max(charge, min_potential)
            }
            jit_pc = jit_writei(jit_pc, {{0x45,0x31,0xed}, 3}); //       xor r13d, r13d                         | clear fired (before the cmp, xor sets flags)
            jit_pc = jit_writei(jit_pc, jit_cmpi32(rax, (int32_t)(int16_t)n->threshold)); //            | compare charge & threshold
            if (threshold_inclusive) {
                jit_pc = jit_writei(jit_pc, {{0x41,0x0f,0x9d,0xc5}, 4}); // setge r13b                         | fired = charge >= threshold
            } else {
                jit_pc = jit_writei(jit_pc, {{0x41,0x0f,0x9f,0xc5}, 4}); // setg r13b                          | fired = charge > threshold
            }
        } else {
            double threshold = n->threshold;

            jit_pc = jit_writei(jit_pc, jit_movsd_load(xmm1, r11, charge_offset)); // movsd xmm1, [r11+off]     | load charge
            if (clamp) {
                if (configurable_min_potential) {
                    jit_pc = jit_writei(jit_pc, jit_sd_rip(0xf2, 0x5f, xmm1, jit_pc, pool_const(n->min_potential))); // maxsd xmm1, [rip+min] | charge = max(charge, min_potential)
                } else {
                    jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x5f,0xc8}, 4}); //  maxsd xmm1, xmm0                   | charge = max(charge, min_potential)
                }
            }

            jit_pc = jit_writei(jit_pc, {{0x45,0x31,0xed}, 3}); //       xor r13d, r13d                         | clear fired (before the cmp, xor sets flags)
            jit_pc = jit_writei(jit_pc, jit_sd_rip(0x66, 0x2e, xmm1, jit_pc, pool_const(threshold))); // ucomisd xmm1, [rip+thr] | compare charge & threshold
            if (threshold_inclusive) {
                jit_pc = jit_writei(jit_pc, {{0x41,0x0f,0x93,0xc5}, 4}); // setae r13b                         | fired = charge >= threshold
            } else {
                jit_pc = jit_writei(jit_pc, {{0x41,0x0f,0x97,0xc5}, 4}); // seta r13b                          | fired = charge > threshold
            }
        }

        // The flags from the threshold compare are live until the first
        // instruction that clobbers them (the adds below), so every cmov
        // goes before that point.

        ////////////////
        // Last Fire  //
        ////////////////
        int32_t output_id = n->is_output ? n->output_id : 0;
        if (n->is_output) {
            // last_fire[output_id] = fired ? ts : last_fire[output_id]
            jit_pc = jit_writei(jit_pc, jit_movsx16(r12, rcx, output_id * 2)); // movsx r12d, [rcx+id*2]       | load last fire
            if (discrete) {
                if (threshold_inclusive) {
                    jit_pc = jit_writei(jit_pc, {{0x45,0x0f,0x4d,0xe1}, 4}); // cmovge r12d, r9d               | fired ? ts : last_fire
                } else {
                    jit_pc = jit_writei(jit_pc, {{0x45,0x0f,0x4f,0xe1}, 4}); // cmovg r12d, r9d                | fired ? ts : last_fire
                }
            } else {
                if (threshold_inclusive) {
                    jit_pc = jit_writei(jit_pc, {{0x45,0x0f,0x43,0xe1}, 4}); // cmovae r12d, r9d               | fired ? ts : last_fire
                } else {
                    jit_pc = jit_writei(jit_pc, {{0x45,0x0f,0x47,0xe1}, 4}); // cmova r12d, r9d                | fired ? ts : last_fire
                }
            }
            jit_pc = jit_writei(jit_pc, jit_store16(rcx, output_id * 2, r12)); // mov [rcx+id*2], r12w        | store last fire
        }

        ////////////////
        // Carry Over //
        ////////////////
        if (carry_over) {
            if (discrete) {
                if (threshold_inclusive) {
                    jit_pc = jit_writei(jit_pc, {{0x0f,0x4d,0xc3}, 3}); // cmovge eax, ebx                    | fired ? 0 : charge
                } else {
                    jit_pc = jit_writei(jit_pc, {{0x0f,0x4f,0xc3}, 3}); // cmovg eax, ebx                     | fired ? 0 : charge
                }
                jit_pc = jit_writei(jit_pc, jit_add16_mem(r11, row_stride + charge_offset, rax)); // add [r11+stride+off], ax | next_row += (fired) ? 0 : charge
            } else {
                jit_pc = jit_writei(jit_pc, {{0x66,0x48,0x0f,0x7e,0xc8}, 5}); // movq rax, xmm1               | charge bits into gpr for the cmov
                if (threshold_inclusive) {
                    jit_pc = jit_writei(jit_pc, {{0x48,0x0f,0x43,0xc3}, 4}); // cmovae rax, rbx               | fired ? 0.0 : charge
                } else {
                    jit_pc = jit_writei(jit_pc, {{0x48,0x0f,0x47,0xc3}, 4}); // cmova rax, rbx                | fired ? 0.0 : charge
                }
                jit_pc = jit_writei(jit_pc, jit_fcvt(xmm1, rax)); //                                            | movq xmm1, rax
                jit_pc = jit_writei(jit_pc, jit_addsd_mem(xmm1, r11, row_stride + charge_offset)); // addsd xmm1, [r11+stride+off]  | add next row charge
                jit_pc = jit_writei(jit_pc, jit_movsd_store(r11, row_stride + charge_offset, xmm1)); // movsd [r11+stride+off], xmm1 | store next row charge
            }
        }

        // Zero out current cell
        if (discrete) {
            jit_pc = jit_writei(jit_pc, jit_store16(r11, charge_offset, rbx)); // mov [r11+off], bx
        } else {
            jit_pc = jit_writei(jit_pc, jit_store64(r11, charge_offset, rbx)); // mov [r11+off], rbx
        }

        /////////////////
        // Fire Count  //
        /////////////////
        if (n->is_output) {
            jit_pc = jit_writei(jit_pc, jit_add64_mem(rdx, output_id * 8, r13)); // add [rdx+id*8], r13      | fire_count += fired
        }

        ///////////////////////////
        // Neuron Outgoing Edges //
        ///////////////////////////
        if (!has_synapses) {
            continue;
        }

        if (!discrete) {
            jit_pc = jit_writei(jit_pc, {{0x49,0xf7,0xdd}, 3}); //           neg r13       | fired (0/1) -> mask (0/-1) for the weight bits
            jit_pc = jit_writei(jit_pc, {{0x66,0x49,0x0f,0x6e,0xed}, 5}); // movq xmm5, r13 | mask in an xmm register
        }

        double last_weight = 0.0;
        bool has_last_weight = false;

        // The delay is just part of the destination displacement here, so
        // group equal weights (one weight load each) and then walk the
        // destinations in address order
        size_t stride = row_stride;
        std::sort(n->outgoing.begin(), n->outgoing.end(), [&](const SynapseDesc& a_ref, const SynapseDesc& b_ref) { const SynapseDesc *a = &a_ref, *b = &b_ref;
            if (a->weight != b->weight) {
                return a->weight < b->weight;
            }
            return (size_t)a->delay * stride + a->to <
                   (size_t)b->delay * stride + b->to;
        });
        for (SynapseDesc& e_ref : n->outgoing) { SynapseDesc* e = &e_ref;
            if (e->weight == 0) continue; // no effect, don't emit code for it

            // Destination cell is delay rows past the current row (mirrored
            // table, no wraparound), so its whole address is one displacement
            int16_t delay = e->delay;
            int32_t dest_offset = delay * row_stride + e->to * data_size;
            double weight = e->weight;

            if (discrete) {
                if (!has_last_weight || (has_last_weight && weight != last_weight)) {
                    jit_pc = jit_writei(jit_pc, jit_imul32i(rax, r13, (int32_t)(int16_t)weight)); // imul eax, r13d, weight | fired (0/1) * weight
                }
                jit_pc = jit_writei(jit_pc, jit_add16_mem(r11, dest_offset, rax)); // add [r11+delay*stride+dest*2], ax | add weight if we fired
            } else {
                if (!has_last_weight || (has_last_weight && weight != last_weight)) {
                    jit_pc = jit_writei(jit_pc, jit_sd_rip(0xf2, 0x10, xmm3, jit_pc, pool_const(weight))); // movsd xmm3, [rip+w]
                    jit_pc = jit_writei(jit_pc, {{0x66,0x0f,0x54,0xdd}, 4}); // andpd xmm3, xmm5 | (fired) ? weight : 0.0
                }
                jit_pc = jit_writei(jit_pc, jit_movsd_load(xmm4, r11, dest_offset)); // movsd xmm4, [r11+delay*stride+dest*8] | load charge
                jit_pc = jit_writei(jit_pc, {{0xf2,0x0f,0x58,0xe3}, 4}); // addsd xmm4, xmm3                                  | add weight if we fired
                jit_pc = jit_writei(jit_pc, jit_movsd_store(r11, dest_offset, xmm4)); // movsd [r11+delay*stride+dest*8], xmm4 | store charge
            }

            last_weight = weight;
            has_last_weight = true;
        }
    }

    ////////////////////////////////
    // End Individual Neuron Code //
    ////////////////////////////////
    jit_pc = jit_writei(jit_pc, {{0x49,0xff,0xc1}, 3}); // inc r9 | outer loop (ts)
    {
        int32_t rel = outer_loop_branch_backwards_jump_target - (jit_pc + 5);
        jit_pc = jit_writei(jit_pc, {{0xe9, (uint8_t)(rel & 0xFF), (uint8_t)((rel >> 8) & 0xFF),
                                      (uint8_t)((rel >> 16) & 0xFF), (uint8_t)((rel >> 24) & 0xFF)}, 5}); // jmp top
    }
    {
        // Patch the rel32 of the outer loop exit (jcc rel32 is 6 bytes)
        int32_t rel = jit_pc - (outer_loop_branch_patch_point + 6);
        jit_write_32(outer_loop_branch_patch_point + 2, (uint32_t)rel);
    }

    ////////////////////
    // Outer Loop End //
    ////////////////////
    jit_pc = jit_writei(jit_pc, {{0x49,0x8b,0x00}, 3}); //     mov rax, QWORD PTR [r8] | load timestep
    jit_pc = jit_writei(jit_pc, {{0x48,0x01,0xf8}, 3}); //     add rax, rdi            | add duration
    if (run_time_inclusive) {
        jit_pc = jit_writei(jit_pc, {{0x48,0xff,0xc0}, 3}); // inc rax                 | inclusive runs one extra step
    }
    jit_pc = jit_writei(jit_pc, {{0x49,0x89,0x00}, 3}); //     mov QWORD PTR [r8], rax | store timestep

    // No min potential clamp here. Clamping the next row would also clamp the
    // synapse events already waiting in it (and anything apply_spike adds
    // before the next run), unlike risp which only clamps integrated charge.
    // The next timestep's per-neuron clamp takes care of it instead.

    //////////////
    // Epilogue //
    //////////////
    if (use_avx2) {
        jit_pc = jit_writei(jit_pc, {{0xc5, 0xf8, 0x77}, 3}); // vzeroupper | no AVX-SSE transition penalty in the caller
    }
    jit_pc = jit_writei(jit_pc, {{0x41, 0x5f}, 2}); // pop r15
    jit_pc = jit_writei(jit_pc, {{0x41, 0x5e}, 2}); // pop r14
    jit_pc = jit_writei(jit_pc, {{0x41, 0x5d}, 2}); // pop r13
    jit_pc = jit_writei(jit_pc, {{0x41, 0x5c}, 2}); // pop r12
    jit_pc = jit_writei(jit_pc, {{0x5b}, 1}); //       pop rbx
    jit_pc = jit_writei(jit_pc, {{0xc3},1}); //        ret

    if (jit_pc > pool_low) {
        throw SRE("crisp: jit code ran into the constant pool");
    }

    // FILE* fp = fopen("out.bin", "w");
    // for (uint8_t* i = (uint8_t*)(void*)vtable.compiled_apply_spike; i < jit_pc; i++) {
    //     fwrite(i, 1, 1, fp);
    // }
    // fclose(fp);

    // clang-format on
#endif

#if defined(__APPLE__) && defined(__aarch64__)
    pthread_jit_write_protect_np(1); // back to executable for this thread
    sys_icache_invalidate(jitcode, jit_pc - jitcode);
#else
    if (mprotect(jitcode, jitsize, PROT_READ | PROT_EXEC) != 0) {
        throw SRE("crisp: failed to mprotect jit code as executable");
    }

    // ARM and RISC-V don't keep the instruction cache coherent with data
    // writes, so the freshly written code has to be flushed before it runs
    // (no-op on x86)
    __builtin___clear_cache((char*)jitcode, (char*)jit_pc);
#endif
}

Network::~Network() {
    release();

    free(fire_count);
    free(last_fire);
}

void Network::apply_spike(const Spike& s, bool normalized) {
    if (normalized && (s.value < -1 || s.value > 1)) {
        throw SRE("crisp::Network::apply_spike() - value (" +
                  to_string(s.value) + ") must be in [-1,1].");
    }

    if (s.time < 0) {
        throw SRE("crisp::Network::apply_spike() - negative spike time");
    }
    if ((size_t)s.time >= tracked_timesteps) {
        grow(s.time);
    }

    double spike_value = (normalized) ? s.value * spike_value_factor : s.value;

    vtable.compiled_apply_spike(charge_table, timestep, input_mappings[s.id],
                                s.time,
                                discrete ? floor(spike_value) : spike_value);
}

void Network::run(size_t duration) {
    if (timestep != 0) {
        vtable.compiled_clear_output_tracking(fire_count, last_fire);
    }

    vtable.compiled_run(duration, charge_table, fire_count, last_fire,
                        &timestep);
}

double Network::get_time() { return timestep; }

double Network::output_last_fire(int output_id) {
    return vtable.compiled_output_last_fire(last_fire, output_id);
}
vector<double> Network::output_last_fires() {
    vector<double> return_vector;

    for (size_t i = 0; i < output_mappings.size(); i++) {
        return_vector.push_back(output_last_fire(i));
    }

    return return_vector;
}

int Network::output_count(int output_id) {
    return vtable.compiled_output_count(fire_count, output_id);
}

vector<int> Network::output_counts() {
    vector<int> return_vector;

    for (size_t i = 0; i < output_mappings.size(); i++) {
        return_vector.push_back(output_count(i));
    }

    return return_vector;
}

vector<double> Network::output_vector(int output_id) {
    (void)output_id;
    return vector<double>{};
}
vector<vector<double>> Network::output_vectors() {
    return vector<vector<double>>{};
}

long long Network::total_neuron_counts() { return -1; }
long long Network::total_neuron_accumulates() { return -1; }
vector<int> Network::neuron_counts() {
    vector<int> count(neuron_count);

    for (size_t i = 0; i < output_mappings.size(); i++) {
        count[output_mappings[i]] = output_count(i);
    }

    assert(count.size() == neuron_count);
    return count;
}
vector<double> Network::neuron_last_fires() { return vector<double>{}; }
vector<vector<double>> Network::neuron_vectors() {
    return vector<vector<double>>{};
}

vector<double> Network::neuron_charges() {
    vector<double> return_vector(neuron_count);

    for (size_t i = 0; i < neuron_count; i++) {
        // The charge table isn't clamped between runs (see the end of
        // compiled_run), so clamp what we report like risp does
        return_vector[i] =
            max(vtable.compiled_neuron_charge(charge_table, timestep, i),
                min_potential);
    }

    assert(return_vector.size() == neuron_count);
    return return_vector;
}

/** synapse_weights() returns three vectors, pres, posts and vals. Each
 * entry represents a synapse weight -- pres[i] is the id of the pre-neuron,
 * posts[i] is the id of the post-neuron, and vas[i] is the weight of the
 * synapse.*/
void Network::synapse_weights(vector<uint32_t>& pres, vector<uint32_t>& posts,
                              vector<double>& vals) {
    pres.clear();
    posts.clear();
    vals.clear();
}

void Network::clear_activity() {
    // Same as risp: wipe charges, output tracking and time
    vtable.compiled_clear_activity(charge_table);
    vtable.compiled_clear_output_tracking(fire_count, last_fire);
    timestep = 0;
}

void Network::clear_output_tracking() {
    vtable.compiled_clear_output_tracking(fire_count, last_fire);
}

Processor::Processor(json& params) {
    Parameter_Check_Json_T(params, crisp_spec);

    /* Default params */

    min_delay = 1;
    leak_mode = "none";
    run_time_inclusive = false;
    threshold_inclusive = true;
    configurable_min_potential = false;

    /* You don't have to check for these, because they are required in the
     * JSON
     */
    max_delay = params["max_delay"];
    min_threshold = params["min_threshold"];
    max_threshold = params["max_threshold"];
    min_potential = params["min_potential"];
    discrete = params["discrete"];

    if (!params.contains("min_weight"))
        throw SRE("CRISP: Need parameter min_weight.");
    if (!params.contains("max_weight"))
        throw SRE("CRISP: Need parameter max_weight.");
    if (params.contains("inputs_from_weights")) {
        throw SRE("CRISP: inputs_from_weights not supported");
    }

    min_weight = params["min_weight"];
    max_weight = params["max_weight"];

    // spike_value_factor has to be set after discrete and threshold_inclusive
    if (params.contains("threshold_inclusive"))
        threshold_inclusive = params["threshold_inclusive"];

    if (params.contains("spike_value_factor")) {
        spike_value_factor = params["spike_value_factor"];
    } else {
        // Same default and warning as risp: a max weight spike can't make a
        // neuron fire on its own
        spike_value_factor = max_weight;
        if (max_weight < max_threshold ||
            (!threshold_inclusive && max_weight == max_threshold)) {
            fprintf(stderr,
                    "Warning: max_weight <%s max_threshold and "
                    "spike_value_factor unset.\n",
                    (threshold_inclusive) ? "=" : "");
            fprintf(stderr, "Spike_value_factor set to %lg.\n",
                    spike_value_factor);
        }
    }

    if (params.contains("tracked_timesteps")) {
        size_t tt = params["tracked_timesteps"];
        if (tt <= max_delay) {
            throw SRE("CRISP: tracked_timesteps cannot be <= max_delay");
        }

        tracked_timesteps_count = tt;
    } else {
        tracked_timesteps_count = max_delay + 1;
    }

    if (params.contains("leak_mode")) {
        leak_mode = params["leak_mode"];
    }

    if (leak_mode != "all" && leak_mode != "none" &&
        leak_mode != "configurable") {
        throw SRE("Reading processor json - bad leak_mode. Must be all, none "
                  "or configurable");
    }

    if (params.contains("threshold_inclusive"))
        threshold_inclusive = params["threshold_inclusive"];
    if (params.contains("run_time_inclusive"))
        run_time_inclusive = params["run_time_inclusive"];

    if (params.contains("configurable_min_potential")) {
        configurable_min_potential = params["configurable_min_potential"];
    }
    if (params.contains("nonpositive_threshold_mode")) {
        if (params["nonpositive_threshold_mode"] != "generative") {
            throw SRE("CRISP: nonpositive_threshold_mode must be generative, "
                      "we don't support the legacy behavior");
        }
    }

    /* General Error Checking */
    if (!is_integer(max_delay)) {
        throw SRE("max_delay must be an integer.");
    }
    if (discrete) {
        if (!is_integer(min_weight)) {
            throw SRE("min_weight must be an integer.");
        }
        if (!is_integer(max_weight)) {
            throw SRE("max_weight must be an integer.");
        }
        if (!is_integer(min_potential)) {
            throw SRE("min_potential must be an integer.");
        }
        if (!is_integer(min_threshold)) {
            throw SRE("min_threshold must be an integer.");
        }
        if (!is_integer(max_threshold)) {
            throw SRE("max_threshold must be an integer.");
        }
    }

    if (min_potential > 0) {
        throw SRE("Reading processor json - min_potential must be <= 0.");
    }

    /* Have the saved parameters include all of the default information. The
     * reason is that this way, if defaults change, you can still have this
     * information stored. */
    saved_params["min_weight"] = min_weight;
    saved_params["max_weight"] = max_weight;
    saved_params["spike_value_factor"] = spike_value_factor;

    saved_params["max_delay"] = max_delay;
    saved_params["min_threshold"] = min_threshold;
    saved_params["max_threshold"] = max_threshold;
    saved_params["min_potential"] = min_potential;
    saved_params["tracked_timesteps"] = tracked_timesteps_count;

    saved_params["run_time_inclusive"] = run_time_inclusive;
    saved_params["threshold_inclusive"] = threshold_inclusive;
    saved_params["nonpositive_threshold_mode"] = "generative";
    saved_params["configurable_min_potential"] = configurable_min_potential;

    saved_params["leak_mode"] = leak_mode;
    saved_params["discrete"] = discrete;
}

Processor::~Processor() {
    map<int, crisp::Network*>::const_iterator it;
    for (it = networks.begin(); it != networks.end(); ++it)
        delete it->second;
}

bool Processor::load_network(neuro::Network* net, int network_id) {
    crisp::Network* crisp_net;
    string error = "";
    string rln = "crisp::load_network() - ";

    /* Error Check properties */
    if (!net->is_node_property("Threshold")) {
        error = rln + "Missing node' Threshold property\n";
    }
    if (!net->is_edge_property("Weight")) {
        error += (rln + "Missing edge Weight property\n");
    }
    if (!net->is_edge_property("Delay")) {
        error += (rln + "Missing edge Delay propery\n");
    }
    if (leak_mode[0] == 'c' && !net->is_node_property("Leak")) {
        error += (rln + "Missing node' Leak propery\n");
    }

    if (net->get_properties().as_json() != get_network_properties().as_json()) {
        error += (rln + "neuro::Network's properties are different than "
                        "processor's network properties\n");
    }

    if (error != "") {
        cerr << error;
        // return false;
    }

    if (networks.find(network_id) != networks.end())
        delete networks[network_id];

    crisp_net = new crisp::Network(
        net, min_potential, leak_mode[0], tracked_timesteps_count,
        spike_value_factor, discrete, run_time_inclusive, threshold_inclusive,
        configurable_min_potential);

    networks[network_id] = crisp_net;

    return true;
}

bool Processor::load_networks(std::vector<neuro::Network*>& n) {
    for (size_t i = 0; i < n.size(); i++) {
        if (load_network(n[i], i) == false) {
            for (size_t j = 0; j <= i; j++) {
                delete networks[j];
                networks.erase(j);
            }

            return false;
        }
    }

    return true;
}

void Processor::clear(int network_id) {
    crisp::Network* crisp_net = get_crisp_network(network_id);
    networks.erase(network_id);
    delete crisp_net;
}

void Processor::apply_spike(const Spike& s, bool normalized, int network_id) {
    get_crisp_network(network_id)->apply_spike(s, normalized);
}

void Processor::apply_spike(const Spike& s, const vector<int>& network_ids,
                            bool normalized) {
    for (size_t i = 0; i < network_ids.size(); i++) {
        apply_spike(s, normalized, network_ids[i]);
    }
}

void Processor::apply_spikes(const vector<Spike>& s, bool normalized,
                             int network_id) {
    for (size_t i = 0; i < s.size(); i++) {
        apply_spike(s[i], normalized, network_id);
    }
}

void Processor::apply_spikes(const vector<Spike>& s,
                             const vector<int>& network_ids, bool normalized) {
    for (size_t i = 0; i < network_ids.size(); i++) {
        apply_spikes(s, network_ids[i], normalized);
    }
}

void Processor::run(double duration, int network_id) {
    if (duration < 0) {
        throw SRE("crisp::Processor::run called with a negative duration (" +
                  to_string(duration) + ").");
    }

    get_crisp_network(network_id)->run(static_cast<size_t>(duration));
}

void Processor::run(double duration, const vector<int>& network_ids) {
    for (size_t i = 0; i < network_ids.size(); i++) {
        run(duration, network_ids[i]);
    }
}

long long Processor::total_neuron_counts(int network_id) {
    return get_crisp_network(network_id)->total_neuron_counts();
}

long long Processor::total_neuron_accumulates(int network_id) {
    return get_crisp_network(network_id)->total_neuron_accumulates();
}

double Processor::get_time(int network_id) {
    return get_crisp_network(network_id)->get_time();
}

bool Processor::track_output_events(int output_id, bool track, int network_id) {
    (void)output_id;
    (void)track;
    (void)network_id;
    return false;
}

bool Processor::track_neuron_events(uint32_t node_id, bool track,
                                    int network_id) {
    (void)node_id;
    (void)track;
    (void)network_id;
    return false;
}

double Processor::output_last_fire(int output_id, int network_id) {
    return get_crisp_network(network_id)->output_last_fire(output_id);
}

vector<double> Processor::output_last_fires(int network_id) {
    return get_crisp_network(network_id)->output_last_fires();
}

int Processor::output_count(int output_id, int network_id) {
    return get_crisp_network(network_id)->output_count(output_id);
}

vector<int> Processor::output_counts(int network_id) {
    return get_crisp_network(network_id)->output_counts();
}

vector<double> Processor::output_vector(int output_id, int network_id) {
    return get_crisp_network(network_id)->output_vector(output_id);
}

vector<vector<double>> Processor::output_vectors(int network_id) {
    return get_crisp_network(network_id)->output_vectors();
}

vector<int> Processor::neuron_counts(int network_id) {
    return get_crisp_network(network_id)->neuron_counts();
}

vector<vector<double>> Processor::neuron_vectors(int network_id) {
    return get_crisp_network(network_id)->neuron_vectors();
}

vector<double> Processor::neuron_charges(int network_id) {
    return get_crisp_network(network_id)->neuron_charges();
}

vector<double> Processor::neuron_last_fires(int network_id) {
    return get_crisp_network(network_id)->neuron_last_fires();
}

void Processor::synapse_weights(vector<uint32_t>& pre, vector<uint32_t>& posts,
                                vector<double>& vals, int network_id) {
    return get_crisp_network(network_id)->synapse_weights(pre, posts, vals);
}

void Processor::clear_activity(int network_id) {
    get_crisp_network(network_id)->clear_activity();
}

PropertyPack Processor::get_network_properties() const {
    PropertyPack pp;

    pp.add_node_property("Threshold", min_threshold, max_threshold,
                         discrete ? Property::Type::INTEGER
                                  : Property::Type::DOUBLE);

    if (leak_mode[0] == 'c') {
        pp.add_node_property("Leak", 0, 1, Property::Type::BOOLEAN);
    }
    if (configurable_min_potential) {
        pp.add_node_property("MinPotAV", 0, -min_potential,
                             Property::Type::DOUBLE);
    }

    pp.add_edge_property("Weight", min_weight, max_weight,
                         discrete ? Property::Type::INTEGER
                                  : Property::Type::DOUBLE);

    pp.add_edge_property("Delay", min_delay, max_delay,
                         Property::Type::INTEGER);

    return pp;
}

json Processor::get_processor_properties() const {
    json j = json::object();

    j["binary_input"] = true;
    j["spike_raster_info"] = false;
    j["plasticity"] = "none";
    j["integration_delay"] = false;
    j["run_time_inclusive"] = run_time_inclusive;
    j["threshold_inclusive"] = threshold_inclusive;

    return j;
}

json Processor::get_params() const { return saved_params; }

string Processor::get_name() const { return "crisp"; }

Network* Processor::get_crisp_network(int network_id) {
    map<int, crisp::Network*>::const_iterator it;
    char buf[200];
    it = networks.find(network_id);
    if (it == networks.end()) {
        snprintf(buf, 200,
                 "crisp::Processor::get_crisp_network() network_id %d does not "
                 "exist",
                 network_id);
        throw SRE((string)buf);
    }

    return it->second;
}

} // namespace crisp
