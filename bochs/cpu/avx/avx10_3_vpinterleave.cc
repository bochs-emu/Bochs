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

// Unlike VPUNPCK[L,H]*, which interleave each 128-bit lane independently, the
// full vector is one linear array: the L forms consume the lower half of each
// source and the H forms consume the upper half. Even elements of the result
// come from src1 and odd elements come from src2.

BX_CPP_INLINE void simd_pinterleaveb(BxPackedAvxRegister *result, const BxPackedAvxRegister *op1, const BxPackedAvxRegister *op2, unsigned base, unsigned half)
{
  for (unsigned n=0; n < half; n++) {
    result->vmmubyte(2*n)   = op1->vmmubyte(base + n);
    result->vmmubyte(2*n+1) = op2->vmmubyte(base + n);
  }
}

BX_CPP_INLINE void simd_pinterleavew(BxPackedAvxRegister *result, const BxPackedAvxRegister *op1, const BxPackedAvxRegister *op2, unsigned base, unsigned half)
{
  for (unsigned n=0; n < half; n++) {
    result->vmm16u(2*n)   = op1->vmm16u(base + n);
    result->vmm16u(2*n+1) = op2->vmm16u(base + n);
  }
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VPINTERLEAVELB_MASK_VdqHdqWdqR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL();

  simd_pinterleaveb(&result, &op1, &op2, 0, BYTE_ELEMENTS(len) >> 1);

  if (i->opmask())
    avx512_write_regb_masked(i, &result, len, BX_READ_OPMASK(i->opmask()));
  else
    BX_WRITE_AVX_REGZ(i->dst(), result, len);

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VPINTERLEAVEHB_MASK_VdqHdqWdqR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL(), half = BYTE_ELEMENTS(len) >> 1;

  simd_pinterleaveb(&result, &op1, &op2, half, half);

  if (i->opmask())
    avx512_write_regb_masked(i, &result, len, BX_READ_OPMASK(i->opmask()));
  else
    BX_WRITE_AVX_REGZ(i->dst(), result, len);

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VPINTERLEAVELW_MASK_VdqHdqWdqR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL();

  simd_pinterleavew(&result, &op1, &op2, 0, WORD_ELEMENTS(len) >> 1);

  if (i->opmask())
    avx512_write_regw_masked(i, &result, len, BX_READ_32BIT_OPMASK(i->opmask()));
  else
    BX_WRITE_AVX_REGZ(i->dst(), result, len);

  BX_NEXT_INSTR(i);
}

void BX_CPP_AttrRegparmN(1) BX_CPU_C::VPINTERLEAVEHW_MASK_VdqHdqWdqR(bxInstruction_c *i)
{
  BxPackedAvxRegister op1 = BX_READ_AVX_REG(i->src1()), op2 = BX_READ_AVX_REG(i->src2()), result;
  unsigned len = i->getVL(), half = WORD_ELEMENTS(len) >> 1;

  simd_pinterleavew(&result, &op1, &op2, half, half);

  if (i->opmask())
    avx512_write_regw_masked(i, &result, len, BX_READ_32BIT_OPMASK(i->opmask()));
  else
    BX_WRITE_AVX_REGZ(i->dst(), result, len);

  BX_NEXT_INSTR(i);
}

#endif
