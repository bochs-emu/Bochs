/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//  Copyright (C) 2019-2026  The Bochs Project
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
/////////////////////////////////////////////////////////////////////////

#ifndef BX_MSR_H
#define BX_MSR_H

class bx_list_c;

// optional per-MSR value check, returns true if the value is valid (otherwise WRMSR causes #GP)
typedef bool (*MSR_Valid_Value_Check)(Bit64u val);

class MSR_Descriptor {
private:
  const char *msrname;
  unsigned cpu_feature;
  bool enabled;    // false if the MSR is not present in current cpu configuration
  bool readonly;   // any write causes #GP
  Bit64u reserved; // writing 1 to reserved bit causes #GP
  Bit64u ignored;  // writes to ignored bits are ignored, the bits keep their previous value

public:
  MSR_Descriptor(const char *name, unsigned feature, Bit64u reserved_bits = 0, Bit64u ignored_bits = 0): msrname(name), cpu_feature(feature), enabled(true), readonly(false), reserved(reserved_bits), ignored(ignored_bits) {}
  virtual ~MSR_Descriptor() {}

  const char* get_name() const { return msrname; }
  unsigned get_cpu_feature() const { return cpu_feature; }
  // read only MSR is different from MSR with all bits reserved, the later still allows writing zero
  bool read_only() const { return readonly; }

  void disable() { enabled = false; }
  bool is_enabled() const { return enabled; }

  void set_reserved_bits(Bit64u reserved_bits) { reserved = reserved_bits; }
  void set_read_only(bool ro = true) { readonly = ro; }

  Bit64u get_reserved_bits() const { return reserved; }
  bool check_reserved_bits_violation(Bit64u value) const { return value & reserved; }

  Bit64u get_ignored_bits() const { return ignored; }
  // ignored bits of the new value are replaced by their old value
  Bit64u merge_ignored_bits(Bit64u new_val, Bit64u old_val) const { return (new_val & ~ignored) | (old_val & ignored); }

  // generic MSR access interface, called by RDMSR/WRMSR after feature and reserved bits checks
  // return false to signal #GP
  virtual bool get(Bit64u *val) { return false; }
  virtual bool set(Bit64u val) { return false; }

  // called on every cpu reset, source is BX_RESET_HARDWARE or BX_RESET_SOFTWARE (INIT)
  virtual void reset(unsigned source) {}

  // MSR descriptors holding their own state register it for save/restore
  virtual void register_state(bx_list_c *parent) {}
};

typedef MSR_Descriptor* MSR_DescriptorPtr;

// read only MSR with constant value
class ConstMSR : public MSR_Descriptor {
private:
  Bit64u value;

public:
  ConstMSR(const char *name, unsigned feature, Bit64u val): MSR_Descriptor(name, feature), value(val) { set_read_only(); }

  virtual bool get(Bit64u *val) {
    *val = value;
    return true;
  }
};

// write only MSR, read causes #GP, written value is not remembered
class WriteOnlyMSR : public MSR_Descriptor {
public:
  WriteOnlyMSR(const char *name, unsigned feature, Bit64u reserved_bits = 0): MSR_Descriptor(name, feature, reserved_bits) {}

  // get() is not overridden, read of write only MSR returns false (#GP)

  virtual bool set(Bit64u val) {
    return true;
  }
};

// MSR which value is stored in Bit64u variable inside BX_CPU_C, accessed through a pointer
class VarMSR : public MSR_Descriptor {
private:
  Bit64u *var;
  MSR_Valid_Value_Check is_valid; // NULL - no extra validation

public:
  VarMSR(const char *name, unsigned feature, Bit64u *cpu_var, Bit64u reserved_bits = 0, MSR_Valid_Value_Check check = NULL, Bit64u ignored_bits = 0):
     MSR_Descriptor(name, feature, reserved_bits, ignored_bits), var(cpu_var), is_valid(check) {}

  virtual bool get(Bit64u *val) {
    *val = *var;
    return true;
  }

  virtual bool set(Bit64u val) {
    val = merge_ignored_bits(val, *var);
    if (is_valid && ! is_valid(val)) return false;
    *var = val;
    return true;
  }
};

enum MSR_Register {
  BX_MSR_TSC            = 0x010,
  BX_MSR_PLATFORM_ID    = 0x017,
  BX_MSR_APICBASE       = 0x01b,

#if BX_SUPPORT_X86_64
  BX_MSR_IA32_USER_MSR_CTL = 0x01c,
#endif

  BX_MSR_CORE_THREAD_COUNT = 0x035,

  BX_MSR_TSC_ADJUST     = 0x03b,
  BX_MSR_TSC_DEADLINE   = 0x6e0,

  BX_MSR_IA32_BARRIER   = 0x02f,

  BX_MSR_IA32_UMWAIT_CONTROL    = 0x0e1,

  BX_MSR_IA32_SPEC_CTRL         = 0x048,
  BX_MSR_IA32_PRED_CMD          = 0x049,
  BX_MSR_IA32_CORE_CAPABILITIES = 0x0cf,
  BX_MSR_IA32_ARCH_CAPABILITIES = 0x10a,
  BX_MSR_IA32_FLUSH_CMD         = 0x10b,

  BX_MSR_IA32_MPERF = 0xe7,
  BX_MSR_IA32_APERF = 0xe8,

#if BX_CPU_LEVEL >= 6
  BX_MSR_IA32_BIOS_SIGN_ID = 0x08b,
  BX_MSR_SYSENTER_CS  = 0x174,
  BX_MSR_SYSENTER_ESP = 0x175,
  BX_MSR_SYSENTER_EIP = 0x176,
  BX_MSR_MCG_CAP      = 0x179,
  BX_MSR_MCG_STATUS   = 0x17a,
#endif

  BX_MSR_IA32_XFD = 0x1c4,
  BX_MSR_IA32_XFD_ERROR = 0x1c5,

#if BX_SUPPORT_X86_64
  BX_MSR_IA32_FRED_RSP0    = 0x1cc,
  BX_MSR_IA32_FRED_RSP1    = 0x1cd,
  BX_MSR_IA32_FRED_RSP2    = 0x1ce,
  BX_MSR_IA32_FRED_RSP3    = 0x1cf,
  BX_MSR_IA32_FRED_STKLVLS = 0x1d0,
  BX_MSR_IA32_FRED_SSP1    = 0x1d1,
  BX_MSR_IA32_FRED_SSP2    = 0x1d2,
  BX_MSR_IA32_FRED_SSP3    = 0x1d3,
  BX_MSR_IA32_FRED_CONFIG  = 0x1d4,
#endif

  BX_MSR_DEBUGCTLMSR      = 0x1d9,
  BX_MSR_LASTBRANCHFROMIP = 0x1db,
  BX_MSR_LASTBRANCHTOIP   = 0x1dc,
  BX_MSR_LASTINTOIP       = 0x1dd,

#if BX_CPU_LEVEL >= 6
  BX_MSR_MTRRCAP          = 0x0fe,
  BX_MSR_MTRRPHYSBASE0    = 0x200,
  BX_MSR_MTRRPHYSMASK0    = 0x201,
  BX_MSR_MTRRPHYSBASE1    = 0x202,
  BX_MSR_MTRRPHYSMASK1    = 0x203,
  BX_MSR_MTRRPHYSBASE2    = 0x204,
  BX_MSR_MTRRPHYSMASK2    = 0x205,
  BX_MSR_MTRRPHYSBASE3    = 0x206,
  BX_MSR_MTRRPHYSMASK3    = 0x207,
  BX_MSR_MTRRPHYSBASE4    = 0x208,
  BX_MSR_MTRRPHYSMASK4    = 0x209,
  BX_MSR_MTRRPHYSBASE5    = 0x20a,
  BX_MSR_MTRRPHYSMASK5    = 0x20b,
  BX_MSR_MTRRPHYSBASE6    = 0x20c,
  BX_MSR_MTRRPHYSMASK6    = 0x20d,
  BX_MSR_MTRRPHYSBASE7    = 0x20e,
  BX_MSR_MTRRPHYSMASK7    = 0x20f,
  BX_MSR_MTRRFIX64K_00000 = 0x250,
  BX_MSR_MTRRFIX16K_80000 = 0x258,
  BX_MSR_MTRRFIX16K_A0000 = 0x259,
  BX_MSR_MTRRFIX4K_C0000  = 0x268,
  BX_MSR_MTRRFIX4K_C8000  = 0x269,
  BX_MSR_MTRRFIX4K_D0000  = 0x26a,
  BX_MSR_MTRRFIX4K_D8000  = 0x26b,
  BX_MSR_MTRRFIX4K_E0000  = 0x26c,
  BX_MSR_MTRRFIX4K_E8000  = 0x26d,
  BX_MSR_MTRRFIX4K_F0000  = 0x26e,
  BX_MSR_MTRRFIX4K_F8000  = 0x26f,
  BX_MSR_PAT              = 0x277,
  BX_MSR_MTRR_DEFTYPE     = 0x2ff,
#endif

#if BX_SUPPORT_PERFMON
  BX_MSR_PMC0             = 0x0c1,  /* PERFCTR0 */
  BX_MSR_PMC1             = 0x0c2,  /* PERFCTR1 */
  BX_MSR_PMC2             = 0x0c3,
  BX_MSR_PMC3             = 0x0c4,
  BX_MSR_PMC4             = 0x0c5,
  BX_MSR_PMC5             = 0x0c6,
  BX_MSR_PMC6             = 0x0c7,
  BX_MSR_PMC7             = 0x0c8,
  BX_MSR_PERFEVTSEL0      = 0x186,
  BX_MSR_PERFEVTSEL1      = 0x187,
  BX_MSR_PERFEVTSEL2      = 0x188,
  BX_MSR_PERFEVTSEL3      = 0x189,
  BX_MSR_PERFEVTSEL4      = 0x18a,
  BX_MSR_PERFEVTSEL5      = 0x18b,
  BX_MSR_PERFEVTSEL6      = 0x18c,
  BX_MSR_PERFEVTSEL7      = 0x18d,
  BX_MSR_PERF_FIXED_CTR0  = 0x309,  /* Fixed Performance Counter 0 (R/W): Counts Instr_Retired.Any */
  BX_MSR_PERF_FIXED_CTR1  = 0x30a,  /* Fixed Performance Counter 1 (R/W): Counts CPU_CLK_Unhalted.Core */
  BX_MSR_PERF_FIXED_CTR2  = 0x30b,  /* Fixed Performance Counter 2 (R/W): Counts CPU_CLK_Unhalted.Ref */
  BX_MSR_FIXED_CTR_CTRL   = 0x38d,  /* Fixed Performance Counter Control (R/W) */
  BX_MSR_PERF_GLOBAL_CTRL = 0x38f,  /* Global Performance Counter Control */
#endif

#if BX_SUPPORT_VMX
  BX_MSR_VMX_BASIC                = 0x480,
  BX_MSR_VMX_PINBASED_CTRLS       = 0x481,
  BX_MSR_VMX_PROCBASED_CTRLS      = 0x482,
  BX_MSR_VMX_VMEXIT_CTRLS         = 0x483,
  BX_MSR_VMX_VMENTRY_CTRLS        = 0x484,
  BX_MSR_VMX_MISC                 = 0x485,
  BX_MSR_VMX_CR0_FIXED0           = 0x486,
  BX_MSR_VMX_CR0_FIXED1           = 0x487,
  BX_MSR_VMX_CR4_FIXED0           = 0x488,
  BX_MSR_VMX_CR4_FIXED1           = 0x489,
  BX_MSR_VMX_VMCS_ENUM            = 0x48a,
  BX_MSR_VMX_PROCBASED_CTRLS2     = 0x48b,
  BX_MSR_VMX_EPT_VPID_CAP         = 0x48c,
  BX_MSR_VMX_TRUE_PINBASED_CTRLS  = 0x48d,
  BX_MSR_VMX_TRUE_PROCBASED_CTRLS = 0x48e,
  BX_MSR_VMX_TRUE_VMEXIT_CTRLS    = 0x48f,
  BX_MSR_VMX_TRUE_VMENTRY_CTRLS   = 0x490,
  BX_MSR_VMX_VMFUNC               = 0x491,
  BX_MSR_VMX_PROCBASED_CTRLS3     = 0x492,
  BX_MSR_VMX_VMEXIT_CTRLS2        = 0x493,
  BX_MSR_IA32_FEATURE_CONTROL     = 0x03A,
  BX_MSR_IA32_SMM_MONITOR_CTRL    = 0x09B,
#endif

  /* Shadow Stack */
  BX_MSR_IA32_U_CET = 0x6A0,
  BX_MSR_IA32_S_CET = 0x6A2,

  BX_MSR_IA32_PL0_SSP = 0x6A4,
  BX_MSR_IA32_PL1_SSP = 0x6A5,
  BX_MSR_IA32_PL2_SSP = 0x6A6,
  BX_MSR_IA32_PL3_SSP = 0x6A7,

  BX_MSR_IA32_INTERRUPT_SSP_TABLE_ADDR = 0x6A8,

  BX_MSR_IA32_PKRS = 0x6E1,

#if BX_SUPPORT_UINTR
  BX_MSR_IA32_UINTR_RR = 0x985,
  BX_MSR_IA32_UINTR_HANDLER  = 0x986,
  BX_MSR_IA32_UINTR_STACKADJUST = 0x987,
  BX_MSR_IA32_UINTR_MISC = 0x988,
  BX_MSR_IA32_UINTR_PD = 0x989, // interface to UPID_ADDR
  BX_MSR_IA32_UINTR_TT = 0x98A, // interface to UITT_ADDR
#endif

#if BX_SUPPORT_MPX
  BX_MSR_BNDCFGS = 0xD90,
#endif

  BX_MSR_XSS = 0xDA0,

  /* AMD MSRs */
  BX_MSR_EFER         = 0xc0000080,
  BX_MSR_STAR         = 0xc0000081,
  BX_MSR_LSTAR        = 0xc0000082,
  BX_MSR_CSTAR        = 0xc0000083,
  BX_MSR_FMASK        = 0xc0000084,
  BX_MSR_FSBASE       = 0xc0000100,
  BX_MSR_GSBASE       = 0xc0000101,
  BX_MSR_KERNELGSBASE = 0xc0000102,
  BX_MSR_TSC_AUX      = 0xc0000103,
  BX_MSR_TSC_RATIO    = 0xc0000104,

  BX_SVM_VM_CR_MSR     = 0xc0010114,
  BX_SVM_IGNNE_MSR     = 0xc0010115,
  BX_SVM_SMM_CTL_MSR   = 0xc0010116,
  BX_SVM_HSAVE_PA_MSR  = 0xc0010117,
  BX_SVM_AVIC_DOORBELL_MSR = 0xc001011b,
};

const unsigned BX_NUM_VARIABLE_RANGE_MTRRS = 8;

#endif  // BX_MSR_H
