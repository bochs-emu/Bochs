/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//   Copyright (c) 2008-2026 Stanislav Shwartsman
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
#include "cpuid.h"
#include "msr.h"
#define LOG_THIS BX_CPU_THIS_PTR

#if BX_SUPPORT_SVM
#include "svm.h"
#endif

#include "decoder/ia_opcodes.h"

const Bit64u XSAVEC_COMPACTION_ENABLED = BX_CONST64(0x8000000000000000);

#if BX_CPU_LEVEL >= 6
extern XSaveRestoreStateHelper xsave_restore[];
#endif

#if BX_USE_CPU_SMF == 0
#define CALL_XSAVE_FN(ptrToFunc)  (this->*(ptrToFunc))
#else
#define CALL_XSAVE_FN(ptrToFunc)  (ptrToFunc)
#endif

#if BX_CPU_LEVEL >= 6
BX_CPP_INLINE Bit32u xsave_offset_align64_if_needed(Bit32u offset, unsigned feature)
{
  if ((xsave_restore[feature].attr & BX_XSAVE_ALIGN64) != 0) {
    // enforce 64-bit alignment
    if ((offset & 0x3f) != 0)
      offset += 64 - (offset & 0x3f);
  }
  return offset;
}

// Returns the offset after the last byte to access in a compacted XSAVE area: the components layout is
// defined by xcomp_bv, the area ends after the last component that is also requested via requested_feature_bitmap
Bit32u xsave_area_last_byte_compaction(Bit32u xcomp_bv, Bit32u requested_feature_bitmap)
{
  Bit32u offset = XSAVE_YMM_STATE_OFFSET, last_byte = XSAVE_YMM_STATE_OFFSET;

  for (unsigned feature = xcr0_t::BX_XCR0_YMM_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
  {
    Bit32u feature_mask = (1 << feature);
    if ((xcomp_bv & feature_mask) != 0) {
      offset =  xsave_offset_align64_if_needed(offset, feature);
      offset += xsave_restore[feature].len;
      if ((requested_feature_bitmap & feature_mask) != 0)
        last_byte = offset;
    }
  }

  return last_byte;
}

// Returns the offset after the last byte to access in a standard format XSAVE area
Bit32u xsave_area_last_byte(Bit32u requested_feature_bitmap)
{
  Bit32u max_size = XSAVE_YMM_STATE_OFFSET; // legacy region + XSAVE header

  // the feature with highest index is not necessarily the last one in the standard format
  // (APX state reuses the offset of the deprecated MPX BNDREGS state)
  for (unsigned feature = xcr0_t::BX_XCR0_YMM_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
  {
    if ((requested_feature_bitmap & (1 << feature)) != 0) {
      Bit32u size = xsave_restore[feature].offset + xsave_restore[feature].len;
      if (size > max_size)
        max_size = size;
    }
  }

  return max_size;
}

// Returns the offset of the first byte to access in XSAVE area: x87 state, MXCSR or XSAVE header
// if neither of them is accessed, standard format accesses MXCSR also when AVX state is requested
BX_CPP_INLINE Bit32u xsave_area_first_byte(Bit32u requested_feature_bitmap, bool compaction)
{
  if ((requested_feature_bitmap & BX_XCR0_FPU_MASK) != 0)
    return XSAVE_FPU_STATE_OFFSET;
  if ((requested_feature_bitmap & BX_XCR0_SSE_MASK) != 0)
    return 24; // MXCSR
  if (! compaction && (requested_feature_bitmap & BX_XCR0_YMM_MASK) != 0)
    return 24; // MXCSR
  return 512;  // XSAVE header
}
#endif

/* 0F AE /4 */
void BX_CPP_AttrRegparmN(1) BX_CPU_C::XSAVE(bxInstruction_c *i)
{
#if BX_CPU_LEVEL >= 6
  BX_CPU_THIS_PTR prepareXSAVE();

  bool xsaveopt = (i->getIaOpcode() == BX_IA_XSAVEOPT);

  BX_DEBUG(("%s: save processor state XCR0=0x%08x", i->getIaOpcodeNameShort(), BX_CPU_THIS_PTR xcr0.get32()));

  bx_address eaddr = BX_CPU_RESOLVE_ADDR(i);
  bx_address laddr = get_laddr(i->seg(), eaddr);

  if (laddr & 0x3f) {
#if BX_SUPPORT_ALIGNMENT_CHECK && BX_CPU_LEVEL >= 4
    if (BX_CPU_THIS_PTR alignment_check()) {
      if (laddr & 0x3) {
        BX_ERROR(("%s: access not aligned to 4-byte cause model specific #AC(0)", i->getIaOpcodeNameShort()));
        exception(BX_AC_EXCEPTION, 0);
      }
    }
#endif
    BX_ERROR(("%s: access not aligned to 64-byte boundary", i->getIaOpcodeNameShort()));
    exception(BX_GP_EXCEPTION, 0);
  }

  bx_address asize_mask = i->asize_mask();
  // XSTATE_BV is read-modify-write, check for write access before anything is written (no lock)
  Bit64u xstate_bv = read_RMW_virtual_qword(i->seg(), (eaddr + 512) & asize_mask);
  Bit32u requested_feature_bitmap = BX_CPU_THIS_PTR xcr0.get32() & EAX;
  Bit32u xinuse = get_xinuse_vector(requested_feature_bitmap);

  if (requested_feature_bitmap) {
    // check that we would not fault while attempting to write, check that we can write-access last and first bytes of the XSAVE area
    // to be written, touch the memory but no write actually occurs
    tickle_write_virtual(i->seg(), (eaddr + xsave_area_last_byte(requested_feature_bitmap) - 1) & asize_mask);
    tickle_write_virtual(i->seg(), (eaddr + xsave_area_first_byte(requested_feature_bitmap, false)) & asize_mask);

    /////////////////////////////////////////////////////////////////////////////
    if ((requested_feature_bitmap & BX_XCR0_FPU_MASK) != 0)
    {
      if (! xsaveopt || (xinuse & BX_XCR0_FPU_MASK) != 0)
        xsave_x87_state(i, eaddr);
    }

    /////////////////////////////////////////////////////////////////////////////
    if ((requested_feature_bitmap & (BX_XCR0_SSE_MASK | BX_XCR0_YMM_MASK)) != 0)
    {
      xsave_mxcsr_state(i, eaddr);
    }

    /////////////////////////////////////////////////////////////////////////////
    for (unsigned feature = xcr0_t::BX_XCR0_SSE_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
    {
      Bit32u feature_mask = (1 << feature);

      if ((requested_feature_bitmap & feature_mask) != 0)
      {
        bx_address feature_offset = (eaddr + xsave_restore[feature].offset) & asize_mask;

        if (! xsaveopt || (xinuse & feature_mask) != 0) {
          if (xsave_restore[feature].xsave_method == NULL)
            BX_ERROR(("%s: feature #%d requested to save but not implemented !", i->getIaOpcodeNameShort(), feature));
          else
            CALL_XSAVE_FN(xsave_restore[feature].xsave_method)(i, feature_offset);
        }
      }
    }
  }

  xstate_bv = (xstate_bv & ~Bit64u(requested_feature_bitmap)) | (xinuse & requested_feature_bitmap);

  // always update header to 'dirty' state
  write_virtual_qword(i->seg(), (eaddr + 512) & asize_mask, xstate_bv);
#endif

  BX_NEXT_INSTR(i);
}

/* 0F C7 /4 */
void BX_CPP_AttrRegparmN(1) BX_CPU_C::XSAVEC(bxInstruction_c *i)
{
#if BX_CPU_LEVEL >= 6
  BX_CPU_THIS_PTR prepareXSAVE();

  bool xsaves = (i->getIaOpcode() == BX_IA_XSAVES);
  if (xsaves) {
    if (CPL != 0) {
      BX_ERROR(("%s: with CPL != 0", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }

#if BX_SUPPORT_VMX >= 2
    if (BX_CPU_THIS_PTR in_vmx_guest) {
      VMCS_CACHE *vm = &BX_CPU_THIS_PTR vmcs;

      if (! vm->vmexec_ctrls2.XSAVES_XRSTORS()) {
        BX_ERROR(("%s in VMX guest: not allowed to use instruction !", i->getIaOpcodeNameShort()));
        exception(BX_UD_EXCEPTION, 0);
      }

      Bit64u requested_features = GET64_FROM_HI32_LO32(EDX, EAX);
      if (requested_features & BX_CPU_THIS_PTR msr.ia32_xss & vm->xss_exiting_bitmap)
        VMexit_Instruction(i, VMX_VMEXIT_XSAVES);
    }
#endif
  }

  BX_DEBUG(("%s: save processor state XCR0=0x%08x XSS=" FMT_LL "x", i->getIaOpcodeNameShort(), BX_CPU_THIS_PTR xcr0.get32(), BX_CPU_THIS_PTR msr.ia32_xss));

  bx_address eaddr = BX_CPU_RESOLVE_ADDR(i);
  bx_address laddr = get_laddr(i->seg(), eaddr);

  if (laddr & 0x3f) {
#if BX_SUPPORT_ALIGNMENT_CHECK && BX_CPU_LEVEL >= 4
    if (BX_CPU_THIS_PTR alignment_check()) {
      if (laddr & 0x3) {
        BX_ERROR(("%s: access not aligned to 4-byte cause model specific #AC(0)", i->getIaOpcodeNameShort()));
        exception(BX_AC_EXCEPTION, 0);
      }
    }
#endif
    BX_ERROR(("%s: access not aligned to 64-byte boundary", i->getIaOpcodeNameShort()));
    exception(BX_GP_EXCEPTION, 0);
  }

  bx_address asize_mask = i->asize_mask();

  Bit64u xcr0 = (Bit64u) BX_CPU_THIS_PTR xcr0.get32();
  if (xsaves)
    xcr0 |= BX_CPU_THIS_PTR msr.ia32_xss;

  Bit32u requested_feature_bitmap = xcr0 & EAX;
  Bit32u xinuse = get_xinuse_vector(requested_feature_bitmap);
  Bit64u xstate_bv = requested_feature_bitmap & xinuse;
  Bit64u xcomp_bv = requested_feature_bitmap | XSAVEC_COMPACTION_ENABLED;

  // check that we would not fault while attempting to write, check that we can write-access last (at least the XSAVE header)
  // and first bytes of the XSAVE area before anything is written, touch the memory but no write actually occurs
  tickle_write_virtual(i->seg(), (eaddr + xsave_area_last_byte_compaction(requested_feature_bitmap, requested_feature_bitmap) - 1) & asize_mask);
  tickle_write_virtual(i->seg(), (eaddr + xsave_area_first_byte(requested_feature_bitmap, true)) & asize_mask);

  if ((xstate_bv & BX_XCR0_FPU_MASK) != 0)
  {
    xsave_x87_state(i, eaddr);
  }

  if ((xstate_bv & BX_XCR0_SSE_MASK) != 0)
  {
    xsave_mxcsr_state(i, eaddr); // for XSAVEC/XSAVES MXCSR is treated as part of SSE state
    xsave_sse_state(i, eaddr+XSAVE_SSE_STATE_OFFSET);
  }

  if (requested_feature_bitmap & ~(BX_XCR0_FPU_MASK | BX_XCR0_SSE_MASK)) {
    Bit32u offset = XSAVE_YMM_STATE_OFFSET;

    /////////////////////////////////////////////////////////////////////////////
    for (unsigned feature = xcr0_t::BX_XCR0_YMM_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
    {
      Bit32u feature_mask = (1 << feature);

      if ((requested_feature_bitmap & feature_mask) != 0)
      {
        offset = xsave_offset_align64_if_needed(offset, feature);

        if (xinuse & feature_mask) {
          bx_address feature_offset = (eaddr + offset) & asize_mask;

          if (xsave_restore[feature].xsave_method == NULL)
            BX_ERROR(("%s: feature #%d requested to save but not implemented !", i->getIaOpcodeNameShort(), feature));
          else
            CALL_XSAVE_FN(xsave_restore[feature].xsave_method)(i, feature_offset);
        }

        offset += xsave_restore[feature].len;
      }
    }
  }

  // always update header to 'dirty' state
  write_virtual_qword(i->seg(), (eaddr + 512) & asize_mask, xstate_bv);
  write_virtual_qword(i->seg(), (eaddr + 520) & asize_mask, xcomp_bv);
#endif

  BX_NEXT_INSTR(i);
}

/* 0F AE /5 */
void BX_CPP_AttrRegparmN(1) BX_CPU_C::XRSTOR(bxInstruction_c *i)
{
#if BX_CPU_LEVEL >= 6
  BX_CPU_THIS_PTR prepareXSAVE();

  bool xrstors = (i->getIaOpcode() == BX_IA_XRSTORS);
  if (xrstors) {
    if (CPL != 0) {
      BX_ERROR(("%s: with CPL != 0", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }

#if BX_SUPPORT_VMX >= 2
    if (BX_CPU_THIS_PTR in_vmx_guest) {
      VMCS_CACHE *vm = &BX_CPU_THIS_PTR vmcs;

      if (! vm->vmexec_ctrls2.XSAVES_XRSTORS()) {
        BX_ERROR(("%s in VMX guest: not allowed to use instruction !", i->getIaOpcodeNameShort()));
        exception(BX_UD_EXCEPTION, 0);
      }

      Bit64u requested_features = GET64_FROM_HI32_LO32(EDX, EAX);
      if (requested_features & BX_CPU_THIS_PTR msr.ia32_xss & vm->xss_exiting_bitmap)
        VMexit_Instruction(i, VMX_VMEXIT_XRSTORS);
    }
#endif
  }

  BX_DEBUG(("%s: restore processor state XCR0=0x%08x XSS=" FMT_LL "x", i->getIaOpcodeNameShort(), BX_CPU_THIS_PTR xcr0.get32(), BX_CPU_THIS_PTR msr.ia32_xss));

  bx_address eaddr = BX_CPU_RESOLVE_ADDR(i);
  bx_address laddr = get_laddr(i->seg(), eaddr);

#if BX_SUPPORT_ALIGNMENT_CHECK && BX_CPU_LEVEL >= 4
  if (BX_CPU_THIS_PTR alignment_check()) {
    if (laddr & 0x3) {
      BX_ERROR(("%s: access not aligned to 4-byte cause model specific #AC(0)", i->getIaOpcodeNameShort()));
      exception(BX_AC_EXCEPTION, 0);
    }
  }
#endif

  if (laddr & 0x3f) {
    BX_ERROR(("%s: access not aligned to 64-byte", i->getIaOpcodeNameShort()));
    exception(BX_GP_EXCEPTION, 0);
  }

  bx_address asize_mask = i->asize_mask();

  Bit64u xstate_bv = read_virtual_qword(i->seg(), (eaddr + 512) & asize_mask);
  Bit64u xcomp_bv = read_virtual_qword(i->seg(), (eaddr + 520) & asize_mask);
  Bit64u header3 = read_virtual_qword(i->seg(), (eaddr + 528) & asize_mask);

  if (header3 != 0) {
    BX_ERROR(("%s: Reserved header3 state is not '0", i->getIaOpcodeNameShort()));
    exception(BX_GP_EXCEPTION, 0);
  }

  bool compaction = (xcomp_bv & XSAVEC_COMPACTION_ENABLED) != 0;

  if (! BX_CPUID_SUPPORT_ISA_EXTENSION(BX_ISA_XSAVEC) || ! compaction) {
    if (xcomp_bv != 0) {
      BX_ERROR(("%s: Reserved header2 state is not '0", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }
  }

  Bit64u xcr0 = (Bit64u) BX_CPU_THIS_PTR xcr0.get32();
  if (xrstors)
    xcr0 |= BX_CPU_THIS_PTR msr.ia32_xss;

  if (! compaction) {
    if (xrstors) {
      BX_ERROR(("XRSTORS require compaction XCOMP_BV[63] to be set"));
      exception(BX_GP_EXCEPTION, 0);
    }

    if ((~xcr0 & xstate_bv) != 0) {
      BX_ERROR(("%s: Invalid xsave_bv state", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }
  }
  else {
    if ((~xcr0 & xcomp_bv & ~XSAVEC_COMPACTION_ENABLED) != 0) {
      BX_ERROR(("%s: Invalid xcomp_bv state", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }

    // XCOMP_BV[63] is the compaction flag, XSTATE_BV[63] must be 0
    if (xstate_bv & ~(xcomp_bv & ~XSAVEC_COMPACTION_ENABLED)) {
      BX_ERROR(("%s: xstate_bv set a bit which is not in xcomp_bv state", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }

    Bit64u header4 = read_virtual_qword(i->seg(), (eaddr + 536) & asize_mask);
    Bit64u header5 = read_virtual_qword(i->seg(), (eaddr + 544) & asize_mask);
    Bit64u header6 = read_virtual_qword(i->seg(), (eaddr + 552) & asize_mask);
    Bit64u header7 = read_virtual_qword(i->seg(), (eaddr + 560) & asize_mask);
    Bit64u header8 = read_virtual_qword(i->seg(), (eaddr + 568) & asize_mask);

    if (header4 | header5 | header6 | header7 | header8) {
      BX_ERROR(("%s: Reserved header4_header7 state is not '0", i->getIaOpcodeNameShort()));
      exception(BX_GP_EXCEPTION, 0);
    }
  }

  Bit32u requested_feature_bitmap = xcr0 & EAX;
  Bit64u format = (compaction) ? (xcomp_bv & ~XSAVEC_COMPACTION_ENABLED) : (~XSAVEC_COMPACTION_ENABLED);
  Bit32u restore_mask = xstate_bv & format;

  if (! requested_feature_bitmap) {
    BX_NEXT_INSTR(i);
    return;
  }

  // check that we would not fault while attempting to read, check that we can access last and first bytes of the XSAVE area
  // before any state is modified, touch the memory but no read actually occurs
  // in compacted format the components layout is defined by XCOMP_BV, not by RFBM
  if (compaction) {
    tickle_read_virtual(i->seg(), (eaddr + xsave_area_last_byte_compaction((Bit32u) xcomp_bv, requested_feature_bitmap) - 1) & asize_mask, 1);
    tickle_read_virtual(i->seg(), (eaddr + xsave_area_first_byte(requested_feature_bitmap & (Bit32u) xcomp_bv, true)) & asize_mask, 1);
  }
  else {
    tickle_read_virtual(i->seg(), (eaddr + xsave_area_last_byte(requested_feature_bitmap) - 1) & asize_mask, 1);
    tickle_read_virtual(i->seg(), (eaddr + xsave_area_first_byte(requested_feature_bitmap, false)) & asize_mask, 1);
  }

  /////////////////////////////////////////////////////////////////////////////
  // Legacy form of XRSTOR loads the MXCSR register from memory whenever the
  // RFBM[1](SSE) or RFBM[2](AVX) is set, regardless of the values of XSTATE_BV[1] and XSTATE_BV[2]
  // MXCSR is restored (and checked for reserved bits) before any other state is modified
  // For compaction form and XRSTORS, MXCSR is part of SSE state and handled together with it
  if ((requested_feature_bitmap & (BX_XCR0_SSE_MASK|BX_XCR0_YMM_MASK)) != 0 && ! compaction && ! xrstors)
  {
    xrstor_mxcsr_state(i, eaddr);
  }

  /////////////////////////////////////////////////////////////////////////////
  Bit32u init_components = (requested_feature_bitmap & ~restore_mask) | (requested_feature_bitmap & ~format);

  // first handle initialization and then restore
  for (unsigned feature = 0; feature < xcr0_t::BX_XCR0_LAST; feature++) {
    Bit32u feature_mask = (1 << feature);
    if (init_components & feature_mask) {
      if (xsave_restore[feature].xrstor_init_method == NULL)
        BX_ERROR(("%s: feature #%d requested to be initialized but not implemented !", i->getIaOpcodeNameShort(), feature));
      else
        CALL_XSAVE_FN(xsave_restore[feature].xrstor_init_method)();

      if (feature_mask == BX_XCR0_SSE_MASK) {
        if (compaction || xrstors)
          xrstor_init_mxcsr_state();
      }
    }
  }

  /////////////////////////////////////////////////////////////////////////////
  if ((requested_feature_bitmap & BX_XCR0_FPU_MASK) != 0)
  {
    if (restore_mask & BX_XCR0_FPU_MASK)
      xrstor_x87_state(i, eaddr);
  }

  /////////////////////////////////////////////////////////////////////////////
  if ((requested_feature_bitmap & BX_XCR0_SSE_MASK) != 0)
  {
    if (restore_mask & BX_XCR0_SSE_MASK) {
      xrstor_sse_state(i, eaddr+XSAVE_SSE_STATE_OFFSET);
      if (compaction || xrstors)
        xrstor_mxcsr_state(i, eaddr);
    }
  }

  if (compaction) {
    Bit32u offset = XSAVE_YMM_STATE_OFFSET;

    /////////////////////////////////////////////////////////////////////////////
    for (unsigned feature = xcr0_t::BX_XCR0_YMM_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
    {
      Bit32u feature_mask = (1 << feature);

      if (format & feature_mask)
        offset = xsave_offset_align64_if_needed(offset, feature);

      if ((requested_feature_bitmap & restore_mask & feature_mask) != 0) {
        bx_address feature_offset = (eaddr + offset) & asize_mask;

        if (xsave_restore[feature].xrstor_method == NULL)
          BX_ERROR(("%s: feature #%d requested to restore but not implemented !", i->getIaOpcodeNameShort(), feature));
        else
          CALL_XSAVE_FN(xsave_restore[feature].xrstor_method)(i, feature_offset);
      }

      if (format & feature_mask)
        offset += xsave_restore[feature].len;
    }
  }
  else {
    /////////////////////////////////////////////////////////////////////////////
    for (unsigned feature = xcr0_t::BX_XCR0_YMM_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
    {
      Bit32u feature_mask = (1 << feature);

      if ((requested_feature_bitmap & xstate_bv & feature_mask) != 0) {
        bx_address feature_offset = (eaddr + xsave_restore[feature].offset) & asize_mask;

        if (xsave_restore[feature].xrstor_method == NULL)
          BX_ERROR(("%s: feature #%d requested to restore but not implemented !", i->getIaOpcodeNameShort(), feature));
        else
          CALL_XSAVE_FN(xsave_restore[feature].xrstor_method)(i, feature_offset);
      }
    }
  }

#if BX_SUPPORT_PKEYS
  // take effect of changing the PKRU state
  if ((requested_feature_bitmap & BX_XCR0_PKRU_MASK) != 0) {
    set_PKeys(TMP32, BX_CPU_THIS_PTR pkrs);
  }
#endif

#endif // BX_CPU_LEVEL >= 6

  BX_NEXT_TRACE(i);
}

#if BX_CPU_LEVEL >= 6

// x87 state management //

#if BX_SUPPORT_FPU
Bit8u BX_CPU_C::pack_FPU_TW(Bit16u twd)
{
  Bit8u tag_byte = 0;

  if((twd & 0x0003) != 0x0003) tag_byte |= 0x01;
  if((twd & 0x000c) != 0x000c) tag_byte |= 0x02;
  if((twd & 0x0030) != 0x0030) tag_byte |= 0x04;
  if((twd & 0x00c0) != 0x00c0) tag_byte |= 0x08;
  if((twd & 0x0300) != 0x0300) tag_byte |= 0x10;
  if((twd & 0x0c00) != 0x0c00) tag_byte |= 0x20;
  if((twd & 0x3000) != 0x3000) tag_byte |= 0x40;
  if((twd & 0xc000) != 0xc000) tag_byte |= 0x80;

  return tag_byte;
}

Bit16u unpack_FPU_TW(const i387_t *i387, Bit16u tag_byte)
{
  Bit32u twd = 0;

  /*                                 FTW
   *
   * Note that the original format for FTW can be recreated from the stored
   * FTW valid bits and the stored 80-bit FP data (assuming the stored data
   * was not the contents of MMX registers) using the following table:

     | Exponent | Exponent | Fraction | J,M bits | FTW valid | x87 FTW |
     |  all 1s  |  all 0s  |  all 0s  |          |           |         |
     -------------------------------------------------------------------
     |    0     |    0     |    0     |    0x    |     1     | S    10 |
     |    0     |    0     |    0     |    1x    |     1     | V    00 |
     -------------------------------------------------------------------
     |    0     |    0     |    1     |    00    |     1     | S    10 |
     |    0     |    0     |    1     |    10    |     1     | V    00 |
     -------------------------------------------------------------------
     |    0     |    1     |    0     |    0x    |     1     | S    10 |
     |    0     |    1     |    0     |    1x    |     1     | S    10 |
     -------------------------------------------------------------------
     |    0     |    1     |    1     |    00    |     1     | Z    01 |
     |    0     |    1     |    1     |    10    |     1     | S    10 |
     -------------------------------------------------------------------
     |    1     |    0     |    0     |    1x    |     1     | S    10 |
     |    1     |    0     |    0     |    1x    |     1     | S    10 |
     -------------------------------------------------------------------
     |    1     |    0     |    1     |    00    |     1     | S    10 |
     |    1     |    0     |    1     |    10    |     1     | S    10 |
     -------------------------------------------------------------------
     |        all combinations above             |     0     | E    11 |

   *
   * The J-bit is defined to be the 1-bit binary integer to the left of
   * the decimal place in the significand.
   *
   * The M-bit is defined to be the most significant bit of the fractional
   * portion of the significand (i.e., the bit immediately to the right of
   * the decimal place). When the M-bit is the most significant bit of the
   * fractional portion  of the significand, it must be  0 if the fraction
   * is all 0's.
   */

  for(int index = 7;index >= 0; index--, twd <<= 2, tag_byte <<= 1)
  {
      if(tag_byte & 0x80) {
         const floatx80 &fpu_reg = i387->st_space[index];
         twd |= FPU_tagof(fpu_reg);
      }
      else {
         twd |= FPU_Tag_Empty;
      }
  }

  return (twd >> 2);
}

void BX_CPU_C::xsave_x87_state(bxInstruction_c *i, bx_address offset)
{
  BxPackedXmmRegister xmm;
  bx_address asize_mask = i->asize_mask();

  xmm.xmm16u(0) = BX_CPU_THIS_PTR the_i387.get_control_word();
  xmm.xmm16u(1) = BX_CPU_THIS_PTR the_i387.get_status_word();
  xmm.xmm16u(2) = pack_FPU_TW(BX_CPU_THIS_PTR the_i387.get_tag_word());

  /* x87 FPU Opcode (16 bits) */
  /* The lower 11 bits contain the FPU opcode, upper 5 bits are reserved */
  xmm.xmm16u(3) = BX_CPU_THIS_PTR the_i387.foo;

  /*
   * x87 FPU IP Offset (32/64 bits)
   * The contents of this field differ depending on the current
   * addressing mode (16/32/64 bit) when the FXSAVE instruction was executed:
   *   + 64-bit mode - 64-bit IP offset
   *   + 32-bit mode - 32-bit IP offset
   *   + 16-bit mode - low 16 bits are IP offset; high 16 bits are reserved.
   * x87 CS FPU IP Selector
   *   + 16 bit, in 16/32 bit mode only
   */
#if BX_SUPPORT_X86_64
  if (i->os64L()) {
    xmm.xmm64u(1) = (BX_CPU_THIS_PTR the_i387.fip);
  }
  else
#endif
  {
    xmm.xmm32u(2) = (Bit32u)(BX_CPU_THIS_PTR the_i387.fip);
    xmm.xmm32u(3) = x87_get_FCS();
  }

  write_virtual_xmmword(i->seg(), offset, &xmm);

  /*
   * x87 FPU Instruction Operand (Data) Pointer Offset (32/64 bits)
   * The contents of this field differ depending on the current
   * addressing mode (16/32 bit) when the FXSAVE instruction was executed:
   *   + 64-bit mode - 64-bit offset
   *   + 32-bit mode - 32-bit offset
   *   + 16-bit mode - low 16 bits are offset; high 16 bits are reserved.
   * x87 DS FPU Instruction Operand (Data) Pointer Selector
   *   + 16 bit, in 16/32 bit mode only
   */
#if BX_SUPPORT_X86_64
  if (i->os64L()) {
    write_virtual_qword(i->seg(), (offset + 16) & asize_mask, BX_CPU_THIS_PTR the_i387.fdp);
  }
  else
#endif
  {
    write_virtual_dword(i->seg(), (offset + 16) & asize_mask, (Bit32u) BX_CPU_THIS_PTR the_i387.fdp);
    write_virtual_dword(i->seg(), (offset + 20) & asize_mask, x87_get_FDS());
  }
  /* do not touch MXCSR state */

  /* store i387 register file */
  for(unsigned index=0; index < 8; index++)
  {
    const floatx80 &fp = BX_READ_FPU_REG(index);

    xmm.xmm64u(0) = fp.signif;
    xmm.xmm64u(1) = 0;
    xmm.xmm16u(4) = fp.signExp;

    write_virtual_xmmword(i->seg(), (offset+index*16+32) & asize_mask, &xmm);
  }
}

void BX_CPU_C::xrstor_x87_state(bxInstruction_c *i, bx_address offset)
{
  i387_t restore_i387;
  BxPackedXmmRegister xmm;
  bx_address asize_mask = i->asize_mask();

  // load FPU state from XSAVE area
  read_virtual_xmmword(i->seg(), offset, &xmm);

  restore_i387.cwd =  xmm.xmm16u(0);
  restore_i387.swd =  xmm.xmm16u(1);
  restore_i387.tos = (xmm.xmm16u(1) >> 11) & 0x07;

  /* always set bit 6 as '1 */
  restore_i387.cwd = (restore_i387.cwd & ~FPU_CW_Reserved_Bits) | 0x0040;

  /* Restore x87 FPU Opcode */
  /* The lower 11 bits contain the FPU opcode, upper 5 bits are reserved */
  restore_i387.foo = xmm.xmm16u(3) & 0x7FF;

  /* Restore x87 FPU IP */
#if BX_SUPPORT_X86_64
  if (i->os64L()) {
    restore_i387.fip = xmm.xmm64u(1);
    restore_i387.fcs = 0;
  }
  else
#endif
  {
    restore_i387.fip = xmm.xmm32u(2);
    restore_i387.fcs = xmm.xmm16u(6);
  }

  Bit32u tag_byte = xmm.xmmubyte(4);

  /* Restore x87 FPU DP */
  read_virtual_xmmword(i->seg(), (offset + 16) & asize_mask, &xmm);

#if BX_SUPPORT_X86_64
  if (i->os64L()) {
    restore_i387.fdp = xmm.xmm64u(0);
    restore_i387.fds = 0;
  }
  else
#endif
  {
    restore_i387.fdp = xmm.xmm32u(0);
    restore_i387.fds = xmm.xmm16u(2);
  }

  /* load i387 register file */
  for(unsigned index=0; index < 8; index++)
  {
    floatx80 reg;
    reg.signif  = read_virtual_qword(i->seg(), (offset+index*16+32) & asize_mask);
    reg.signExp = read_virtual_word (i->seg(), (offset+index*16+40) & asize_mask);

    // update tag only if it is not empty
    restore_i387.FPU_save_regi(reg,
              IS_TAG_EMPTY(index) ? FPU_Tag_Empty : FPU_tagof(reg), index);
  }

  /* Restore floating point tag word - see desription for FXRSTOR instruction */
  restore_i387.twd = unpack_FPU_TW(&restore_i387, tag_byte);

  BX_CPU_THIS_PTR the_i387 = restore_i387;

  /* check for unmasked exceptions */
  if (FPU_PARTIAL_STATUS & ~FPU_CONTROL_WORD & FPU_CW_Exceptions_Mask)
    set_unmasked_fpu_exception();
  else
    clear_unmasked_fpu_exception();
}

void BX_CPU_C::xrstor_init_x87_state(void)
{
  // initialize FPU with reset values
  BX_CPU_THIS_PTR the_i387.init();

  for (unsigned index=0;index<8;index++) {
    static floatx80 reg = { 0, 0 };
    BX_FPU_REG(index) = reg;
  }
}

bool BX_CPU_C::xsave_x87_state_xinuse(void)
{
  if (BX_CPU_THIS_PTR the_i387.get_control_word() != 0x037F ||
      BX_CPU_THIS_PTR the_i387.get_status_word() != 0 ||
      BX_CPU_THIS_PTR the_i387.get_tag_word() != 0xFFFF ||
      BX_CPU_THIS_PTR the_i387.foo != 0 ||
      BX_CPU_THIS_PTR the_i387.fip != 0 || BX_CPU_THIS_PTR the_i387.fcs != 0 ||
      BX_CPU_THIS_PTR the_i387.fdp != 0 || BX_CPU_THIS_PTR the_i387.fds != 0) return true;

  for (unsigned index=0;index<8;index++) {
    floatx80 reg = BX_FPU_REG(index);
    if (reg.signExp != 0 || reg.signif != 0) return true;
  }

  return false;
}
#endif

// MXCSR state management //

void BX_CPU_C::xsave_mxcsr_state(bxInstruction_c *i, bx_address eaddr)
{
  bx_address asize_mask = i->asize_mask();

  // store MXCSR
  write_virtual_dword(i->seg(), (eaddr + 24) & asize_mask, BX_MXCSR_REGISTER);
  write_virtual_dword(i->seg(), (eaddr + 28) & asize_mask, MXCSR_MASK);
}

void BX_CPU_C::xrstor_mxcsr_state(bxInstruction_c *i, bx_address eaddr)
{
  Bit32u new_mxcsr = read_virtual_dword(i->seg(), (eaddr + 24) & i->asize_mask());
  if(new_mxcsr & ~MXCSR_MASK) {
     BX_ERROR(("%s: corrupted MXCSR state restored new_mxcsr=0x%08x", i->getIaOpcodeNameShort(), new_mxcsr));
     exception(BX_GP_EXCEPTION, 0);
  }
  BX_MXCSR_REGISTER = new_mxcsr;
}

void BX_CPU_C::xrstor_init_mxcsr_state(void)
{
  BX_MXCSR_REGISTER = MXCSR_RESET;
}

// SSE state management //

void BX_CPU_C::xsave_sse_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  // save XMM8-XMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  /* store XMM register file */
  for(unsigned index=0; index < num_regs; index++) {
    write_virtual_xmmword(i->seg(), (offset + index*16) & asize_mask, &BX_READ_XMM_REG(index));
  }
}

void BX_CPU_C::xrstor_sse_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  // restore XMM8-XMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  // load SSE state from XSAVE area
  for(unsigned index=0; index < num_regs; index++) {
    read_virtual_xmmword(i->seg(), (offset+index*16) & asize_mask, &BX_READ_XMM_REG(index));
  }
}

void BX_CPU_C::xrstor_init_sse_state(void)
{
  // set XMM8-XMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  // initialize SSE with reset values
  for(unsigned index=0; index < num_regs; index++) {
    BX_CLEAR_XMM_REG(index);
  }
}

bool BX_CPU_C::xsave_sse_state_xinuse(void)
{
  // set XMM8-XMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  for(unsigned index=0; index < num_regs; index++) {
    const BxPackedXmmRegister *reg = &BX_XMM_REG(index);
    if (! is_clear(reg)) return true;
  }

  return false;
}

#if BX_SUPPORT_MPX
void BX_CPU_C::xsave_bndregs_state(bxInstruction_c *i, bx_address offset)
{
  sync_bndregs();

  bx_address asize_mask = i->asize_mask();

  for(unsigned index=0; index < 4; index++) {
    write_virtual_qword(i->seg(), (offset + index*16)     & asize_mask, BX_CPU_THIS_PTR bndl[index]);
    write_virtual_qword(i->seg(), (offset + index*16 + 8) & asize_mask, BX_CPU_THIS_PTR bndh[index]);
  }
}

void BX_CPU_C::xrstor_bndregs_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  for(unsigned index=0; index < 4; index++) {
    BX_CPU_THIS_PTR bndl[index] = read_virtual_qword(i->seg(), (offset + index*16)     & asize_mask);
    BX_CPU_THIS_PTR bndh[index] = read_virtual_qword(i->seg(), (offset + index*16 + 8) & asize_mask);
  }

  BX_CPU_THIS_PTR bndregs_clear = false;
}

void BX_CPU_C::xrstor_init_bndregs_state(void)
{
  for(unsigned index=0; index < 4; index++) {
    BX_CPU_THIS_PTR bndl[index] = BX_CPU_THIS_PTR bndh[index] = 0;
  }

  BX_CPU_THIS_PTR bndregs_clear = false;
}

bool BX_CPU_C::xsave_bndregs_state_xinuse(void)
{
  if (BX_CPU_THIS_PTR bndregs_clear) {
    xrstor_init_bndregs_state();
    return false; // BND0-3 were initialized by near branch
  }

  for(unsigned index=0; index < 4; index++) {
    if (BX_CPU_THIS_PTR bndl[index] || BX_CPU_THIS_PTR bndh[index])
      return true;
  }

  return false;
}

void BX_CPU_C::xsave_bndcfg_state(bxInstruction_c *i, bx_address offset)
{
  write_virtual_qword(i->seg(), offset,     BX_CPU_THIS_PTR bndcfg[1]);
  write_virtual_qword(i->seg(), offset + 8, BX_CPU_THIS_PTR bndstatus);
}

void BX_CPU_C::xrstor_bndcfg_state(bxInstruction_c *i, bx_address offset)
{
  BX_CPU_THIS_PTR bndcfg[1] = read_virtual_qword(i->seg(), offset);
  BX_CPU_THIS_PTR bndcfg[1] &= ~BX_CONST64(0xffc); // reset all reserved bits and force canonical
  BX_CPU_THIS_PTR bndcfg[1] = CanonicalizeAddress(BX_CPU_THIS_PTR bndcfg[1]);
  BX_CPU_THIS_PTR bndstatus = read_virtual_qword(i->seg(), offset + 8);

  handleBndModeChange(); // BNDCFGU.EN or BNDCFGU.BNDPRESERVE might change
}

void BX_CPU_C::xrstor_init_bndcfg_state(void)
{
  BX_CPU_THIS_PTR bndcfg[1] = BX_CPU_THIS_PTR bndstatus = 0;

  handleBndModeChange(); // BNDCFGU.EN might change
}

bool BX_CPU_C::xsave_bndcfg_state_xinuse(void)
{
  return BX_CPU_THIS_PTR bndcfg[1] != 0 || BX_CPU_THIS_PTR bndstatus != 0;
}
#endif

#if BX_SUPPORT_AVX

// YMM state management //

void BX_CPU_C::xsave_ymm_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  // save YMM8-YMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  /* store AVX state */
  for(unsigned index=0; index < num_regs; index++) {
    write_virtual_xmmword(i->seg(), (offset + index*16) & asize_mask, &BX_READ_AVX_REG_LANE(index, 1));
  }
}

void BX_CPU_C::xrstor_ymm_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  // restore YMM8-YMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  // load AVX state from XSAVE area
  for(unsigned index=0; index < num_regs; index++) {
    read_virtual_xmmword(i->seg(), (offset + index*16) & asize_mask, &BX_READ_AVX_REG_LANE(index, 1));
  }
}

void BX_CPU_C::xrstor_init_ymm_state(void)
{
  // set YMM8-YMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  // initialize ONLY upper part of AVX registers with reset values
  for(unsigned index=0; index < num_regs; index++) {
    BX_CPU_THIS_PTR vmm[index].vmm128(1).clear();
  }
}

bool BX_CPU_C::xsave_ymm_state_xinuse(void)
{
  // set YMM8-YMM15 only in 64-bit mode
  unsigned num_regs = long64_mode() ? 16 : 8;

  for(unsigned index=0; index < num_regs; index++) {
    const BxPackedXmmRegister *reg = &BX_READ_AVX_REG_LANE(index, 1);
    if (! is_clear(reg)) return true;
  }

  return false;
}

#if BX_SUPPORT_EVEX

// Opmask state management //

void BX_CPU_C::xsave_opmask_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  // save OPMASK state to XSAVE area
  for(unsigned index=0; index < 8; index++) {
    write_virtual_qword(i->seg(), (offset+index*8) & asize_mask, BX_READ_OPMASK(index));
  }
}

void BX_CPU_C::xrstor_opmask_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  // load opmask registers from XSAVE area
  for(unsigned index=0; index < 8; index++) {
    Bit64u opmask = read_virtual_qword(i->seg(), (offset+index*8) & asize_mask);
    BX_WRITE_OPMASK(index, opmask);
  }
}

void BX_CPU_C::xrstor_init_opmask_state(void)
{
  // initialize opmask registers with reset values
  for(unsigned index=0; index < 8; index++) {
    BX_WRITE_OPMASK(index, 0);
  }
}

bool BX_CPU_C::xsave_opmask_state_xinuse(void)
{
  for(unsigned index=0; index < 8; index++) {
    if (BX_READ_OPMASK(index)) return true;
  }

  return false;
}

// ZMM_HI256 (upper part of zmm0..zmm15 registers) state management //

// In 64-bit mode, ZMM_Hi256 state is in its initial configuration if each of ZMM0_H-ZMM15_H is 0.
// Outside 64-bit mode, ZMM_Hi256 state is in its initial configuration if each of ZMM0_H-ZMM7_H is 0.
// An execution of XRSTOR or XRSTORS outside 64-bit mode does not update ZMM8_H-ZMM15_H.

void BX_CPU_C::xsave_zmm_hi256_state(bxInstruction_c *i, bx_address offset)
{
  unsigned num_regs = long64_mode() ? 16 : 8;

  bx_address asize_mask = i->asize_mask();

  // save upper part of ZMM registers to XSAVE area
  for(unsigned index=0; index < num_regs; index++) {
    write_virtual_ymmword(i->seg(), (offset+index*32) & asize_mask, &BX_READ_ZMM_REG_HI(index));
  }
}

void BX_CPU_C::xrstor_zmm_hi256_state(bxInstruction_c *i, bx_address offset)
{
  unsigned num_regs = long64_mode() ? 16 : 8;

  bx_address asize_mask = i->asize_mask();

  // load upper part of ZMM registers from XSAVE area
  for(unsigned index=0; index < num_regs; index++) {
    read_virtual_ymmword(i->seg(), (offset+index*32) & asize_mask, &BX_READ_ZMM_REG_HI(index));
  }
}

void BX_CPU_C::xrstor_init_zmm_hi256_state(void)
{
  unsigned num_regs = long64_mode() ? 16 : 8;

  // initialize upper part of ZMM registers with reset values
  for(unsigned index=0; index < num_regs; index++) {
    BX_CLEAR_AVX_HIGH256(index);
  }
}

bool BX_CPU_C::xsave_zmm_hi256_state_xinuse(void)
{
  unsigned num_regs = long64_mode() ? 16 : 8;

  for(unsigned index=0; index < num_regs; index++) {
    for (unsigned n=2; n < 4; n++) {
      const BxPackedXmmRegister *reg = &BX_READ_AVX_REG_LANE(index, n);
      if (! is_clear(reg)) return true;
    }
  }

  return false;
}

// HI_ZMM (zmm15..zmm31) state management //

// In 64-bit mode, Hi16_ZMM state is in its initial configuration if each of ZMM16-ZMM31 is 0.
// Outside 64-bit mode, Hi16_ZMM state is always in its initial configuration.
// An execution of XRSTOR or XRSTORS outside 64-bit mode does not update ZMM16-ZMM31.

void BX_CPU_C::xsave_hi_zmm_state(bxInstruction_c *i, bx_address offset)
{
  if (!long64_mode()) return;

  bx_address asize_mask = i->asize_mask();

  // save high ZMM state to XSAVE area
  for(unsigned index=0; index < 16; index++) {
    write_virtual_zmmword(i->seg(), (offset+index*64) & asize_mask, &BX_READ_AVX_REG(index+16));
  }
}

void BX_CPU_C::xrstor_hi_zmm_state(bxInstruction_c *i, bx_address offset)
{
  if (!long64_mode()) return;

  bx_address asize_mask = i->asize_mask();

  // load high ZMM state from XSAVE area
  for(unsigned index=0; index < 16; index++) {
    read_virtual_zmmword(i->seg(), (offset+index*64) & asize_mask, &BX_READ_AVX_REG(index+16));
  }
}

void BX_CPU_C::xrstor_init_hi_zmm_state(void)
{
  if (!long64_mode()) return;

  // initialize high ZMM registers with reset values
  for(unsigned index=16; index < 32; index++) {
    BX_CLEAR_AVX_REG(index);
  }
}

bool BX_CPU_C::xsave_hi_zmm_state_xinuse(void)
{
  // Outside 64-bit mode, Hi16_ZMM state is always in its initial configuration
  if (!long64_mode()) return false;

  for(unsigned index=16; index < 32; index++) {
    for (unsigned n=0; n < 4; n++) {
      const BxPackedXmmRegister *reg = &BX_READ_AVX_REG_LANE(index, n);
      if (! is_clear(reg)) return true;
    }
  }

  return false;
}
#endif // BX_SUPPORT_EVEX

#endif // BX_SUPPORT_AVX

#if BX_SUPPORT_PKEYS
// PKRU state management //
void BX_CPU_C::xsave_pkru_state(bxInstruction_c *i, bx_address offset)
{
  write_virtual_dword(i->seg(), offset, BX_CPU_THIS_PTR pkru);
}

void BX_CPU_C::xrstor_pkru_state(bxInstruction_c *i, bx_address offset)
{
  // just write the pkru to TMP register for now and don't call set_PKeys
  // calling it will take immediate effect on all future memory accesses including load of other XRSTOR components
  TMP32 = read_virtual_dword(i->seg(), offset);
}

void BX_CPU_C::xrstor_init_pkru_state(void)
{
  // just write the pkru to TMP register for now and don't call set_PKeys
  // calling it will take immediate effect on all future memory accesses including load of other XRSTOR components
  TMP32 = 0;
}

bool BX_CPU_C::xsave_pkru_state_xinuse(void)
{
  return (BX_CPU_THIS_PTR pkru != 0);
}
#endif

#if BX_SUPPORT_CET
// CET U state management //
void BX_CPU_C::xsave_cet_u_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  write_virtual_qword(i->seg(), offset, BX_CPU_THIS_PTR msr.ia32_cet_control[1]);
  write_virtual_qword(i->seg(), (offset + 8) & asize_mask, BX_CPU_THIS_PTR msr.ia32_pl_ssp[3]);
}

void BX_CPU_C::xrstor_cet_u_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  Bit64u ctrl = read_virtual_qword(i->seg(), offset);
  Bit64u ia32_pl3_ssp = read_virtual_qword(i->seg(), (offset + 8) & asize_mask);

  // XRSTOR on CET state does all reserved bits and canonicality check like WRMSR would do
  if (!wrmsr(BX_MSR_IA32_U_CET, ctrl))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_PL3_SSP, ia32_pl3_ssp))
    exception(BX_GP_EXCEPTION, 0);
}

void BX_CPU_C::xrstor_init_cet_u_state(void)
{
  BX_CPU_THIS_PTR msr.ia32_cet_control[1] = 0;
  BX_CPU_THIS_PTR msr.ia32_pl_ssp[3] = 0;
}

bool BX_CPU_C::xsave_cet_u_state_xinuse(void)
{
  return BX_CPU_THIS_PTR msr.ia32_cet_control[1] != 0 ||
         BX_CPU_THIS_PTR msr.ia32_pl_ssp[3] != 0;
}

// CET S state management //
void BX_CPU_C::xsave_cet_s_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  write_virtual_qword(i->seg(),  offset,                    BX_CPU_THIS_PTR msr.ia32_pl_ssp[0]);
  write_virtual_qword(i->seg(), (offset +  8) & asize_mask, BX_CPU_THIS_PTR msr.ia32_pl_ssp[1]);
  write_virtual_qword(i->seg(), (offset + 16) & asize_mask, BX_CPU_THIS_PTR msr.ia32_pl_ssp[2]);
}

void BX_CPU_C::xrstor_cet_s_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  Bit64u ia32_pl0_ssp = read_virtual_qword(i->seg(),  offset);
  Bit64u ia32_pl1_ssp = read_virtual_qword(i->seg(), (offset +  8) & asize_mask);
  Bit64u ia32_pl2_ssp = read_virtual_qword(i->seg(), (offset + 16) & asize_mask);

  // XRSTOR on CET state does all reserved bits and canonicality check like WRMSR would do
  if (!wrmsr(BX_MSR_IA32_PL0_SSP, ia32_pl0_ssp))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_PL1_SSP, ia32_pl1_ssp))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_PL2_SSP, ia32_pl2_ssp))
    exception(BX_GP_EXCEPTION, 0);
}

void BX_CPU_C::xrstor_init_cet_s_state(void)
{
  for (unsigned n=0;n<3;n++)
    BX_CPU_THIS_PTR msr.ia32_pl_ssp[n] = 0;
}

bool BX_CPU_C::xsave_cet_s_state_xinuse(void)
{
  for (unsigned n=0;n<3;n++)
    if (BX_CPU_THIS_PTR msr.ia32_pl_ssp[n])
        return true;

  return false;
}
#endif

#if BX_SUPPORT_UINTR
void BX_CPU_C::xsave_uintr_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  write_virtual_qword(i->seg(),  offset,                    BX_CPU_THIS_PTR uintr.ui_handler);
  write_virtual_qword(i->seg(), (offset +  8) & asize_mask, BX_CPU_THIS_PTR uintr.stack_adjust);

  Bit64u misc = BX_CPU_THIS_PTR uintr.misc;
  if (BX_CPU_THIS_PTR uintr.UIF)
    misc |= BX_CONST64(0x8000000000000000);
  write_virtual_qword(i->seg(), (offset + 16) & asize_mask, misc);

  write_virtual_qword(i->seg(), (offset + 24) & asize_mask, BX_CPU_THIS_PTR uintr.upid_addr);
  write_virtual_qword(i->seg(), (offset + 32) & asize_mask, BX_CPU_THIS_PTR uintr.uirr);
  write_virtual_qword(i->seg(), (offset + 40) & asize_mask, BX_CPU_THIS_PTR uintr.uitt_addr);

  BX_CPU_THIS_PTR uintr.set_uinv(0);
}

void BX_CPU_C::xrstor_uintr_state(bxInstruction_c *i, bx_address offset)
{
  if (BX_CPU_THIS_PTR uintr.get_uinv()) {
    BX_ERROR(("Attempting to restore UINTR state when UINTR.UINV is set: #GP(0)"));
    exception(BX_GP_EXCEPTION, 0);
  }

  BX_CPU_THIS_PTR uintr.set_uinv(0); // will be restored and overwritten, should stay '0 in case of any fault

  bx_address asize_mask = i->asize_mask();

  Bit64u ui_handler   = read_virtual_qword(i->seg(),  offset);
  Bit64u stack_adjust = read_virtual_qword(i->seg(), (offset +  8) & asize_mask);
  Bit64u misc         = read_virtual_qword(i->seg(), (offset + 16) & asize_mask);
  bool UIF = (misc >> 63) != 0;
  misc &= ~BX_CONST64(0x8000000000000000); // clear UIF
  Bit64u upid_addr    = read_virtual_qword(i->seg(), (offset + 24) & asize_mask);
  Bit64u uirr         = read_virtual_qword(i->seg(), (offset + 32) & asize_mask);
  Bit64u uitt_addr    = read_virtual_qword(i->seg(), (offset + 40) & asize_mask);

  // XRSTOR on UINTR state does all reserved bits and canonicality check like WRMSR would do
  if (!wrmsr(BX_MSR_IA32_UINTR_HANDLER, ui_handler))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_UINTR_STACKADJUST, stack_adjust))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_UINTR_PD, upid_addr))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_UINTR_TT, uitt_addr))
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_UINTR_MISC, misc))   // make sure all faults happen before
    exception(BX_GP_EXCEPTION, 0);
  if (!wrmsr(BX_MSR_IA32_UINTR_RR, uirr))
    exception(BX_GP_EXCEPTION, 0);

  BX_CPU_THIS_PTR uintr.UIF = UIF;
  uintr_control(); // potentially enable user interrupt delivery
}

void BX_CPU_C::xrstor_init_uintr_state(void)
{
  BX_CPU_THIS_PTR uintr.ui_handler = 0;
  BX_CPU_THIS_PTR uintr.stack_adjust = 0;
  BX_CPU_THIS_PTR uintr.misc = 0;
  BX_CPU_THIS_PTR uintr.UIF = 0;
  BX_CPU_THIS_PTR uintr.upid_addr = 0;
  BX_CPU_THIS_PTR uintr.uitt_addr = 0;
  BX_CPU_THIS_PTR uintr.uirr = 0;

  uintr_uirr_update(); // UIRR = 0, cease recognition of any pending user interrupt
  uintr_control();     // UIF = 0, disable user interrupt delivery
}

bool BX_CPU_C::xsave_uintr_state_xinuse(void)
{
  return BX_CPU_THIS_PTR uintr.ui_handler != 0 ||
         BX_CPU_THIS_PTR uintr.stack_adjust != 0 ||
         BX_CPU_THIS_PTR uintr.misc != 0 ||
         BX_CPU_THIS_PTR uintr.UIF != 0 ||
         BX_CPU_THIS_PTR uintr.upid_addr != 0 ||
         BX_CPU_THIS_PTR uintr.uitt_addr != 0 ||
         BX_CPU_THIS_PTR uintr.uirr != 0;
}
#endif

#if BX_SUPPORT_AMX

#include "avx/amx.h"

// TILECFG state management //
void BX_CPU_C::xsave_tilecfg_state(bxInstruction_c *i, bx_address offset)
{
  BxPackedAvxRegister tilecfg;
  tilecfg.clear();

  if (BX_CPU_THIS_PTR amx->tiles_configured()) {
    tilecfg.vmmubyte(0) = BX_CPU_THIS_PTR amx->palette_id;

    // palette 2 (ACE): bytes 1-63 are reserved and must be zero
    if (BX_CPU_THIS_PTR amx->palette_id == 1) {
      tilecfg.vmmubyte(1) = BX_CPU_THIS_PTR amx->start_row;

      for (unsigned n=0; n < 8; n++) {
        tilecfg.vmm16u(8+n)    = BX_CPU_THIS_PTR amx->tilecfg[n].bytes_per_row;
        tilecfg.vmmubyte(48+n) = BX_CPU_THIS_PTR amx->tilecfg[n].rows;
      }
    }
  }

  write_virtual_zmmword(i->seg(), offset, &tilecfg);
}

void BX_CPU_C::xrstor_tilecfg_state(bxInstruction_c *i, bx_address offset)
{
  BxPackedAvxRegister tilecfg;
  read_virtual_zmmword(i->seg(), offset, &tilecfg);

  // XRSTOR doesn't #GP on unsupported TILECFG value, it initializes the register instead
  // XRSTOR doesn't modify TILEDATA and SCALEDATA unless loading them from memory
  if (!configure_tiles(i, tilecfg))
    BX_CPU_THIS_PTR amx->init_tilecfg();

  handleAmxPaletteChange();
}

void BX_CPU_C::xrstor_init_tilecfg_state(void)
{
  BX_CPU_THIS_PTR amx->init_tilecfg();
  handleAmxPaletteChange();
}

bool BX_CPU_C::xsave_tilecfg_state_xinuse(void)
{
  return BX_CPU_THIS_PTR amx->tiles_configured();
}

// TILEDATA state management //
void BX_CPU_C::xsave_tiledata_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  for (unsigned tile=0; tile < BX_TILE_REGISTERS; tile++) {
    for (unsigned row=0; row < BX_TILE_MAX_ROWS; row++) {
      write_virtual_zmmword(i->seg(), (offset+(tile*BX_TILE_MAX_ROWS+row)*64) & asize_mask, &(BX_CPU_THIS_PTR amx->tile[tile].row[row]));
    }
  }
}

void BX_CPU_C::xrstor_tiledata_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  for (unsigned tile=0; tile < BX_TILE_REGISTERS; tile++) {
    for (unsigned row=0; row < BX_TILE_MAX_ROWS; row++) {
      read_virtual_zmmword(i->seg(), (offset+(tile*BX_TILE_MAX_ROWS+row)*64) & asize_mask, &(BX_CPU_THIS_PTR amx->tile[tile].row[row]));
    }
    BX_CPU_THIS_PTR amx->set_tile_used(tile);
  }
}

void BX_CPU_C::xrstor_init_tiledata_state(void)
{
  for (unsigned tile=0; tile < BX_TILE_REGISTERS; tile++) {
    BX_CPU_THIS_PTR amx->tile[tile].clear();
    BX_CPU_THIS_PTR amx->clear_tile_used(tile);
  }
}

bool BX_CPU_C::xsave_tiledata_state_xinuse(void)
{
  return (BX_CPU_THIS_PTR amx->tile_use_tracker != 0);  // not in use if all tiles are zero
}

// SCALEDATA state management //
void BX_CPU_C::xsave_scaledata_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  write_virtual_zmmword(i->seg(), offset,                     &(BX_CPU_THIS_PTR amx->scaledata.scale[0]));
  write_virtual_zmmword(i->seg(), (offset + 64) & asize_mask, &(BX_CPU_THIS_PTR amx->scaledata.scale[1]));
}

void BX_CPU_C::xrstor_scaledata_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  read_virtual_zmmword(i->seg(), offset,                     &(BX_CPU_THIS_PTR amx->scaledata.scale[0]));
  read_virtual_zmmword(i->seg(), (offset + 64) & asize_mask, &(BX_CPU_THIS_PTR amx->scaledata.scale[1]));
}

void BX_CPU_C::xrstor_init_scaledata_state(void)
{
  BX_CPU_THIS_PTR amx->bsr_clear();
}

bool BX_CPU_C::xsave_scaledata_state_xinuse(void)
{
  const AMX::SCALEDATA &scaledata = BX_CPU_THIS_PTR amx->scaledata;

  for (unsigned n=0; n < 8; n++) {
    if (scaledata.scale[0].vmm64u(n) != BX_CONST64(0x7F7F7F7F7F7F7F7F) ||
        scaledata.scale[1].vmm64u(n) != BX_CONST64(0x7F7F7F7F7F7F7F7F)) return true;
  }

  return false;
}
#endif // BX_SUPPORT_AMX

#if BX_SUPPORT_APX

void BX_CPU_C::xsave_apx_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  for(unsigned index=0; index < 16; index++) {
    write_virtual_qword(i->seg(), (offset+index*8) & asize_mask, BX_READ_64BIT_REG(index+16));
  }
}

void BX_CPU_C::xrstor_apx_state(bxInstruction_c *i, bx_address offset)
{
  bx_address asize_mask = i->asize_mask();

  for(unsigned index=0; index < 16; index++) {
    Bit64u val64 = read_virtual_qword(i->seg(), (offset+index*8) & asize_mask);
    BX_WRITE_64BIT_REG(index+16, val64);
  }
}

void BX_CPU_C::xrstor_init_apx_state(void)
{
  // initialize APX registers with reset values
  for(unsigned index=16; index < 32; index++) {
    BX_WRITE_64BIT_REG(index, 0);
  }
}

bool BX_CPU_C::xsave_apx_state_xinuse(void)
{
  for(unsigned index=16; index < 32; index++) {
    if (BX_READ_64BIT_REG(index)) return true;
  }

  return false;
}

#endif

Bit32u BX_CPU_C::get_xinuse_vector(Bit32u requested_feature_bitmap)
{
  Bit32u xinuse = 0;

  /////////////////////////////////////////////////////////////////////////////
  for (unsigned feature = xcr0_t::BX_XCR0_FPU_BIT; feature < xcr0_t::BX_XCR0_LAST; feature++)
  {
    Bit32u feature_mask = (1 << feature);

    if ((requested_feature_bitmap & feature_mask) != 0)
    {
      if (xsave_restore[feature].xstate_in_use_method == NULL) {
        BX_ERROR(("get_xinuse_vector(0x%08x): feature #%d requested but not implemented !", requested_feature_bitmap, feature));
        continue;
      }

      BX_ASSERT(xsave_restore[feature].xstate_in_use_method);
      if (CALL_XSAVE_FN(xsave_restore[feature].xstate_in_use_method)())
        xinuse |= feature_mask;
    }
  }

  /////////////////////////////////////////////////////////////////////////////
  if (requested_feature_bitmap & BX_XCR0_SSE_MASK) {
    if (BX_MXCSR_REGISTER != MXCSR_RESET)
      xinuse |= BX_XCR0_SSE_MASK;
  }

  return xinuse;
}

#endif // BX_CPU_LEVEL >= 6

/* 0F 01 D0 */
void BX_CPP_AttrRegparmN(1) BX_CPU_C::XGETBV(bxInstruction_c *i)
{
#if BX_CPU_LEVEL >= 6
  if(! BX_CPU_THIS_PTR cr4.get_OSXSAVE()) {
    BX_ERROR(("XGETBV: OSXSAVE feature is not enabled in CR4!"));
    exception(BX_UD_EXCEPTION, 0);
  }

  // For now hardcoded handle only XCR0 register, it should take a few
  // years until extension will be required

  if (ECX != 0) {
    if (ECX == 1 && BX_CPUID_SUPPORT_ISA_EXTENSION(BX_ISA_XSAVEC)) {
      // Executing XGETBV with ECX = 1 returns in EDX:EAX the logical-AND of XCR0
      // and the current value of the XINUSE state-component bitmap.
      // If XINUSE[i]=0, state component [i] is in its initial configuration.
      RDX = 0;
      RAX = get_xinuse_vector(BX_CPU_THIS_PTR xcr0.get32());
    }
    else {
      BX_ERROR(("XGETBV: Invalid XCR%d register", ECX));
      exception(BX_GP_EXCEPTION, 0);
    }
  }
  else {
    RDX = 0;
    RAX = BX_CPU_THIS_PTR xcr0.get32();
  }
#endif

  BX_NEXT_INSTR(i);
}

/* 0F 01 D1 */
void BX_CPP_AttrRegparmN(1) BX_CPU_C::XSETBV(bxInstruction_c *i)
{
#if BX_CPU_LEVEL >= 6
  if(! BX_CPU_THIS_PTR cr4.get_OSXSAVE()) {
    BX_ERROR(("XSETBV: OSXSAVE feature is not enabled in CR4!"));
    exception(BX_UD_EXCEPTION, 0);
  }

#if BX_SUPPORT_SVM
  if (BX_CPU_THIS_PTR in_svm_guest) {
    if (SVM_INTERCEPT(SVM_INTERCEPT1_XSETBV)) Svm_Vmexit(SVM_VMEXIT_XSETBV);
  }
#endif

  // CPL is always 3 in vm8086 mode
  if (/* v8086_mode() || */ CPL != 0) {
    BX_ERROR(("XSETBV: The current priveledge level is not 0"));
    exception(BX_GP_EXCEPTION, 0);
  }

#if BX_SUPPORT_VMX
  if (BX_CPU_THIS_PTR in_vmx_guest) {
    VMexit(VMX_VMEXIT_XSETBV, 0);
  }
#endif

  // For now hardcoded handle only XCR0 register, it should take a few
  // years until extension will be required
  if (ECX != 0) {
    BX_ERROR(("XSETBV: Invalid XCR%d register", ECX));
    exception(BX_GP_EXCEPTION, 0);
  }

  if (EDX != 0 || (EAX & ~BX_CPU_THIS_PTR xcr0_suppmask) != 0 || (EAX & BX_XCR0_FPU_MASK) == 0) {
    BX_ERROR(("XSETBV: Attempt to change reserved bits"));
    exception(BX_GP_EXCEPTION, 0);
  }

#if BX_SUPPORT_MPX
  if ((EAX & (BX_XCR0_BNDREGS_MASK | BX_XCR0_BNDCFG_MASK))) {
    Bit32u bnd_state = (BX_XCR0_BNDREGS_MASK | BX_XCR0_BNDCFG_MASK);
    if ((EAX & bnd_state) != bnd_state) {
      BX_ERROR(("XSETBV: Illegal attempt to enable BND state"));
      exception(BX_GP_EXCEPTION, 0);
    }
  }
#endif

#if BX_SUPPORT_AVX
  if ((EAX & (BX_XCR0_YMM_MASK | BX_XCR0_SSE_MASK)) == BX_XCR0_YMM_MASK) {
    BX_ERROR(("XSETBV: Attempt to enable AVX without SSE"));
    exception(BX_GP_EXCEPTION, 0);
  }
#endif

#if BX_SUPPORT_EVEX
  if (EAX & (BX_XCR0_OPMASK_MASK | BX_XCR0_ZMM_HI256_MASK | BX_XCR0_HI_ZMM_MASK)) {
    Bit32u avx512_state_mask = (BX_XCR0_FPU_MASK | BX_XCR0_SSE_MASK | BX_XCR0_YMM_MASK | BX_XCR0_OPMASK_MASK | BX_XCR0_ZMM_HI256_MASK | BX_XCR0_HI_ZMM_MASK);
    if ((EAX & avx512_state_mask) != avx512_state_mask) {
      BX_ERROR(("XSETBV: Illegal attempt to enable AVX-512 state"));
      exception(BX_GP_EXCEPTION, 0);
    }
  }
#endif

#if BX_SUPPORT_AMX
  // TILECFG, TILEDATA, SCALEDATA all require both TILECFG and TILEDATA to be set
  if (EAX & (BX_XCR0_XTILE_BITS_MASK | BX_XCR0_SCALEDATA_MASK)) {
    if ((EAX & BX_XCR0_XTILE_BITS_MASK) != BX_XCR0_XTILE_BITS_MASK) {
      BX_ERROR(("XSETBV: Illegal attempt to enable AMX state"));
      exception(BX_GP_EXCEPTION, 0);
    }
  }
#endif

  BX_CPU_THIS_PTR xcr0.set32(EAX);

#if BX_SUPPORT_AVX
  handleAvxModeChange();
#endif
#if BX_SUPPORT_MPX
  handleBndModeChange();
#endif

#endif // BX_CPU_LEVEL >= 6

  BX_NEXT_TRACE(i);
}
