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

// AVX10 VPMLDSABFLYDQ: Packed ML-DSA (NIST FIPS 204) NTT butterfly operations

#if BX_SUPPORT_EVEX

// ML-DSA modulus Q = 2^23 - 2^13 + 1 and Qinv = Q^-1 mod 2^32
const Bit32u MLDSA_Q    = 8380417;
const Bit32u MLDSA_QINV = 58728449;

BX_CPP_INLINE Bit32s sign_extend_bits(Bit32u val, unsigned bits)
{
  unsigned shift = 32 - bits;
  return ((Bit32s)(val << shift)) >> shift;
}

// Montgomery multiplication (FIPS 204 Algorithm 49 MontgomeryReduce):
//   mulC = (mulA * mulB * 2^-32) mod Q
// mulA is 26-bit signed, mulB is 25-bit signed, the result is 25-bit signed
BX_CPP_INLINE Bit32s mldsa_mont_mul(Bit32s mulA, Bit32s mulB)
{
  Bit64s t1 = (Bit64s) mulA * (Bit64s) mulB;            // 51-bit signed product
  Bit32u t2 = (Bit32u) t1 * MLDSA_QINV;                 // only T2[31:0] is used
  Bit64s t3 = (Bit64s) ((Bit64u) t2 * MLDSA_Q);         // 55-bit unsigned
  Bit64s t1_minus_t3 = t1 - t3;                         // low 32 bits are zero
  return sign_extend_bits((Bit32u)(t1_minus_t3 >> 32) & 0x1ffffff, 25);
}

// Overflow reduction with folding of 26-bit signed butterfly result into 25-bit signed number
// using 2^23 = (2^13 - 1) mod Q
BX_CPP_INLINE Bit32u mldsa_fold(Bit32s res)
{
  Bit32u lo = (Bit32u) res & 0x7fffff;
  Bit32u hi = (Bit32u) sign_extend_bits(((Bit32u) res >> 23) & 0x7, 3);
  return lo + (hi << 13) - hi;
}

// Cooley-Tukey butterfly (NTT)
// Inputs: A, B, Z: 25-bit signed integers
// Returns destination quadword: folded A' = A + M in low dword, folded B' = A - M in high dword
BX_CPP_INLINE Bit64u mldsa_cooley_tukey(Bit32s A, Bit32s B, Bit32s Z)
{
  Bit32s M = mldsa_mont_mul(B, Z);
  return ((Bit64u) mldsa_fold(A - M) << 32) | mldsa_fold(A + M);
}

// Gentleman-Sande butterfly (Inverse NTT)
// Inputs: A, B, Z: 25-bit signed integers
// Returns destination quadword: folded A' = A + B in low dword, folded B' = M in high dword
BX_CPP_INLINE Bit64u mldsa_gentleman_sande(Bit32s A, Bit32s B, Bit32s Z)
{
  Bit32s M = mldsa_mont_mul(A - B, Z);
  return ((Bit64u) mldsa_fold(M) << 32) | mldsa_fold(A + B);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VPMLDSABFLYDQ_VdqHdqWdqIbR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->dst()), op2 = BX_READ_AVX_REG(i->src1()), op3 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL();
  unsigned imm8 = i->Ib();

  unsigned z_select = imm8 & 0x3;           // imm8[1:0]: Z (twiddle factor) select
  unsigned ab_select = (imm8 >> 2) & 0x3;   // imm8[3:2]: A, B (butterfly inputs) select
  bool gentleman_sande = (imm8 >> 4) & 0x1; // imm8[4]: 0 - Cooley-Tukey, 1 - Gentleman-Sande

  // one butterfly per destination quadword, n is the index of its low (even) dword
  for (unsigned n=0; n < DWORD_ELEMENTS(len); n+=2) {
    unsigned lane = n & ~3; // first dword of the 128-bit lane
    Bit32u a, b, z;

    // A, B select:
    //   0 - two sources, even dwords: A = SRC1 dword n,   B = SRC2 dword n   (low dword of the qword)
    //   1 - two sources, odd dwords:  A = SRC1 dword n+1, B = SRC2 dword n+1 (high dword of the qword)
    //   2 - SRC2 only, pairs at distance 2 within 128-bit lane: dwords (0,2) of the lane for
    //       low qword of the lane and dwords (1,3) of the lane for high qword of the lane
    //   3 - SRC2 only, adjacent pairs: A = SRC2 dword n (even), B = SRC2 dword n+1 (odd)
    switch(ab_select) {
    case 0:
      a = op1.vmm32u(n);
      b = op2.vmm32u(n);
      break;
    case 1:
      a = op1.vmm32u(n+1);
      b = op2.vmm32u(n+1);
      break;
    case 2:
      a = op2.vmm32u(lane | ((n >> 1) & 1));
      b = op2.vmm32u(lane | ((n >> 1) & 1) | 2);
      break;
    default:
      a = op2.vmm32u(n);
      b = op2.vmm32u(n+1);
      break;
    }

    // Z select:
    //   0, 3 - dword 0 of the 128-bit lane (one twiddle factor shared by the lane)
    //   1    - dword 2 of the 128-bit lane (one twiddle factor shared by the lane)
    //   2    - even dword of the qword (own twiddle factor for every butterfly)
    if (z_select == 2)
      z = op3.vmm32u(n);
    else if (z_select == 1)
      z = op3.vmm32u(lane | 2);
    else
      z = op3.vmm32u(lane);

    Bit32s A = sign_extend_bits(a & 0x1ffffff, 25);
    Bit32s B = sign_extend_bits(b & 0x1ffffff, 25);
    Bit32s Z = sign_extend_bits(z & 0x1ffffff, 25);

    if (gentleman_sande)
      result.vmm64u(n >> 1) = mldsa_gentleman_sande(A, B, Z);
    else
      result.vmm64u(n >> 1) = mldsa_cooley_tukey(A, B, Z);
  }

  BX_WRITE_AVX_REGZ(i->dst(), result, len);

  BX_NEXT_INSTR(i);
}

#endif
