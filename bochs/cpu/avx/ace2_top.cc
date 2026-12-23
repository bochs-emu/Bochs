/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//   Copyright (c) 2026 Stanislav Shwartsman
//          Written by Stanislav Shwartsman [sshwarts at sourceforge net]
//
//  This library is free software; you can redistribute it and/or
//  modify it under the terms of the GNU Lesser General Public
//  License as published by the Free Software Foundation; either
//  version 2 of the License, or (at your option) any later version.
//
//  This library is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
//  Lesser General Public License for more details.
//
//  You should have received a copy of the GNU Lesser General Public
//  License along with this library; if not, write to the Free Software
//  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA B 02110-1301 USA
//
/////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////
//
// ace2_top.cc
//
// ACE v2: Tile Outer Product Instructions.
//
/////////////////////////////////////////////////////////////////////////

#define NEED_CPU_REG_SHORTCUTS 1
#include "bochs.h"
#include "cpu.h"
#define LOG_THIS BX_CPU_THIS_PTR

#if BX_SUPPORT_AMX

#include "amx.h"
#include "cpu/decoder/ia_opcodes.h"
#include "softfloat3e/include/softfloat.h"
#include "wide_int.h"
#include "fpu/softfloat-specialize.h"

extern softfloat_status_t mxcsr_to_softfloat_status_word(bx_mxcsr_t mxcsr);
extern softfloat_status_t prepare_ne_softfloat_status_helper(bool denormals_are_zeros);
extern float32 convert_fixpoint128_scaled_to_fp32_ftz_rne(Bit128s x, int adjust);
extern float32 mx_accumulate(float32 srcdest, float32 sop, softfloat_status_t *status);

/* ==========================================================================
 * FP32 and FP64 Rank-1 Outer Products (TOP1PS, TOP1PD). No block scaling, no
 * masking or zeroing support. Unlike all other outer products these consult
 * and update MXCSR, support embedded rounding and could deliver #XM.
 * The result is computed in a local copy of the tile and committed only after
 * all floating point exceptions were checked: #XM must leave the tile unmodified.
 * ==========================================================================
 */

// FP32 tile: 16 rows x 16 columns
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP1PS_TnnnWdqHdq(bxInstruction_c *i)
{
  unsigned tile_dst = i->dst();
  check_tile(i, tile_dst);

  const BxPackedAvxRegister &src1 = BX_READ_AVX_REG(i->src1()); // A (row)
  const BxPackedAvxRegister &src2 = BX_READ_AVX_REG(i->src2()); // B (col)

  AMX::TILE dst = BX_CPU_THIS_PTR amx->tile[tile_dst];

  softfloat_status_t status = mxcsr_to_softfloat_status_word(MXCSR);
  softfloat_status_word_rc_override(status, i);

  for (unsigned row=0; row < 16; row++) {
    float32 a = src1.vmm32u(row);
    for (unsigned col=0; col < 16; col++) {
      dst.row[row].vmm32u(col) = f32_fmadd(a, src2.vmm32u(col), dst.row[row].vmm32u(col), &status);
    }
  }

  check_exceptionsSSE(softfloat_getExceptionFlags(&status));

  BX_CPU_THIS_PTR amx->tile[tile_dst] = dst;
  BX_CPU_THIS_PTR amx->set_tile_used(tile_dst);

  BX_NEXT_INSTR(i);
}

// FP64 tile: 16 rows x 8 columns, src1 is an even aligned pair of ZMM registers
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP1PD_TnnnWdqHdq(bxInstruction_c *i)
{
  if (i->src1() & 1) {
    BX_ERROR(("%s: first source must be an even register", i->getIaOpcodeNameShort()));
    exception(BX_UD_EXCEPTION, 0);
  }

  unsigned tile_dst = i->dst();
  check_tile(i, tile_dst);

  const BxPackedAvxRegister &src2 = BX_READ_AVX_REG(i->src2()); // B (col)

  AMX::TILE dst = BX_CPU_THIS_PTR amx->tile[tile_dst];

  softfloat_status_t status = mxcsr_to_softfloat_status_word(MXCSR);
  softfloat_status_word_rc_override(status, i);

  for (unsigned row=0; row < 16; row++) {
    float64 a = BX_READ_AVX_REG(i->src1() + (row >> 3)).vmm64u(row & 7); // A (row)
    for (unsigned col=0; col < 8; col++) {
      dst.row[row].vmm64u(col) = f64_fmadd(a, src2.vmm64u(col), dst.row[row].vmm64u(col), &status);
    }
  }

  check_exceptionsSSE(softfloat_getExceptionFlags(&status));

  BX_CPU_THIS_PTR amx->tile[tile_dst] = dst;
  BX_CPU_THIS_PTR amx->set_tile_used(tile_dst);

  BX_NEXT_INSTR(i);
}

/* ==========================================================================
 * MX FP4 Rank-8 Outer Product (TOP8FMXBF4PS). BSR-scaled, the scale format is
 * E8M0 or E5M3 as selected by imm8 bit 6. No masking or zeroing support per
 * spec Section 8.2.1.
 * ==========================================================================
 */

// FP4 E2M1 nibble -> fixed-point integer (exact, no rounding). Spec Section 8.2.1
// "fp4_e2m1_to_fixpoint": the fixed-point factor is 2, so the eight magnitudes
// 0, 0.5, 1, 1.5, 2, 3, 4 and 6 become the integers 0, 1, 2, 3, 4, 6, 8 and 12.
static int convert_bf4_to_fixpoint(Bit8u nibble)
{
  int exp  = (nibble >> 1) & 0x3;
  int mant = nibble & 0x1;
  int magnitude = exp ? ((2 + mant) << (exp - 1)) : mant;
  return (nibble & 0x8) ? -magnitude : magnitude;
}

// Block scale byte -> integer mantissa and exponent, the scale value being
// mantissa * 2^exp. E8M0 is a pure power of two, E5M3 carries a 3-bit mantissa
// with exponent bias 15, where a zero exponent field means a subnormal and the
// byte 0x00 means an exact zero. The spec uses this helper in every MX outer
// product (_scale_int_mantissa) but never defines it.
static void mx_scale_int_mantissa(Bit8u scale, bool e5m3, int *mantissa, int *exp)
{
  if (! e5m3) {
    *mantissa = 1;                    // E8M0: 2^(scale-127)
    *exp = (int) scale - 127;
    return;
  }

  int exp5 = scale >> 3, mant3 = scale & 0x7;

  if (! exp5) {
    *mantissa = mant3;                // E5M3 subnormal: (mant3/8) * 2^-14
    *exp = -17;
  }
  else {
    *mantissa = 8 + mant3;            // E5M3 normal: (1 + mant3/8) * 2^(exp5-15)
    *exp = exp5 - 18;
  }
}

// Rank-8 MX FP4 outer product subtile: 8 nibble pairs -> integer sum of products
// -> scaled FP32 -> FP32 accumulate. Spec Section 8.2.1 "op8mxbf4_subtile".
// The sum of products cannot exceed 8*12*12 and a scale mantissa cannot exceed
// 15, so the scaled magnitude stays below 2^18 and the int128 accumulator of the
// pseudocode is not needed, only the shared converter is 128-bit.
static float32 op8mxbf4_subtile(float32 srcdest, Bit32u src1_dword, Bit8u src1_scale,
                                                 Bit32u src2_dword, Bit8u src2_scale,
                                                 bool e5m3, softfloat_status_t *status)
{
  if (src1_scale == 0xFF || src2_scale == 0xFF)
    return float32_default_nan; // NaN scale -> QNaN Indefinite

  int sop = 0;

  for (unsigned k=0; k < 8; k++) {
    sop += convert_bf4_to_fixpoint((src1_dword >> (4*k)) & 0xF) *
           convert_bf4_to_fixpoint((src2_dword >> (4*k)) & 0xF);
  }

  int mant1, mant2, exp1, exp2;
  mx_scale_int_mantissa(src1_scale, e5m3, &mant1, &exp1);
  mx_scale_int_mantissa(src2_scale, e5m3, &mant2, &exp2);

  float32 sop_fp32;

  if (mant1 && mant2)
    sop_fp32 = convert_fixpoint128_scaled_to_fp32_ftz_rne((Bit64s) sop * mant1 * mant2, -2 + exp1 + exp2);
  else
    sop_fp32 = (sop < 0) ? 0x80000000 : 0; // an E5M3 zero scale suppresses the
                                           // contribution, the zero keeps the
                                           // sign of the sum of products
  return mx_accumulate(srcdest, sop_fp32, status);
}

// FP32 tile: 16 rows x 16 columns
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP8FMXBF4PS_TnnnWdqHdqIb(bxInstruction_c *i)
{
  unsigned tile_dst = i->dst();
  check_tile(i, tile_dst);

  const BxPackedAvxRegister &src1 = BX_READ_AVX_REG(i->src1()); // A (row)
  const BxPackedAvxRegister &src2 = BX_READ_AVX_REG(i->src2()); // B (col)

  Bit8u imm8 = i->Ib();
  unsigned a_group = imm8 & 0x3;
  unsigned b_group = (imm8 >> 3) & 0x3;
  bool e5m3 = (imm8 >> 6) & 0x1; // imm8 bits 2, 5 and 7 are reserved and ignored

  const AMX::SCALEDATA &bsr = BX_CPU_THIS_PTR amx->scaledata;

  Bit8u src1_scales[16], src2_scales[16];
  for (unsigned s=0; s < 16; s++) {
    src1_scales[s] = bsr.scale[1].vmmubyte(s*4 + a_group); // A = upper BSR half
    src2_scales[s] = bsr.scale[0].vmmubyte(s*4 + b_group); // B = lower BSR half
  }

  AMX::TILE *tdst = &(BX_CPU_THIS_PTR amx->tile[tile_dst]);

  softfloat_status_t status = prepare_ne_softfloat_status_helper(false);

  for (unsigned row=0; row < 16; row++) {
    for (unsigned col=0; col < 16; col++) {
      tdst->row[row].vmm32u(col) = op8mxbf4_subtile(tdst->row[row].vmm32u(col),
                                                      src1.vmm32u(row), src1_scales[row],
                                                      src2.vmm32u(col), src2_scales[col],
                                                      e5m3, &status);
    }
  }

  BX_CPU_THIS_PTR amx->set_tile_used(tile_dst);

  BX_NEXT_INSTR(i);
}

/* ==========================================================================
 * MX INT4 Rank-8 Outer Products (TOP8FMXN[SS,SU,US,UU]PS). BSR-scaled, the
 * scale format is E8M0 or E5M3 as selected by imm8 bit 6. No masking or
 * zeroing support per spec Section 8.2.2.
 * ==========================================================================
 */

// Rank-8 MX INT4 outer product subtile: 8 nibble pairs -> integer sum of
// products -> scaled FP32 -> FP32 accumulate. Spec Section 8.2.2
// "op8mxn_subtile". Unlike the MX FP4 and the ACE v1 MX FP8 products there is
// no fixed-point correction: the implicit bias (_mxint_adjust) is 2^0 for INT4
// in all four sign variants, the inputs being plain integers.
static float32 op8mxn_subtile(float32 srcdest, Bit32u src1_dword, Bit8u src1_scale,
                                               Bit32u src2_dword, Bit8u src2_scale,
                                               bool a_signed, bool b_signed, bool e5m3,
                                               softfloat_status_t *status)
{
  if (src1_scale == 0xFF || src2_scale == 0xFF)
    return float32_default_nan; // NaN scale -> QNaN Indefinite

  int sop = 0;

  for (unsigned k=0; k < 8; k++) {
    int a_nibble = (src1_dword >> (4*k)) & 0xF;
    int b_nibble = (src2_dword >> (4*k)) & 0xF;
    int a = (a_signed && (a_nibble & 0x8)) ? a_nibble - 16 : a_nibble;
    int b = (b_signed && (b_nibble & 0x8)) ? b_nibble - 16 : b_nibble;
    sop += a * b;
  }

  int mant1, mant2, exp1, exp2;
  mx_scale_int_mantissa(src1_scale, e5m3, &mant1, &exp1);
  mx_scale_int_mantissa(src2_scale, e5m3, &mant2, &exp2);

  float32 sop_fp32;

  if (mant1 && mant2)
    sop_fp32 = convert_fixpoint128_scaled_to_fp32_ftz_rne((Bit64s) sop * mant1 * mant2, exp1 + exp2);
  else
    sop_fp32 = (sop < 0) ? 0x80000000 : 0; // an E5M3 zero scale suppresses the
                                           // contribution, the zero keeps the
                                           // sign of the sum of products
  return mx_accumulate(srcdest, sop_fp32, status);
}

// FP32 tile: 16 rows x 16 columns
void BX_CPP_AttrRegparmN(3) BX_CPU_C::top8fmxn_execute(bxInstruction_c *i, bool a_signed, bool b_signed)
{
  unsigned tile_dst = i->dst();
  check_tile(i, tile_dst);

  const BxPackedAvxRegister &src1 = BX_READ_AVX_REG(i->src1()); // A (row)
  const BxPackedAvxRegister &src2 = BX_READ_AVX_REG(i->src2()); // B (col)

  Bit8u imm8 = i->Ib();
  unsigned a_group = imm8 & 0x3;
  unsigned b_group = (imm8 >> 3) & 0x3;
  bool e5m3 = (imm8 >> 6) & 0x1; // imm8 bits 2, 5 and 7 are reserved and ignored

  const AMX::SCALEDATA &bsr = BX_CPU_THIS_PTR amx->scaledata;

  Bit8u src1_scales[16], src2_scales[16];
  for (unsigned s=0; s < 16; s++) {
    src1_scales[s] = bsr.scale[1].vmmubyte(s*4 + a_group); // A = upper BSR half
    src2_scales[s] = bsr.scale[0].vmmubyte(s*4 + b_group); // B = lower BSR half
  }

  AMX::TILE *tdst = &(BX_CPU_THIS_PTR amx->tile[tile_dst]);

  softfloat_status_t status = prepare_ne_softfloat_status_helper(false);

  for (unsigned row=0; row < 16; row++) {
    for (unsigned col=0; col < 16; col++) {
      tdst->row[row].vmm32u(col) = op8mxn_subtile(tdst->row[row].vmm32u(col),
                                                    src1.vmm32u(row), src1_scales[row],
                                                    src2.vmm32u(col), src2_scales[col],
                                                    a_signed, b_signed, e5m3, &status);
    }
  }

  BX_CPU_THIS_PTR amx->set_tile_used(tile_dst);

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP8FMXNSSPS_TnnnWdqHdqIb(bxInstruction_c *i) { top8fmxn_execute(i, true, true); }
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP8FMXNSUPS_TnnnWdqHdqIb(bxInstruction_c *i) { top8fmxn_execute(i, true, false); }
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP8FMXNUSPS_TnnnWdqHdqIb(bxInstruction_c *i) { top8fmxn_execute(i, false, true); }
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP8FMXNUUPS_TnnnWdqHdqIb(bxInstruction_c *i) { top8fmxn_execute(i, false, false); }

/* ==========================================================================
 * MX INT8 Rank-4 Outer Products (TOP4MXB[SU,US,UU]PS). The ACE v1 signed by
 * signed TOP4MXBSSPS in ace_top.cc is the fourth variant of the same product.
 * BSR-scaled, E8M0 only: the E5M3 option of ACE v2 covers the rank-8 MX FP4 and
 * MX INT4 products, so imm8 bit 6 is reserved here per spec Section 8.2.3.
 * No masking or zeroing support.
 * ==========================================================================
 */

void BX_CPP_AttrRegparmN(3) BX_CPU_C::top4mxb_execute(bxInstruction_c *i, bool a_signed, bool b_signed)
{
  unsigned tile_dst = i->dst();
  check_tile(i, tile_dst);

  const BxPackedAvxRegister &src1 = BX_READ_AVX_REG(i->src1()); // A (row)
  const BxPackedAvxRegister &src2 = BX_READ_AVX_REG(i->src2()); // B (col)

  Bit8u imm8 = i->Ib();
  unsigned a_group = imm8 & 0x3;
  unsigned b_group = (imm8 >> 3) & 0x3;

  const AMX::SCALEDATA &bsr = BX_CPU_THIS_PTR amx->scaledata;

  Bit8u src1_scales[16], src2_scales[16];
  for (unsigned s=0; s < 16; s++) {
    src1_scales[s] = bsr.scale[1].vmmubyte(s*4 + a_group); // A = upper BSR half
    src2_scales[s] = bsr.scale[0].vmmubyte(s*4 + b_group); // B = lower BSR half
  }

  AMX::TILE *tdst = &(BX_CPU_THIS_PTR amx->tile[tile_dst]);

  softfloat_status_t status = prepare_ne_softfloat_status_helper(false);

  for (unsigned row=0; row < 16; row++) {
    Bit32u src1_quad = src1.vmm32u(row);
    Bit8u src1_scale = src1_scales[row];

    for (unsigned col=0; col < 16; col++) {
      Bit32u src2_quad = src2.vmm32u(col);
      Bit8u src2_scale = src2_scales[col];

      if (src1_scale == 0xFF || src2_scale == 0xFF) {
        tdst->row[row].vmm32u(col) = float32_default_nan; // E8M0 NaN -> QNaN Indefinite
        continue;
      }

      // Sum of 4 byte products, the signed ones being SX.XXXXXX and the
      // unsigned ones XX.XXXXXX fixed-point: the implicit bias is 2^-6 per
      // element in both cases, so the adjust is -12 for every sign variant.
      Bit64s sop = 0;
      for (unsigned k=0; k < 4; k++) {
        Bit8u a_byte = (Bit8u)(src1_quad >> (k*8));
        Bit8u b_byte = (Bit8u)(src2_quad >> (k*8));
        Bit32s a = a_signed ? (Bit32s)(Bit8s) a_byte : (Bit32s) a_byte;
        Bit32s b = b_signed ? (Bit32s)(Bit8s) b_byte : (Bit32s) b_byte;
        sop += (Bit64s)(a * b);
      }

      int exp_adjust = -12 + (int) src1_scale + (int) src2_scale - 254;
      float32 sop_fp32 = convert_fixpoint128_scaled_to_fp32_ftz_rne(sop, exp_adjust);

      tdst->row[row].vmm32u(col) = mx_accumulate(tdst->row[row].vmm32u(col), sop_fp32, &status);
    }
  }

  BX_CPU_THIS_PTR amx->set_tile_used(tile_dst);

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP4MXBSUPS_TnnnWdqHdqIb(bxInstruction_c *i) { top4mxb_execute(i, true, false); }
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP4MXBUSPS_TnnnWdqHdqIb(bxInstruction_c *i) { top4mxb_execute(i, false, true); }
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP4MXBUUPS_TnnnWdqHdqIb(bxInstruction_c *i) { top4mxb_execute(i, false, false); }

/* ==========================================================================
 * FP16 Rank-2 Outer Product (TOP2PHPS). No block scaling, no masking or
 * zeroing support per spec Section 8.3. MXCSR is neither consulted nor updated.
 * ==========================================================================
 */

// Two FP16 pairs -> FP32 sum of products -> FP32 accumulate. The FP16 inputs
// widen to FP32 exactly, subnormals included, and the products are exact as
// well: 11 by 11 significand bits fit into FP32 and the smallest possible
// product 2^-48 is still a normal number.
// Implemented to match Intel SDE which differs from the spec pseudocode:
//  - the sum of products is fma(a1, b1, fma(a0, b0, +0)), so two products of -0
//    give +0 where p0 + p1 of the pseudocode gives -0, and the NaN priority is
//    that of the FMA: a1, b1, then the first product
//  - the NaN inputs are propagated, not converted to QNaN Indefinite
// DAZ applies to the srcdest accumulator only, the FP16 subnormals are preserved,
// so the status word is prepared with DAZ=0 (and RNE with FTZ=1) and the
// accumulator is flushed explicitly.
static float32 op2ph_subtile(float32 srcdest, Bit32u op1, Bit32u op2, softfloat_status_t *status)
{
  float32 a0 = f16_to_f32((float16) op1, status);
  float32 a1 = f16_to_f32((float16)(op1 >> 16), status);
  float32 b0 = f16_to_f32((float16) op2, status);
  float32 b1 = f16_to_f32((float16)(op2 >> 16), status);

  float32 sop = f32_mulAdd(a0, b0,   0, 0, status);
          sop = f32_mulAdd(a1, b1, sop, 0, status);

  return f32_add(f32_denormal_to_zero(srcdest), sop, status);
}

// FP32 tile: 16 rows x 16 columns
void BX_CPP_AttrRegparmN(1) BX_CPU_C::TOP2PHPS_TnnnWdqHdq(bxInstruction_c *i)
{
  unsigned tile_dst = i->dst();
  check_tile(i, tile_dst);

  const BxPackedAvxRegister &src1 = BX_READ_AVX_REG(i->src1()); // A (row)
  const BxPackedAvxRegister &src2 = BX_READ_AVX_REG(i->src2()); // B (col)

  AMX::TILE *tdst = &(BX_CPU_THIS_PTR amx->tile[tile_dst]);

  softfloat_status_t status = prepare_ne_softfloat_status_helper(false);

  for (unsigned row=0; row < 16; row++) {
    Bit32u op1 = src1.vmm32u(row);
    for (unsigned col=0; col < 16; col++) {
      Bit32u op2 = src2.vmm32u(col);
      tdst->row[row].vmm32u(col) = op2ph_subtile(tdst->row[row].vmm32u(col), op1, op2, &status);
    }
  }

  BX_CPU_THIS_PTR amx->set_tile_used(tile_dst);

  BX_NEXT_INSTR(i);
}

#endif // BX_SUPPORT_AMX
