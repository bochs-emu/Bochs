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

extern softfloat_status_t mxcsr_to_softfloat_status_word(bx_mxcsr_t mxcsr);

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
 * Placeholders, not implemented yet
 * ==========================================================================
 */
#define ACE2_NOT_IMPLEMENTED(HANDLER)                                       \
  void BX_CPP_AttrRegparmN(1) BX_CPU_C:: HANDLER (bxInstruction_c *i)       \
  {                                                                         \
    BX_PANIC(("%s: not implemented", i->getIaOpcodeNameShort()));           \
    BX_NEXT_INSTR(i);                                                       \
  }

ACE2_NOT_IMPLEMENTED(TOP8FMXBF4PS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP8FMXNSSPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP8FMXNSUPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP8FMXNUSPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP8FMXNUUPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP4MXBSUPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP4MXBUSPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP4MXBUUPS_TnnnWdqHdqIb)
ACE2_NOT_IMPLEMENTED(TOP2PHPS_TnnnWdqHdq)

#endif // BX_SUPPORT_AMX
