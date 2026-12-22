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
// fp8.cc
//
// Conversions between FP16/FP32 and the OCP 8/6/4-bit floating point
// formats (E5M2/BF8, E4M3/HF8, E3M2/BF6, E2M3/HF6, E2M1/BF4). Declarations
// and the trivial bit-field accessors live in fp8.h; this file has the
// actual conversion logic.
//
/////////////////////////////////////////////////////////////////////////

#include "softfloat3e/include/softfloat.h"
#include "bf16.h"
#include "fp8.h"

/*----------------------------------------------------------------------------
 * BF8 (E5M2)
 *----------------------------------------------------------------------------*/

float16 convert_bf8_to_fp16(float_bf8 op)
{
  return Bit16u(op) << 8;
}

// Renormalize a confirmed-nonzero FP16 denormal significand into a virtual
// (exponent, 10-bit fraction) pair, so the exponent-rebias-and-round logic
// in the conversion functions below can treat it uniformly with a normal
// FP16 input (BF8's denormal range overlaps FP16's, unlike HF8's, so this
// case is reachable and must be handled exactly, not just flushed to zero).
// Mirrors softfloat_normSubnormalF16Sig(). Only call this when the input is
// actually a denormal (exp == 0 && sig != 0); it does nothing else.
struct bf8_fp16_denorm_t { int exp; int frac; };

static bf8_fp16_denorm_t bf8_renormalize_fp16_denormal(Bit16u sigA)
{
  int shiftDist = 0;
  Bit16u mant = sigA;
  while (! (mant & 0x400)) {
    mant <<= 1;
    shiftDist++;
  }

  bf8_fp16_denorm_t result;
  result.frac = mant & 0x3FF;
  result.exp  = 1 - shiftDist; // (-14 - shiftDist) + 15
  return result;
}

// Convert half precision floating point number (fp16) to E5M2 BF8 number
// using bias rounding: add an 8-bit unsigned BIAS number to the renormalized
// mantissa and then truncate (no rounding) to the 2-bit E5M2 mantissa.
//
// Infinity is preserved for the non-saturated versions. NaN at input is propagated as QNaN.
// If the result is infinity or too big to be represented, then for the saturated version, E5M2_MAX is returned,
// for the non-saturated versions, infinity is returned.
//
// DAZ is not obeyed and always assumed DAZ==0. FTZ is not obeyed and always assumed FTZ==0.
// All MXCSR mask bits DM, IM, OM, PM, UM are implicitly set.

float_bf8 convert_truncate_fp16_to_bf8_bias(float16 a, Bit8u bias, bool saturate_overflow)
{
  int signA   = f16_sign(a);
  Bit8s expA  = f16_exp(a);
  Bit16u sigA = f16_fraction(a);

  if (expA == 0x1F) {
    if (! sigA) {
      // a is infinity
      if (saturate_overflow)
        return pack_float_bf8(signA, 0x1E, 0x3); // max signif value
      else
        return (float_bf8) (a >> 8);              // keep infinity
    }

    return (float_bf8) ((a >> 8) | 0x02); // make it QNaN
  }

  int e_n = expA, m_n = sigA;
  if (! expA) {
    if (! sigA) return pack_float_bf8(signA, 0, 0); // zero
    bf8_fp16_denorm_t n = bf8_renormalize_fp16_denormal(sigA);
    e_n = n.exp;
    m_n = n.frac;
  }

  // The bias always acts on the eight mantissa bits immediately below the two
  // bits BF8 keeps, which sit at [9:8] of the FP16 mantissa. A result that
  // underflows into the BF8 denormal range is therefore shifted down into that
  // same grid first, with the implicit one shifted in and the exponent pinned
  // to zero, and only then is the bias added. When the shift exceeds the width
  // of the (J-bit + mantissa) field the significand is gone and only the bias
  // is left, which on its own cannot reach the smallest denormal.
  int e_o = e_n, m_b = m_n;

  if (e_n <= 0) {
    int shift = 1 - e_n;
    e_o = 0;
    m_b = (shift <= 11) ? ((0x400 | m_b) >> shift) : 0;
  }

  m_b += bias;
  e_o += (m_b >> 10); // carry out of the aligned mantissa

  if (e_o >= 0x1F) {
    if (saturate_overflow) return pack_float_bf8(signA, 0x1E, 0x3);
    else                   return pack_float_bf8(signA, 0x1F, 0x0);
  }

  return pack_float_bf8(signA, e_o & 0x1F, (m_b >> 8) & 0x3);
}

// convert half precision floating point number (fp16) to E5M2 BF8 number,
// using round-to-nearest-even (RNE) - independent from the bias/SR path
// above since RNE's tie-breaking rounding step differs from SR's plain
// truncation.
float_bf8 convert_ne_fp16_to_bf8(float16 a, bool saturate_overflow)
{
  int signA   = f16_sign(a);
  Bit8s expA  = f16_exp(a);
  Bit16u sigA = f16_fraction(a);

  if (expA == 0x1F) {
    if (! sigA) {
      if (saturate_overflow)
        return pack_float_bf8(signA, 0x1E, 0x3);
      else
        return (float_bf8) (a >> 8);
    }

    return (float_bf8) ((a >> 8) | 0x02);
  }

  int e_n = expA, m_n = sigA;
  if (! expA) {
    if (! sigA) return pack_float_bf8(signA, 0, 0); // zero
    bf8_fp16_denorm_t n = bf8_renormalize_fp16_denormal(sigA);
    e_n = n.exp;
    m_n = n.frac;
  }

  if (e_n >= 31) {
    if (saturate_overflow) return pack_float_bf8(signA, 0x1E, 0x3);
    else                   return pack_float_bf8(signA, 0x1F, 0x0);
  }

  int e_o, m_o;
  if (e_n <= 0) {
    e_o = m_o = 0;
    if ((9 - e_n) <= 11) {
      int shift = 9 - e_n;
      int mant_u = m_n | 0x400;
      m_o = mant_u >> shift;
      int lowmant = mant_u & ((1 << shift) - 1);
      int halfway = 1 << (shift - 1);
      if (lowmant > halfway || (lowmant == halfway && (m_o & 1))) {
        m_o++;
        if ((m_o & 0x3) == 0) e_o++;
      }
    }
  }
  else {
    e_o = e_n;
    m_o = m_n >> 8;
    int lowmant = m_n & 0xFF;
    if (lowmant > 0x80 || (lowmant == 0x80 && (m_o & 1))) {
      if (! (saturate_overflow && e_o == 0x1E && m_o == 0x3)) {
        m_o++;
        if ((m_o & 0x3) == 0) e_o++;
      }
    }
    if (e_o >= 0x1F) {
      if (saturate_overflow) return pack_float_bf8(signA, 0x1E, 0x3);
      else                   return pack_float_bf8(signA, 0x1F, 0x0);
    }
  }

  return pack_float_bf8(signA, e_o & 0x1F, m_o & 0x3);
}

// Convert single precision floating point number (fp32) to E5M2 BF8 number
// using round-to-nearest-even (RNE) - the only rounding mode FP32->E5M2
// supports (round-to-odd applies to E4M3/HF8 only, per spec Section 9.2).
float_bf8 convert_ne_fp32_to_bf8(float32 a, bool saturate_overflow)
{
  bool sign   = f32_sign(a);
  Bit16s expA = f32_exp(a);
  Bit32u sigA = f32_fraction(a);

  if (expA == 0xFF) { // Inf or NaN
    if (saturate_overflow) {
      if (! sigA) return pack_float_bf8(sign, 0x1E, 0x3); // clamp to max_normal
      return pack_float_bf8(sign, 0x1F, 0x2 | ((sigA >> 21) & 0x1));
    }
    return pack_float_bf8(sign, 0x1F, sigA ? (0x2 | ((sigA >> 21) & 0x1)) : 0x0);
  }
  if (! expA) return pack_float_bf8(sign, 0, 0); // zero or denormal

  int newexp = int(expA) - 127 + 15;

  if (newexp >= 31) { // overflow
    if (saturate_overflow) return pack_float_bf8(sign, 0x1E, 0x3);
    else                   return pack_float_bf8(sign, 0x1F, 0x0);
  }

  int e_o = 0, m_o = 0;
  if (newexp <= 0) { // underflow -> subnormal or zero
    if ((22 - newexp) <= 24) {
      Bit32u mant = sigA | 0x800000;
      int shift = 22 - newexp;
      m_o = mant >> shift;
      Bit32u lowmant = mant & ((Bit32u(1) << shift) - 1);
      Bit32u halfway = Bit32u(1) << (shift - 1);
      if (lowmant > halfway || (lowmant == halfway && (m_o & 0x1))) {
        m_o++;
        if ((m_o & 0x3) == 0) e_o++;
      }
    }
  }
  else { // normal
    e_o = newexp;
    m_o = sigA >> 21;
    if (sigA & 0x100000) {
      if (((sigA & 0x1FFFFF) > 0x100000) || (m_o & 0x1)) {
        if (! (saturate_overflow && e_o == 0x1E && m_o == 0x3)) {
          m_o++;
          if ((m_o & 0x3) == 0) e_o++;
        }
      }
    }
  }

  return pack_float_bf8(sign, e_o & 0x1F, m_o & 0x3);
}

// Convert single precision floating point number (fp32) to E5M2 BF8 number
// using bias rounding (see convert_truncate_fp16_to_bf8_bias above for the
// general bias-rounding rationale). The bias operand covers the full 21-bit
// truncated mantissa range (23 source bits - 2 target bits).
float_bf8 convert_truncate_fp32_to_bf8_bias(float32 a, Bit32u bias, bool saturate_overflow)
{
  bool sign   = f32_sign(a);
  Bit16s expA = f32_exp(a);
  Bit32u sigA = f32_fraction(a);

  if (expA == 0xFF) { // Inf or NaN
    if (saturate_overflow) {
      if (! sigA) return pack_float_bf8(sign, 0x1E, 0x3);
      return pack_float_bf8(sign, 0x1F, 0x2 | ((sigA >> 21) & 0x1));
    }
    return pack_float_bf8(sign, 0x1F, sigA ? (0x2 | ((sigA >> 21) & 0x1)) : 0x0);
  }
  if (! expA) return pack_float_bf8(sign, 0, 0); // zero or denormal

  Bit32u e_b = expA;
  Bit32u m_b = sigA + (bias & 0x1FFFFF);
  if (m_b & 0xFF800000) e_b++; // carry out of the 23-bit mantissa
  m_b &= 0x7FFFFF;

  int newexp = int(e_b) - 127 + 15;

  if (newexp >= 31) {
    if (saturate_overflow) return pack_float_bf8(sign, 0x1E, 0x3);
    else                   return pack_float_bf8(sign, 0x1F, 0x0);
  }

  int e_o = 0, m_o = 0;
  if (newexp <= 0) { // underflow into the BF8 denormal range or to zero
    if ((22 - newexp) <= 24) {
      Bit32u mant = m_b | 0x800000;
      m_o = mant >> (22 - newexp);
    }
  }
  else {
    e_o = newexp;
    m_o = m_b >> 21;
  }

  return pack_float_bf8(sign, e_o & 0x1F, m_o & 0x3);
}

// Convert E5M2 BF8 number to single precision floating point value (fp32).
// All BF8 encodings map precisely to FP32; no rounding is needed.
float32 convert_bf8_to_fp32(float_bf8 a)
{
  int sign = bf8_sign(a);
  int exp  = bf8_exp(a);
  int frac = bf8_signif(a);

  if (exp == 0x1F) { // Inf or NaN
    int m_o = frac ? ((frac | 0x2) << 21) : 0; // set qBit (bit 22 of FP32 mantissa)
    return packToF32UI(sign, 0xFF, m_o);
  }

  if (! exp) {
    if (! frac) return packToF32UI(sign, 0, 0); // zero
    if (frac == 0x1) return packToF32UI(sign, 127 - 16, 0); // 0.01 x 2^-14 = 1.0 x 2^-16
    return packToF32UI(sign, 127 - 15, (frac & 0x1) << 22); // 0.1x x 2^-14
  }

  // normal
  int e_o = exp + (127 - 15);
  int m_o = frac << 21;
  return packToF32UI(sign, e_o, m_o);
}

// Convert E5M2 BF8 number to bfloat16 (BF16) value.
// BF16 is the upper half of FP32: same exponent field and the top 7 bits of the
// significand, which is exactly where every BF8 encoding lands when widened to
// FP32, so the FP32 conversion above can be reused for all encodings. NaN keeps
// its payload, same as the FP8 to FP32 widening does.
bfloat16 convert_bf8_to_bfloat16(float_bf8 a)
{
  return (bfloat16) (convert_bf8_to_fp32(a) >> 16);
}

// Convert bfloat16 (BF16) number to E5M2 BF8 number, RNE rounding.
// BF16 is the upper half of FP32, so widening it is exact and the FP32
// converter then rounds the very same 7-bit significand: the FP32 path can be
// reused as is. BF16 denormals lie far below the smallest BF8 denormal and
// underflow to +-0 there, which is what a dedicated BF16 conversion would do.
float_bf8 convert_ne_bf16_to_bf8(bfloat16 a, bool saturate_overflow)
{
  return convert_ne_fp32_to_bf8(((float32) a) << 16, saturate_overflow);
}

// Convert bfloat16 (BF16) number to E5M2 BF8 number using bias rounding: the
// bias byte is added to the sub-mantissa bits of the source and the result is
// then truncated. The bias is not aligned to BF16's own 7-bit mantissa but to
// a 10-bit one, as if the source significand had been left-justified into the
// FP16 mantissa field first, so the bias byte covers exactly the 8 bits BF8
// does not keep - the same alignment the FP16 source form of the instruction
// uses. Denormal results are truncated, there is no rounding up.
float_bf8 convert_truncate_bf16_to_bf8_bias(bfloat16 a, Bit8u bias, bool saturate_overflow)
{
  int signA = bf16_sign(a);
  int expA  = bf16_exp(a);
  int sigA  = bf16_fraction(a);

  if (expA == 0xFF) {
    if (! sigA) {
      // a is infinity
      if (saturate_overflow)
        return pack_float_bf8(signA, 0x1E, 0x3); // max signif value
      else
        return pack_float_bf8(signA, 0x1F, 0x0); // keep infinity
    }

    return pack_float_bf8(signA, 0x1F, 0x2 | ((sigA >> 5) & 0x1)); // make it QNaN
  }

  // Every BF16 zero or denormal lies far below the smallest BF8 denormal, so
  // the result is exactly zero regardless of the bias.
  if (! expA) return pack_float_bf8(signA, 0, 0);

  int newexp = expA - bf16_to_bf8_exp_rebias;

  if (newexp >= 31) {
    if (saturate_overflow) return pack_float_bf8(signA, 0x1E, 0x3);
    else                   return pack_float_bf8(signA, 0x1F, 0x0);
  }

  // Align the significand so that the two bits BF8 keeps sit at [9:8] and the
  // eight bits the bias covers sit right below them, at [7:0]. A denormal
  // result is shifted down into that same grid, with the implicit one shifted
  // in and the exponent pinned to zero, so that the bias always acts on the
  // eight bits immediately below the result's own mantissa. When the shift
  // exceeds the width of the (J-bit + mantissa) field the significand is gone
  // and only the bias is left, which on its own cannot reach the smallest
  // denormal.
  int e_o = newexp, m_b = sigA << 3;

  if (newexp <= 0) {
    int shift = 1 - newexp;
    e_o = 0;
    m_b = (shift <= 11) ? ((0x400 | m_b) >> shift) : 0;
  }

  m_b += bias;
  e_o += (m_b >> 10); // carry out of the aligned mantissa

  if (e_o >= 31) {
    if (saturate_overflow) return pack_float_bf8(signA, 0x1E, 0x3);
    else                   return pack_float_bf8(signA, 0x1F, 0x0);
  }

  return pack_float_bf8(signA, e_o & 0x1F, (m_b >> 8) & 0x3);
}

// Convert packed FP8 E5M2 to FP6 E3M2, RNE rounding with saturation.
float_bf6 convert_bf8_to_bf6(float_bf8 a)
{
  int sign = bf8_sign(a);
  int exp  = bf8_exp(a);
  int frac = bf8_signif(a);
  int exp_rebias = BX_BF8_BIAS - BX_BF6_BIAS; // 15 - 3
  int new_exp = exp - exp_rebias;

  if (exp == 0x1F) return pack_float_bf6(sign, 0x7, 0x3); // NaN/Inf -> clamp to FP6 max
  if (exp > (exp_rebias + 7) || (exp == (exp_rebias + 7) && frac > 0x3))
    return pack_float_bf6(sign, 0x7, 0x3); // overflow -> clamp
  if (! exp) return pack_float_bf6(sign, 0, 0); // all E5M2 subnormals lie below the smallest FP6 E3M2 subnormal

  int e_o = 0, m_o = 0;
  if (new_exp <= 0) { // underflow -> subnormal FP6 or zero
    if ((1 - new_exp) <= 3) {
      int mant = frac | 0x4;
      int shift = 1 - new_exp;
      m_o = mant >> shift;
      int lowmant = mant & ((1 << shift) - 1);
      int halfway = 1 << (shift - 1);
      if (lowmant > halfway || (lowmant == halfway && (m_o & 0x1))) {
        m_o++;
        if ((m_o & 0x3) == 0) e_o++;
      }
    }
  }
  else { // normal: direct rebias (mantissa same width)
    e_o = exp - exp_rebias;
    m_o = frac;
  }

  return pack_float_bf6(sign, e_o, m_o);
}

// Convert packed FP8 E5M2 to FP4 E2M1, RNE rounding with saturation.
float_bf4 convert_bf8_to_bf4(float_bf8 a)
{
  int sign = bf8_sign(a);
  int exp  = bf8_exp(a);
  int frac = bf8_signif(a);
  int exp_rebias = BX_BF8_BIAS - BX_BF4_BIAS; // 15 - 1
  int new_exp = exp - exp_rebias;

  if (exp == 0x1F) {
    if (frac != 0) return pack_float_bf4(1, 0, 0);
    return pack_float_bf4(sign, 0x3, 0x1); // Inf -> clamp to FP4 max
  }
  if (exp > (exp_rebias + 3) || (exp == (exp_rebias + 3) && frac > 0x2))
    return pack_float_bf4(sign, 0x3, 0x1); // overflow -> clamp
  if (! exp && ! frac) return pack_float_bf4(sign, 0, 0); // zero

  int e_o = 0, m_o = 0;
  if (new_exp <= 0) { // underflow -> subnormal or zero
    if ((2 - new_exp) <= 3) {
      int mant = frac | 0x4; // restore hidden bit
      int shift = 2 - new_exp;
      m_o = mant >> shift;
      int lowmant = mant & ((1 << shift) - 1);
      int halfway = 1 << (shift - 1);
      if (lowmant > halfway || (lowmant == halfway && (m_o & 0x1))) {
        m_o++;
        if ((m_o & 0x1) == 0) e_o++; // FP4 mantissa is 1-bit
      }
    }
  }
  else { // normal: direct rebias + truncate
    int fixup = (frac >> 1) & 0x1;
    int rnex = a + fixup;
    e_o = bf8_exp(rnex) - exp_rebias;
    m_o = bf8_signif(rnex) >> 1;
  }

  return pack_float_bf4(sign, e_o, m_o);
}

/*----------------------------------------------------------------------------
 * HF8 (E4M3)
 *----------------------------------------------------------------------------*/

// convert E4M3 HF8 number to half precision floating point value (fp16)
float16 convert_hf8_to_fp16(float_hf8 a)
{
  int sign = hf8_sign(a);
  int exp = hf8_exp(a);
  int signif = hf8_signif(a);

  int exp_norm = exp + fp16_to_hf8_exp_rebias;

  if (! exp && signif) {
    // convert denormal into a normal fp16 number
    int lzcnt = (signif > 0x1) ? 1 : 2;
        lzcnt = (signif > 0x3) ? 0 : lzcnt;
    exp_norm -= lzcnt;
    signif = (signif << (lzcnt + 1)) & 0x07;
  }
  else if ((exp|signif) == 0) {
    exp_norm = 0;
  }
  else if (exp == 0xf && signif == 0x7) {
    exp_norm = 0x1f; // NaN, infinity
  }

  float16 z = (exp_norm << 10) | (signif << 7) | (sign << 15);
  return z;
}

// Convert half precision floating point number (fp16) to E4M3 HF8 number
// using bias rounding: add an 8-bit unsigned BIAS number to the eight
// mantissa bits sitting right below the 3-bit E4M3 mantissa and then
// truncate. Bias rounding is not a rounding mode selectable via a mode
// operand - it is a distinct operation that takes the bias as an explicit
// per-element operand.
//
// Infinity is preserved for the non-saturated versions. NaN at input is propagated as QNaN.
// If the result is infinity or too big to be represented, then for the saturated version, E4M3_MAX is returned,
// for the non-saturated versions, NaN is returned.
//
// DAZ is not obeyed and always assumed DAZ==0. FTZ is not obeyed and always assumed FTZ==0.
// All MXCSR mask bits DM, IM, OM, PM, UM are implicitly set.

float_hf8 convert_truncate_fp16_to_hf8_bias(float16 a, Bit8u bias, bool saturate_overflow)
{
  int aSign   = f16_sign(a);
  Bit8s aExp  = f16_exp(a);
  Bit16u aSig = f16_fraction(a);

  if (aExp == 0x1F) {
    if (! aSig) {
      // a is infinity: NaN/Inf = s.1111.111, or saturate to E4M3_MAX = s.1111.110
      return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);
    }

    return pack_float_hf8(aSign, 0xF, 0x7);
  }

  if (! (aExp | aSig)) return pack_float_hf8(aSign, 0, 0); // zero

  // An FP16 denormal has the same exponent as the smallest FP16 normal but no
  // implicit one. It lies below the smallest E4M3 denormal, yet the bias can
  // still carry it up to one, so it goes through the same path with the
  // implicit one left out (matching Intel SDE).
  int jbit = aExp ? 0x800 : 0;
  int newexp = (aExp ? aExp : 1) - fp16_to_hf8_exp_rebias;

  if (newexp >= 16) {
    return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);
  }

  // The three bits HF8 keeps are aligned to [10:8] and the bias covers the
  // eight bits below them, see convert_truncate_fp16_to_bf8_bias().
  int e_o = newexp, m_b = aSig << 1;

  if (newexp <= 0) {
    int shift = 1 - newexp;
    e_o = 0;
    m_b = (shift <= 12) ? ((jbit | m_b) >> shift) : 0;
  }

  m_b += bias;
  e_o += (m_b >> 11); // carry out of the aligned mantissa

  if (e_o >= 16) {
    return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);
  }

  int signif = (m_b >> 8) & 0x7;
  if (saturate_overflow && e_o == 0xF && signif == 0x7)
    signif = 0x6;

  return pack_float_hf8(aSign, e_o & 0xF, signif);
}

// Convert half precision floating point number (fp16) to E4M3 HF8 number
float_hf8 convert_ne_fp16_to_hf8(float16 a, bool saturate_overflow)
{
  int aSign   = f16_sign(a);
  Bit8s aExp  = f16_exp(a);
  Bit16u aSig = f16_fraction(a);

  int signif, exp;

  if (aExp == 0x1F) {
    if (! aSig)
      return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);

    return pack_float_hf8(aSign, 0xF, 0x7);
  }

  // overflow -> make in HF8 NaN/Inf = s.1111.111
  // or saturate to E4M3_MAX = s.1111.110
  if (aExp > (fp16_to_hf8_exp_rebias + 15) || (aExp == (fp16_to_hf8_exp_rebias + 15) && aSig > 0x0340)) {
    return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);
  }

  // handle zero
  if (! aExp && !aSig) {
    return pack_float_hf8(aSign, 0, 0);
  }

  // underflow
  if (aExp <= fp16_to_hf8_exp_rebias) {
    signif = aSig | 0x0400;
    signif = signif >> (fp16_to_hf8_exp_rebias + 1 - aExp);
    int shiftOutSticky = ((aSig & 0x7f) + 0x7f) >> 7;
    signif |= shiftOutSticky;
    signif += 0x003f + ((signif >> 7) & 0x1);
    exp = signif >> 10; // exp=1 in case of round overflow
    signif = (signif >> 7) & 0x7; // truncate and ignore carry
    return pack_float_hf8(aSign, exp, signif);
  }

  // normal
  int fixup = (aSig >> 7) & 0x1;
  int roundA = a + 0x003f + fixup;
  exp = f16_exp((float16) roundA);
  exp -= fp16_to_hf8_exp_rebias;
  signif = f16_fraction((float16) roundA);
  signif >>= 7;
  return pack_float_hf8(aSign, exp, signif);
}

// Convert single precision floating point number (fp32) to E4M3 HF8 number
// using either RNE or round-to-odd (RTO); rounding is a real softfloat
// rounding-mode constant (softfloat_round_near_even or softfloat_round_odd -
// the only two rounding modes FP32->E4M3 supports outside of bias rounding).
float_hf8 convert_fp32_to_hf8(float32 a, bool saturate_overflow, unsigned rounding)
{
  bool sign   = f32_sign(a);
  Bit16s expA = f32_exp(a);
  Bit32u sigA = f32_fraction(a);

  if (expA == 0xFF) { // Inf or NaN
    if (saturate_overflow && ! sigA) return pack_float_hf8(sign, 0xF, 0x6); // clamp to max_normal
    return pack_float_hf8(sign, 0xF, 0x7);
  }
  if (! expA) return pack_float_hf8(sign, 0, 0); // zero or denormal

  int newexp = int(expA) - 127 + 7;
  int e_o = 0, m_o = 0;

  if (newexp >= 16)
    return pack_float_hf8(sign, 0xF, 0x7 - saturate_overflow); // overflow

  if (rounding == softfloat_round_near_even) {
    if (newexp <= 0) { // underflow
      if ((21 - newexp) <= 24) {
        Bit32u mant = sigA | 0x800000;
        int shift = 21 - newexp;
        m_o = mant >> shift;
        Bit32u lowmant = mant & ((Bit32u(1) << shift) - 1);
        Bit32u halfway = Bit32u(1) << (shift - 1);
        if (lowmant > halfway || (lowmant == halfway && (m_o & 0x1))) {
          m_o++;
          if ((m_o & 0x7) == 0) e_o++;
        }
      }
    }
    else { // normal
      e_o = newexp;
      m_o = sigA >> 20;
      if (saturate_overflow && e_o == 0xF && m_o == 0x7) m_o = 0x6;
      if (sigA & 0x80000) {
        if (((sigA & 0xFFFFF) > 0x80000) || (m_o & 0x1)) {
          bool clamp_sat = saturate_overflow && e_o == 0xF && m_o == 0x6;
          bool clamp_nan = (! saturate_overflow) && e_o == 0xF && m_o == 0x7;
          if (! (clamp_sat || clamp_nan)) {
            m_o++;
            if ((m_o & 0x7) == 0) e_o++;
          }
        }
      }
    }
  }
  else { // softfloat_round_odd
    if (newexp <= 0) {
      if ((21 - newexp) <= 24) {
        // FP32 normal, magnitude in E4M3 subnormal range (shift <= 24).
        // J-bit at or above bit 0 of the E4M3 mantissa field; sticky bit
        // propagates any nonzero residual under RTO.
        Bit32u mant = sigA | 0x800000;
        int shift = 21 - newexp;
        m_o = mant >> shift;
        m_o |= (mant & ((Bit32u(1) << shift) - 1)) ? 1 : 0;
      }
      else {
        // FP32 normal with magnitude < 2^-10 (shift > 24): J-bit falls
        // below bit 0 of the E4M3 subnormal mantissa field.
        m_o = 1;
      }
    }
    else {
      e_o = newexp;
      m_o = sigA >> 20;
      m_o |= (sigA & 0xFFFFF) ? 1 : 0;
      if (saturate_overflow && e_o == 0xF && m_o == 0x7) m_o = 0x6; // clamp NaN->max_normal
    }
  }

  return pack_float_hf8(sign, e_o & 0xF, m_o & 0x7);
}

// Convert single precision floating point number (fp32) to E4M3 HF8 number
// using bias rounding. The bias operand covers the full 20-bit truncated
// mantissa range (23 source bits - 3 target bits). Underflow into the HF8
// denormal range shifts the biased mantissa into place and truncates (no
// rounding), mirroring convert_truncate_fp32_to_bf8_bias's E5M2 underflow
// branch - the spec PDF's own Section 16.1 pseudocode text omits this
// computation for E4M3 (unlike every other branch, including E5M2's BIAS
// branch and E4M3's own RNE/RTO branches, which all compute it), but that
// omission does not match real hardware: cross-checked against Intel SDE's
// (Diamond Rapids/ACE) actual execution, which returns a nonzero denormal
// here, exactly matching this shift-and-truncate formula.
float_hf8 convert_truncate_fp32_to_hf8_bias(float32 a, Bit32u bias, bool saturate_overflow)
{
  bool sign   = f32_sign(a);
  Bit16s expA = f32_exp(a);
  Bit32u sigA = f32_fraction(a);

  if (expA == 0xFF) { // Inf or NaN
    if (saturate_overflow && ! sigA) return pack_float_hf8(sign, 0xF, 0x6);
    return pack_float_hf8(sign, 0xF, 0x7);
  }
  if (! expA) return pack_float_hf8(sign, 0, 0); // zero or denormal

  Bit32u e_b = expA;
  Bit32u m_b = sigA + (bias & 0xFFFFF); // 20-bit bias: covers 23->3 bit truncation
  if (m_b & 0xFF800000) e_b++; // carry out of the 23-bit mantissa
  m_b &= 0x7FFFFF;

  int newexp = int(e_b) - 127 + 7;

  if (newexp >= 16) return pack_float_hf8(sign, 0xF, 0x7 - saturate_overflow);

  int e_o = 0, m_o = 0;
  if (newexp <= 0) { // underflow into the HF8 denormal range or to zero
    if ((21 - newexp) <= 24) {
      Bit32u mant = m_b | 0x800000;
      m_o = mant >> (21 - newexp);
    }
  }
  else {
    e_o = newexp;
    m_o = m_b >> 20;
  }

  return pack_float_hf8(sign, e_o & 0xF, m_o & 0x7);
}

// Convert E4M3 HF8 number to single precision floating point value (fp32).
// Denormal handling mirrors convert_hf8_to_fp16()'s lzcnt-based renormalize
// above - same 3-bit E4M3 significand, just rebiased and shifted into
// FP32's wider (23-bit) mantissa field instead of FP16's.
float32 convert_hf8_to_fp32(float_hf8 a)
{
  int sign = hf8_sign(a);
  int exp  = hf8_exp(a);
  int frac = hf8_signif(a);

  int exp_norm = exp + (127 - 7);

  if (! exp && frac) {
    // convert denormal into a normal fp32 number
    int lzcnt = (frac > 0x1) ? 1 : 2;
        lzcnt = (frac > 0x3) ? 0 : lzcnt;
    exp_norm -= lzcnt;
    frac = (frac << (lzcnt + 1)) & 0x07;
  }
  else if ((exp|frac) == 0) {
    exp_norm = 0;
  }
  else if (exp == 0xF && frac == 0x7) {
    exp_norm = 0xFF; // NaN (E4M3 has no true Inf)
  }

  return packToF32UI(sign, exp_norm, frac << 20);
}

// Convert E4M3 HF8 number to bfloat16 (BF16) value.
// Reuses the FP32 conversion the same way convert_bf8_to_bfloat16() does.
bfloat16 convert_hf8_to_bfloat16(float_hf8 a)
{
  return (bfloat16) (convert_hf8_to_fp32(a) >> 16);
}

// Convert bfloat16 (BF16) number to E4M3 HF8 number, RNE rounding.
// Goes through the exact BF16 to FP32 widening, the same way
// convert_ne_bf16_to_bf8() does.
float_hf8 convert_ne_bf16_to_hf8(bfloat16 a, bool saturate_overflow)
{
  return convert_fp32_to_hf8(((float32) a) << 16, saturate_overflow, softfloat_round_near_even);
}

// Convert bfloat16 (BF16) number to E4M3 HF8 number using bias rounding, with
// the source significand left-justified into a 10-bit mantissa the same way
// convert_truncate_bf16_to_bf8_bias() does. HF8 keeps one bit more than BF8,
// leaving a 7-bit sub-mantissa, so only the upper 7 bits of the bias byte
// take part - again as in the FP16 source form of the instruction.
float_hf8 convert_truncate_bf16_to_hf8_bias(bfloat16 a, Bit8u bias, bool saturate_overflow)
{
  int aSign = bf16_sign(a);
  int aExp  = bf16_exp(a);
  int aSig  = bf16_fraction(a);

  if (aExp == 0xFF) {
    // NaN/Inf = s.1111.111, or saturate infinity to E4M3_MAX = s.1111.110
    if (! aSig) return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);

    return pack_float_hf8(aSign, 0xF, 0x7);
  }

  // Every BF16 zero or denormal lies far below the smallest E4M3 denormal, so
  // the result is exactly zero regardless of the bias.
  if (! aExp) return pack_float_hf8(aSign, 0, 0);

  int newexp = aExp - bf16_to_hf8_exp_rebias;

  if (newexp >= 16) {
    return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);
  }

  // The three bits HF8 keeps are aligned to [10:8] and the bias covers the
  // eight bits below them, see convert_truncate_bf16_to_bf8_bias().
  int e_o = newexp, m_b = aSig << 4;

  if (newexp <= 0) {
    int shift = 1 - newexp;
    e_o = 0;
    m_b = (shift <= 12) ? ((0x800 | m_b) >> shift) : 0;
  }

  m_b += bias;
  e_o += (m_b >> 11); // carry out of the aligned mantissa

  if (e_o >= 16) {
    return pack_float_hf8(aSign, 0xF, 0x7 - saturate_overflow);
  }

  int signif = (m_b >> 8) & 0x7;
  if (saturate_overflow && e_o == 0xF && signif == 0x7)
    signif = 0x6;

  return pack_float_hf8(aSign, e_o & 0xF, signif);
}

// Convert packed FP8 E4M3 to FP6 E2M3, RNE rounding with saturation.
float_hf6 convert_hf8_to_hf6(float_hf8 a)
{
  int sign = hf8_sign(a);
  int exp  = hf8_exp(a);
  int frac = hf8_signif(a);
  int exp_rebias = BX_HF8_BIAS - BX_HF6_BIAS; // 7 - 1
  int new_exp = exp - exp_rebias;

  if (exp == 0xF) return pack_float_hf6(sign, 0x3, 0x7); // NaN/max -> clamp to FP6 max
  if (exp > (exp_rebias + 3) || (exp == (exp_rebias + 3) && frac > 0x7))
    return pack_float_hf6(sign, 0x3, 0x7); // overflow -> clamp
  if (! exp && ! frac) return pack_float_hf6(sign, 0, 0); // zero

  int e_o = 0, m_o = 0;
  if (new_exp <= 0) { // underflow
    if ((1 - new_exp) <= 4) {
      int mant = frac | 0x8;
      int shift = 1 - new_exp;
      m_o = mant >> shift;
      int lowmant = mant & ((1 << shift) - 1);
      int halfway = 1 << (shift - 1);
      if (lowmant > halfway || (lowmant == halfway && (m_o & 0x1))) {
        m_o++;
        if ((m_o & 0x7) == 0) e_o++;
      }
    }
  }
  else { // normal: direct rebias (mantissa same width)
    e_o = exp - exp_rebias;
    m_o = frac;
  }

  return pack_float_hf6(sign, e_o, m_o);
}

// Convert packed FP8 E4M3 to FP4 E2M1; NaN (0x7F) -> -0.0; RNE in subnormal.
float_bf4 convert_hf8_to_bf4(float_hf8 a)
{
  int sign = hf8_sign(a);
  int exp  = hf8_exp(a);
  int frac = hf8_signif(a);
  int exp_rebias = BX_HF8_BIAS - BX_BF4_BIAS; // 7 - 1
  int new_exp = exp - exp_rebias;

  if (exp == 0xF && frac == 0x7) return pack_float_bf4(1, 0, 0);
  if (exp > (exp_rebias + 3) || (exp == (exp_rebias + 3) && frac > 0x4))
    return pack_float_bf4(sign, 0x3, 0x1); // overflow -> clamp
  if (! exp) return pack_float_bf4(sign, 0, 0); // zero / denorm -> zero

  int e_o = 0, m_o = 0;
  if (new_exp <= 0) { // underflow -> subnormal or zero
    if ((3 - new_exp) <= 4) {
      int mant = frac | 0x8; // restore hidden bit
      int shift = 3 - new_exp;
      m_o = mant >> shift;
      int lowmant = mant & ((1 << shift) - 1);
      int halfway = 1 << (shift - 1);
      if (lowmant > halfway || (lowmant == halfway && (m_o & 0x1))) {
        m_o++;
        if ((m_o & 0x1) == 0) e_o++;
      }
    }
  }
  else { // normal
    int fixup = (frac >> 2) & 0x1;
    int rnex = a + 0x01 + fixup;
    e_o = hf8_exp(rnex) - exp_rebias;
    m_o = hf8_signif(rnex) >> 2;
  }

  return pack_float_bf4(sign, e_o, m_o);
}

/*----------------------------------------------------------------------------
 * UF8 (E5M3)
 *----------------------------------------------------------------------------*/

// Convert bfloat16 (BF16) number to unsigned E5M3 UF8 block scale value using
// round-to-nearest-even (RNE). The sign of the input is dropped - E5M3 has no
// sign bit. E5M3 has no Infinity encoding either: the all-ones pattern is the
// single NaN sentinel, so an infinite input becomes the maximum normal for the
// saturating forms and the NaN sentinel otherwise, and a valid input that
// rounds all the way up to the sentinel is clamped to the maximum normal.
float_uf8 convert_ne_bf16_to_uf8(bfloat16 a, bool saturate_overflow)
{
  int expA = bf16_exp(a);
  int sigA = bf16_fraction(a);

  if (expA == 0xFF) {
    if (sigA) return BX_UF8_NAN; // NaN at input is propagated as the sentinel
    return saturate_overflow ? BX_UF8_MAX : BX_UF8_NAN; // a is infinity
  }

  // Every BF16 zero or denormal lies below the smallest E5M3 denormal, so the
  // result is exactly zero (unlike E8M0, E5M3 has a zero encoding).
  if (! expA) return pack_float_uf8(0, 0);

  int exp = expA - bf16_to_uf8_exp_rebias;

  if (exp >= 32) {
    return saturate_overflow ? BX_UF8_MAX : BX_UF8_NAN; // overflow
  }

  int signif, guard, sticky;

  if (exp >= 1) {
    // normal E5M3 result: keep the top 3 of BF16's 7 mantissa bits
    signif = sigA >> 4;
    guard  = (sigA >> 3) & 0x1;
    sticky = (sigA & 0x7) != 0;
  }
  else if (exp >= -3) {
    // denormal E5M3 result: shift the implicit one in and pin the exponent
    int shift = 5 - exp; // 5..8
    int mant_u = 0x80 | sigA;
    signif = mant_u >> shift;
    guard  = (mant_u >> (shift - 1)) & 0x1;
    sticky = (mant_u & ((1 << (shift - 1)) - 1)) != 0;
    exp = 0;
  }
  else {
    return pack_float_uf8(0, 0); // underflow, too far below the denormal range
  }

  if (guard && (sticky || (signif & 0x1))) {
    signif++;
    if (signif >> 3) { // carry out of the 3-bit significand
      signif = 0;
      if (++exp >= 32)
        return saturate_overflow ? BX_UF8_MAX : BX_UF8_NAN;
    }
  }

  float_uf8 result = pack_float_uf8(exp & 0x1F, signif & 0x7);
  if (result == BX_UF8_NAN && saturate_overflow)
    return BX_UF8_MAX; // the sentinel is not a valid result of a finite input

  return result;
}

// Convert unsigned E5M3 UF8 block scale value to single precision floating
// point value (fp32). Denormal handling mirrors convert_hf8_to_fp32()'s
// lzcnt-based renormalize - same 3-bit significand, only the bias differs.
// The NaN encoding converts to the positive-sign QNaN Indefinite.
// Has no caller, enable it together with the first one.
#if 0
float32 convert_uf8_to_fp32(float_uf8 a)
{
  if (a == BX_UF8_NAN) return 0x7FC00000;

  int exp  = uf8_exp(a);
  int frac = uf8_signif(a);

  int exp_norm = exp + (127 - BX_UF8_BIAS);

  if (! exp) {
    if (! frac) return 0; // exact zero (unlike E8M0, where 0x00 is 2^-127)

    // convert denormal into a normal fp32 number
    int lzcnt = (frac > 0x1) ? 1 : 2;
        lzcnt = (frac > 0x3) ? 0 : lzcnt;
    exp_norm -= lzcnt;
    frac = (frac << (lzcnt + 1)) & 0x07;
  }

  return packToF32UI(0, exp_norm, frac << 20);
}
#endif

/*----------------------------------------------------------------------------
 * BF4 (E2M1)
 *----------------------------------------------------------------------------*/

// The eight positive FP4 E2M1 magnitudes are 0, 0.5, 1, 1.5, 2, 3, 4 and 6, and
// the index of a magnitude in that list is its own (exp << 1) | signif encoding.
// Rounding picks the nearest magnitude, a tie going to the even index, which is
// the same as a tie going to the even significand. Because the input magnitude
// compares monotonically as an unsigned integer, the search over the list is a
// walk over the seven midpoints between neighbours: 0.25, 0.75, 1.25, 1.75,
// 2.5, 3.5 and 5.0. Every midpoint is exactly representable in both FP16 and
// BF16, so the comparison needs no rounding of its own and the tie rule is just
// the choice of <= or < at each midpoint: the even side of the pair owns it.
static const Bit16u bf4_midpoints_fp16[7] = { 0x3400, 0x3A00, 0x3D00, 0x3F00, 0x4100, 0x4300, 0x4500 };
static const Bit16u bf4_midpoints_bf16[7] = { 0x3E80, 0x3F40, 0x3FA0, 0x3FE0, 0x4020, 0x4060, 0x40A0 };

// Infinity and anything above 6.0 fall through the whole list and saturate to
// the largest magnitude, which is what the saturating conversion asks for.
static int select_bf4_magnitude(Bit16u abs_val, const Bit16u *midpoints)
{
  for (int idx = 0; idx < 7; idx++) {
    // an even index owns the midpoint above it, an odd index does not
    if ((idx & 0x1) ? (abs_val < midpoints[idx]) : (abs_val <= midpoints[idx]))
      return idx;
  }

  return (BX_BF4_MAX_EXP << 1) | BX_BF4_MAX_SIGNIF;
}

// Convert half precision floating point number (fp16) to FP4 E2M1 number, RNE
// rounding with saturation. NaN is converted to the -0 encoding, which FP4 uses
// as its NaN sentinel. Denormal inputs lie far below the first midpoint and so
// convert to +-0 on their own, whether or not they are flushed first.
float_bf4 convert_ne_fp16_to_bf4(float16 a)
{
  if (f16_exp(a) == 0x1F && f16_fraction(a) != 0)
    return pack_float_bf4(1, 0, 0); // NaN -> -0 sentinel

  return (float_bf4) ((f16_sign(a) << 3) | select_bf4_magnitude(a & 0x7FFF, bf4_midpoints_fp16));
}

// Convert bfloat16 (BF16) number to FP4 E2M1 number, RNE rounding with
// saturation. BF16 is the upper half of FP32 and all seven midpoints need no
// more than three significand bits, so the very same search applies to the
// BF16 encoding directly, with BF16's own midpoint values.
float_bf4 convert_ne_bf16_to_bf4(bfloat16 a)
{
  if (bf16_exp(a) == 0xFF && bf16_fraction(a) != 0)
    return pack_float_bf4(1, 0, 0); // NaN -> -0 sentinel

  return (float_bf4) ((bf16_sign(a) << 3) | select_bf4_magnitude(a & 0x7FFF, bf4_midpoints_bf16));
}

// Convert half precision floating point number (fp16) to FP4 E2M1 number using
// bias rounding: add an 8-bit unsigned BIAS number to the renormalized mantissa
// and then truncate (no rounding) to the 1-bit E2M1 mantissa.
//
// NaN at input is converted to the -0 encoding, infinity saturates to the
// largest magnitude. The bias acts on the eight mantissa bits immediately below
// the single bit FP4 keeps, which sits at [9] of the FP16 mantissa, so the bias
// enters the grid shifted up by one. This is the same alignment the BF8 and HF8
// bias conversions use, carried over to a destination that keeps one bit.
//
// DAZ is not obeyed and always assumed DAZ==0. FTZ is not obeyed and always assumed FTZ==0.
// All MXCSR mask bits DM, IM, OM, PM, UM are implicitly set.

float_bf4 convert_truncate_fp16_to_bf4_bias(float16 a, Bit8u bias)
{
  int signA   = f16_sign(a);
  Bit8s expA  = f16_exp(a);
  Bit16u sigA = f16_fraction(a);

  if (expA == 0x1F) {
    if (! sigA) return pack_float_bf4(signA, BX_BF4_MAX_EXP, BX_BF4_MAX_SIGNIF); // infinity saturates
    return pack_float_bf4(1, 0, 0); // NaN -> -0 sentinel
  }

  // Every FP16 zero or denormal is more than eleven binades below the smallest
  // FP4 denormal, so the significand is shifted out of the grid entirely and
  // the bias alone, being at most 0xFF, cannot reach it either: the result is
  // exactly zero whatever the bias is.
  if (! expA) return pack_float_bf4(signA, 0, 0);

  int newexp = expA - fp16_to_bf4_exp_rebias;

  if (newexp > BX_BF4_MAX_EXP)
    return pack_float_bf4(signA, BX_BF4_MAX_EXP, BX_BF4_MAX_SIGNIF);

  // Align the significand so that the bit FP4 keeps sits at [9] of the grid and
  // the eight bits the bias covers sit right below it, at [8:1]. A result that
  // underflows into the FP4 denormal range is shifted down into that same grid
  // first, with the implicit one shifted in and the exponent pinned to zero, so
  // that the bias always acts on the eight bits immediately below the result's
  // own mantissa. When the shift exceeds the width of the (J-bit + mantissa)
  // field the significand is gone and only the bias is left.
  int e_o = newexp, m_b = sigA;

  if (newexp <= 0) {
    int shift = 1 - newexp;
    e_o = 0;
    m_b = (shift <= 11) ? ((0x400 | m_b) >> shift) : 0;
  }

  m_b += bias << 1;
  e_o += (m_b >> 10); // carry out of the aligned mantissa

  if (e_o > BX_BF4_MAX_EXP)
    return pack_float_bf4(signA, BX_BF4_MAX_EXP, BX_BF4_MAX_SIGNIF);

  return pack_float_bf4(signA, e_o & 0x3, (m_b >> 9) & 0x1);
}

// Convert bfloat16 (BF16) number to FP4 E2M1 number using bias rounding, with
// the bias aligned to a 10-bit mantissa exactly as the FP16 source form above
// and convert_truncate_bf16_to_bf8_bias() do, so BF16's 7-bit significand is
// left-justified into the FP16 mantissa field first.
float_bf4 convert_truncate_bf16_to_bf4_bias(bfloat16 a, Bit8u bias)
{
  int signA = bf16_sign(a);
  int expA  = bf16_exp(a);
  int sigA  = bf16_fraction(a);

  if (expA == 0xFF) {
    if (! sigA) return pack_float_bf4(signA, BX_BF4_MAX_EXP, BX_BF4_MAX_SIGNIF); // infinity saturates
    return pack_float_bf4(1, 0, 0); // NaN -> -0 sentinel
  }

  // Same as the FP16 form: a BF16 zero or denormal cannot reach the smallest
  // FP4 denormal even once the bias is added.
  if (! expA) return pack_float_bf4(signA, 0, 0);

  int newexp = expA - bf16_to_bf4_exp_rebias;

  if (newexp > BX_BF4_MAX_EXP)
    return pack_float_bf4(signA, BX_BF4_MAX_EXP, BX_BF4_MAX_SIGNIF);

  int e_o = newexp, m_b = sigA << 3;

  if (newexp <= 0) {
    int shift = 1 - newexp;
    e_o = 0;
    m_b = (shift <= 11) ? ((0x400 | m_b) >> shift) : 0;
  }

  m_b += bias << 1;
  e_o += (m_b >> 10); // carry out of the aligned mantissa

  if (e_o > BX_BF4_MAX_EXP)
    return pack_float_bf4(signA, BX_BF4_MAX_EXP, BX_BF4_MAX_SIGNIF);

  return pack_float_bf4(signA, e_o & 0x3, (m_b >> 9) & 0x1);
}

/*----------------------------------------------------------------------------
 * FP4/FP6 -> HF8 (the only FP8 target for these narrower formats)
 *----------------------------------------------------------------------------*/

// Convert FP4 E2M1 to FP8 E4M3 (lossless; all FP4 values are representable
// in E4M3, so this is a direct 8-entry lookup, no rounding needed).
float_hf8 convert_bf4_to_hf8(float_bf4 a)
{
  int sign = bf4_sign(a);
  static const Bit8u lut[8] = {
    0x00, // 0x0: 0.0
    0x30, // 0x1: 0.5
    0x38, // 0x2: 1.0
    0x3C, // 0x3: 1.5
    0x40, // 0x4: 2.0
    0x44, // 0x5: 3.0
    0x48, // 0x6: 4.0
    0x4C, // 0x7: 6.0
  };
  return float_hf8(lut[a & 0x7] | (sign << 7));
}

// Convert FP6 E3M2 to FP8 E4M3 (lossless widening; all FP6 values are
// representable in E4M3, so no rounding is needed).
float_hf8 convert_bf6_to_hf8(float_bf6 a)
{
  int sign = bf6_sign(a);
  int exp  = bf6_exp(a);
  int frac = bf6_signif(a);

  if (! exp) { // FP6 subnormal: exp=0, frac in [0..3]
    if (! frac) return pack_float_hf8(sign, 0, 0); // zero
    if (frac == 1) return pack_float_hf8(sign, 3, 0); // 0.01 x 2^-2 = 2^-4 -> FP8 e=3,m=0
    return pack_float_hf8(sign, 4, (frac & 0x1) << 2); // frac=2/3: 0.10/0.11 x 2^-2
  }

  // FP6 normal: rebias 3->7, shift mantissa left 1
  int e_o = exp + (BX_HF8_BIAS - BX_BF6_BIAS);
  int m_o = frac << 1; // 2-bit frac -> bits [2:1] of 3-bit frac
  return pack_float_hf8(sign, e_o, m_o & 0x7); // never overflows by construction
}

// Convert FP6 E2M3 to FP8 E4M3 (lossless widening; all FP6 values are
// representable in E4M3, so no rounding is needed).
float_hf8 convert_hf6_to_hf8(float_hf6 a)
{
  int sign = hf6_sign(a);
  int exp  = hf6_exp(a);
  int frac = hf6_signif(a);

  if (! exp) { // FP6 subnormal: 0.mmm x 2^0 = frac x 2^-3
    if (! frac) return pack_float_hf8(sign, 0, 0); // zero
    if (frac == 1) return pack_float_hf8(sign, 4, 0); // 2^-3 -> FP8 e=4 (=7-3), m=0
    if (frac <= 3) return pack_float_hf8(sign, 5, (frac & 0x1) << 2); // leading 1 at bit 1 -> 2^-2
    return pack_float_hf8(sign, 6, (frac & 0x3) << 1); // leading 1 at bit 2 -> 2^-1
  }

  // FP6 normal: rebias 1->7, mantissa unchanged
  int e_o = exp + (BX_HF8_BIAS - BX_HF6_BIAS);
  int m_o = frac; // 3-bit frac fits directly
  return pack_float_hf8(sign, e_o, m_o & 0x7); // never overflows by construction
}
