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

#define NEED_CPU_REG_SHORTCUTS 1
#include "bochs.h"
#include "cpu.h"
#define LOG_THIS BX_CPU_THIS_PTR

#if BX_SUPPORT_EVEX

#include "softfloat3e/include/softfloat.h"

#include "bf16.h"
#include "fp8.h"
#include "simd_int.h"

#include "cpu/decoder/ia_opcodes.h"

// FP8 to BF16 widening converts, the EVEX.W twins of VCVTHF82PH

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVTF82BF16_VbhWf8R(bxInstruction_c *i)
{
  BxPackedAvxRegister result;
  BxPackedYmmRegister op = BX_READ_YMM_REG(i->src());
  Bit32u opmask = i->opmask() ? BX_READ_32BIT_OPMASK(i->opmask()) : (Bit32u) -1;
  unsigned len = i->getVL();
  unsigned num_elements = WORD_ELEMENTS(len);
  bool bf8_src = (i->getIaOpcode() == BX_IA_EVEX_VCVTBF82BF16_VbhWf8_Kmask);

  for (unsigned n=0, tmp_mask = opmask; n < num_elements; n++, tmp_mask >>= 1) {
    if (tmp_mask & 0x1)
      result.vmm16u(n) = bf8_src ? convert_bf8_to_bfloat16(op.ymmubyte(n))
                                 : convert_hf8_to_bfloat16(op.ymmubyte(n));
    else
      result.vmm16u(n) = 0;
  }

  if (! i->isZeroMasking()) {
      simd_pblendw(&BX_READ_AVX_REG(i->dst()), &result, opmask, num_elements);
      BX_CLEAR_AVX_REGZ(i->dst(), len);
  }
  else {
    BX_WRITE_AVX_REGZ(i->dst(), result, len);
  }

  BX_NEXT_INSTR(i);
}

// BF16 to FP8 converts, the EVEX.W1 twins of the AVX10.2 FP16 source forms

// BF162BF8

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVT2BF162BF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister src1 = BX_READ_AVX_REG(i->src1()), src2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL();
  unsigned num_elements_from_source = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVT2BF162BF8S_Vf8HdqWph_Kmask);

  Bit64u opmask = i->opmask() ? BX_READ_OPMASK(i->opmask()) : ~Bit64u(0);

  // first half of the elements come from src2, second half from src1;
  // masked out elements are not converted, the masked write skips them
  Bit64u mask2 = opmask, mask1 = opmask >> num_elements_from_source;

  for (unsigned n=0; n < num_elements_from_source; n++, mask2 >>= 1, mask1 >>= 1) {
    if (mask2 & 0x1)
      result.vmmubyte(n) = convert_ne_bf16_to_bf8(src2.vmm16u(n), saturate);
    if (mask1 & 0x1)
      result.vmmubyte(n + num_elements_from_source) = convert_ne_bf16_to_bf8(src1.vmm16u(n), saturate);
  }

  avx512_write_regb_masked(i, &result, len, opmask);
  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVTBF162BF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister op = BX_READ_AVX_REG(i->src()), res = BX_READ_AVX_REG(i->dst());
  Bit32u opmask = i->opmask() ? BX_READ_32BIT_OPMASK(i->opmask()) : (Bit32u) -1;
  unsigned len = i->getVL();
  unsigned num_elements = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVTBF162BF8S_Vf8HdqWph_Kmask);

  for (unsigned n=0, tmp_mask = opmask; n < num_elements; n++, tmp_mask >>= 1) {
    if (tmp_mask & 0x1)
      res.vmmubyte(n) = convert_ne_bf16_to_bf8(op.vmm16u(n), saturate);
    else if (i->isZeroMasking())
      res.vmmubyte(n) = 0;
  }

  if (len == BX_VL128) {
    BX_WRITE_XMM_REG_LO_QWORD_CLEAR_HIGH(i->dst(), res.vmm64u(0));
  } else {
    BX_WRITE_AVX_REGZ(i->dst(), res, len >> 1); /* write half vector */
  }

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVTBIASBF162BF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2()), res = BX_READ_AVX_REG(i->dst());
  Bit32u opmask = i->opmask() ? BX_READ_32BIT_OPMASK(i->opmask()) : (Bit32u) -1;
  unsigned len = i->getVL();
  unsigned num_elements = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVTBIASBF162BF8S_Vf8HdqWph_Kmask);

  for (unsigned n=0, tmp_mask = opmask; n < num_elements; n++, tmp_mask >>= 1) {
    if (tmp_mask & 0x1)
      res.vmmubyte(n) = convert_truncate_bf16_to_bf8_bias(op2.vmm16u(n), op1.vmm16u(n) & 0xFF, saturate);
    else if (i->isZeroMasking())
      res.vmmubyte(n) = 0;
  }

  if (len == BX_VL128) {
    BX_WRITE_XMM_REG_LO_QWORD_CLEAR_HIGH(i->dst(), res.vmm64u(0));
  } else {
    BX_WRITE_AVX_REGZ(i->dst(), res, len >> 1); /* write half vector */
  }

  BX_NEXT_INSTR(i);
}

// BF162HF8

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVT2BF162HF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister src1 = BX_READ_AVX_REG(i->src1()), src2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL();
  unsigned num_elements_from_source = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVT2BF162HF8S_Vf8HdqWph_Kmask);

  Bit64u opmask = i->opmask() ? BX_READ_OPMASK(i->opmask()) : ~Bit64u(0);

  // first half of the elements come from src2, second half from src1;
  // masked out elements are not converted, the masked write skips them
  Bit64u mask2 = opmask, mask1 = opmask >> num_elements_from_source;

  for (unsigned n=0; n < num_elements_from_source; n++, mask2 >>= 1, mask1 >>= 1) {
    if (mask2 & 0x1)
      result.vmmubyte(n) = convert_ne_bf16_to_hf8(src2.vmm16u(n), saturate);
    if (mask1 & 0x1)
      result.vmmubyte(n + num_elements_from_source) = convert_ne_bf16_to_hf8(src1.vmm16u(n), saturate);
  }

  avx512_write_regb_masked(i, &result, len, opmask);
  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVTBF162HF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister op = BX_READ_AVX_REG(i->src()), res = BX_READ_AVX_REG(i->dst());
  Bit32u opmask = i->opmask() ? BX_READ_32BIT_OPMASK(i->opmask()) : (Bit32u) -1;
  unsigned len = i->getVL();
  unsigned num_elements = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVTBF162HF8S_Vf8HdqWph_Kmask);

  for (unsigned n=0, tmp_mask = opmask; n < num_elements; n++, tmp_mask >>= 1) {
    if (tmp_mask & 0x1)
      res.vmmubyte(n) = convert_ne_bf16_to_hf8(op.vmm16u(n), saturate);
    else if (i->isZeroMasking())
      res.vmmubyte(n) = 0;
  }

  if (len == BX_VL128) {
    BX_WRITE_XMM_REG_LO_QWORD_CLEAR_HIGH(i->dst(), res.vmm64u(0));
  } else {
    BX_WRITE_AVX_REGZ(i->dst(), res, len >> 1); /* write half vector */
  }

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVTBIASBF162HF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2()), res = BX_READ_AVX_REG(i->dst());
  Bit32u opmask = i->opmask() ? BX_READ_32BIT_OPMASK(i->opmask()) : (Bit32u) -1;
  unsigned len = i->getVL();
  unsigned num_elements = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVTBIASBF162HF8S_Vf8HdqWph_Kmask);

  for (unsigned n=0, tmp_mask = opmask; n < num_elements; n++, tmp_mask >>= 1) {
    if (tmp_mask & 0x1)
      res.vmmubyte(n) = convert_truncate_bf16_to_hf8_bias(op2.vmm16u(n), op1.vmm16u(n) & 0xFF, saturate);
    else if (i->isZeroMasking())
      res.vmmubyte(n) = 0;
  }

  if (len == BX_VL128) {
    BX_WRITE_XMM_REG_LO_QWORD_CLEAR_HIGH(i->dst(), res.vmm64u(0));
  } else {
    BX_WRITE_AVX_REGZ(i->dst(), res, len >> 1); /* write half vector */
  }

  BX_NEXT_INSTR(i);
}

// BF16 to UF8 converts, UF8 being the unsigned E5M3 block scale format.
// The source sign is dropped, the rounding mode is always RNE and there is no
// bias-rounding form, so these two are all there is.

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVT2BF162UF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister src1 = BX_READ_AVX_REG(i->src1()), src2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL();
  unsigned num_elements_from_source = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVT2BF162UF8S_Vf8HdqWph_Kmask);

  Bit64u opmask = i->opmask() ? BX_READ_OPMASK(i->opmask()) : ~Bit64u(0);

  // first half of the elements come from src2, second half from src1;
  // masked out elements are not converted, the masked write skips them
  Bit64u mask2 = opmask, mask1 = opmask >> num_elements_from_source;

  for (unsigned n=0; n < num_elements_from_source; n++, mask2 >>= 1, mask1 >>= 1) {
    if (mask2 & 0x1)
      result.vmmubyte(n) = convert_ne_bf16_to_uf8(src2.vmm16u(n), saturate);
    if (mask1 & 0x1)
      result.vmmubyte(n + num_elements_from_source) = convert_ne_bf16_to_uf8(src1.vmm16u(n), saturate);
  }

  avx512_write_regb_masked(i, &result, len, opmask);
  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VCVTBF162UF8_Vf8HdqWphR(bxInstruction_c *i)
{
  BxPackedAvxRegister op = BX_READ_AVX_REG(i->src()), res = BX_READ_AVX_REG(i->dst());
  Bit32u opmask = i->opmask() ? BX_READ_32BIT_OPMASK(i->opmask()) : (Bit32u) -1;
  unsigned len = i->getVL();
  unsigned num_elements = WORD_ELEMENTS(len);
  bool saturate = (i->getIaOpcode() == BX_IA_EVEX_VCVTBF162UF8S_Vf8HdqWph_Kmask);

  for (unsigned n=0, tmp_mask = opmask; n < num_elements; n++, tmp_mask >>= 1) {
    if (tmp_mask & 0x1)
      res.vmmubyte(n) = convert_ne_bf16_to_uf8(op.vmm16u(n), saturate);
    else if (i->isZeroMasking())
      res.vmmubyte(n) = 0;
  }

  if (len == BX_VL128) {
    BX_WRITE_XMM_REG_LO_QWORD_CLEAR_HIGH(i->dst(), res.vmm64u(0));
  } else {
    BX_WRITE_AVX_REGZ(i->dst(), res, len >> 1); /* write half vector */
  }

  BX_NEXT_INSTR(i);
}

// FP16/BF16 to INT4 and to FP4 E2M1 converts. Both groups pack two 4-bit
// elements per byte and share the same two shapes, so the handlers below are
// generated from the same pair of macros, named after the packing and not after
// the destination format. The result is always saturated, the rounding mode is
// always RNE, MXCSR is not consulted and not updated, masking is not supported.
//
// The single source form writes a quarter of a vector, the two source form
// writes a half.

#define AVX10_3_CVT16_PACK4(HANDLER, func)                                                      \
  void BX_CPP_AttrRegparmN(1) BX_CPU_C:: HANDLER (bxInstruction_c *i)                           \
  {                                                                                             \
    BxPackedAvxRegister op = BX_READ_AVX_REG(i->src());                                         \
    BxPackedXmmRegister result;                                                                 \
    unsigned len = i->getVL();                                                                  \
                                                                                                \
    result.clear();                                                                             \
    for (unsigned n=0; n < WORD_ELEMENTS(len); n+=2) {                                          \
      result.xmmubyte(n >> 1) = func(op.vmm16u(n)) | (func(op.vmm16u(n+1)) << 4);               \
    }                                                                                           \
                                                                                                \
    BX_WRITE_XMM_REG_CLEAR_HIGH(i->dst(), result); /* write quarter vector */                   \
    BX_NEXT_INSTR(i);                                                                           \
  }

// NaN is converted to zero by the INT4 converts, the block scale carries it
AVX10_3_CVT16_PACK4(VCVTPH2SNS_VdqWphR, convert_ne_fp16_to_int4)
AVX10_3_CVT16_PACK4(VCVTPH2UNS_VdqWphR, convert_ne_fp16_to_uint4)
AVX10_3_CVT16_PACK4(VCVTBF162SNS_VdqWphR, convert_ne_bf16_to_int4)
AVX10_3_CVT16_PACK4(VCVTBF162UNS_VdqWphR, convert_ne_bf16_to_uint4)

// NaN is converted to the -0 encoding by the FP4 converts, FP4 E2M1 uses it as
// its NaN sentinel because the format has no NaN of its own
AVX10_3_CVT16_PACK4(VCVTPH2BF4S_VdqWphR, convert_ne_fp16_to_bf4)
AVX10_3_CVT16_PACK4(VCVTBF162BF4S_VdqWphR, convert_ne_bf16_to_bf4)

// first half of the elements come from src2, second half from src1
#define AVX10_3_CVT2_16_PACK4(HANDLER, func)                                                    \
  void BX_CPP_AttrRegparmN(1) BX_CPU_C:: HANDLER (bxInstruction_c *i)                           \
  {                                                                                             \
    BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2());     \
    BxPackedYmmRegister result;                                                                 \
    unsigned len = i->getVL();                                                                  \
    unsigned half = WORD_ELEMENTS(len) >> 1; /* result bytes from each source */                \
                                                                                                \
    result.clear();                                                                             \
    for (unsigned n=0; n < half; n++) {                                                         \
      result.ymmubyte(n)      = func(op2.vmm16u(2*n)) | (func(op2.vmm16u(2*n+1)) << 4);         \
      result.ymmubyte(n+half) = func(op1.vmm16u(2*n)) | (func(op1.vmm16u(2*n+1)) << 4);         \
    }                                                                                           \
                                                                                                \
    BX_WRITE_YMM_REGZ(i->dst(), result); /* write half vector */                                \
    BX_NEXT_INSTR(i);                                                                           \
  }

AVX10_3_CVT2_16_PACK4(VCVT2PH2SNS_VdqHphWphR, convert_ne_fp16_to_int4)
AVX10_3_CVT2_16_PACK4(VCVT2PH2UNS_VdqHphWphR, convert_ne_fp16_to_uint4)
AVX10_3_CVT2_16_PACK4(VCVT2BF162SNS_VdqHphWphR, convert_ne_bf16_to_int4)
AVX10_3_CVT2_16_PACK4(VCVT2BF162UNS_VdqHphWphR, convert_ne_bf16_to_uint4)

AVX10_3_CVT2_16_PACK4(VCVT2PH2BF4S_VdqHphWphR, convert_ne_fp16_to_bf4)
AVX10_3_CVT2_16_PACK4(VCVT2BF162BF4S_VdqHphWphR, convert_ne_bf16_to_bf4)

// The biased FP4 converts take the bias byte from the low byte of the matching
// element of src1 and the value to convert from src2, exactly as the biased FP8
// converts do, and truncate instead of rounding to nearest.

#define AVX10_3_CVTBIAS16_PACK4(HANDLER, func)                                                  \
  void BX_CPP_AttrRegparmN(1) BX_CPU_C:: HANDLER (bxInstruction_c *i)                           \
  {                                                                                             \
    BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2());     \
    BxPackedXmmRegister result;                                                                 \
    unsigned len = i->getVL();                                                                  \
                                                                                                \
    result.clear();                                                                             \
    for (unsigned n=0; n < WORD_ELEMENTS(len); n+=2) {                                          \
      result.xmmubyte(n >> 1) =  func(op2.vmm16u(n),   op1.vmm16u(n)   & 0xFF) |                \
                                (func(op2.vmm16u(n+1), op1.vmm16u(n+1) & 0xFF) << 4);           \
    }                                                                                           \
                                                                                                \
    BX_WRITE_XMM_REG_CLEAR_HIGH(i->dst(), result); /* write quarter vector */                   \
    BX_NEXT_INSTR(i);                                                                           \
  }

AVX10_3_CVTBIAS16_PACK4(VCVTBIASPH2BF4S_VdqHphWphR, convert_truncate_fp16_to_bf4_bias)
AVX10_3_CVTBIAS16_PACK4(VCVTBIASBF162BF4S_VdqHphWphR, convert_truncate_bf16_to_bf4_bias)

#endif
