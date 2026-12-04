/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//  Experimental AHCI (Serial ATA) host bus adapter
//
//  Copyright (C) 2026  The Bochs Project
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
//  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301 USA
/////////////////////////////////////////////////////////////////////////

#ifndef BX_IODEV_AHCI_H
#define BX_IODEV_AHCI_H

// Spec: Serial ATA AHCI 1.3.1

#define AHCI_MAX_PORTS       6
#define AHCI_NUM_CMD_SLOTS   32
#define AHCI_MMIO_SIZE       0x1000

// Generic Host Control registers (spec 3.1)
#define AHCI_REG_CAP         0x00
#define AHCI_REG_GHC         0x04
#define AHCI_REG_IS          0x08
#define AHCI_REG_PI          0x0c
#define AHCI_REG_VS          0x10
#define AHCI_REG_CCC_CTL     0x14
#define AHCI_REG_CCC_PORTS   0x18
#define AHCI_REG_EM_LOC      0x1c
#define AHCI_REG_EM_CTL      0x20
#define AHCI_REG_CAP2        0x24
#define AHCI_REG_BOHC        0x28

#define AHCI_PORT_REGS_BASE  0x100
#define AHCI_PORT_REGS_SIZE  0x80

// Port registers (spec 3.3), offsets inside the port register block
#define AHCI_PxCLB           0x00
#define AHCI_PxCLBU          0x04
#define AHCI_PxFB            0x08
#define AHCI_PxFBU           0x0c
#define AHCI_PxIS            0x10
#define AHCI_PxIE            0x14
#define AHCI_PxCMD           0x18
#define AHCI_PxTFD           0x20
#define AHCI_PxSIG           0x24
#define AHCI_PxSSTS          0x28
#define AHCI_PxSCTL          0x2c
#define AHCI_PxSERR          0x30
#define AHCI_PxSACT          0x34
#define AHCI_PxCI            0x38
#define AHCI_PxSNTF          0x3c
#define AHCI_PxFBS           0x40
#define AHCI_PxDEVSLP        0x44

// CAP - HBA Capabilities (spec 3.1.1)
#define AHCI_CAP_NP_MASK     0x0000001f
#define AHCI_CAP_NCS_SHIFT   8
#define AHCI_CAP_PMD         (1 << 15)
#define AHCI_CAP_SAM         (1 << 18)
#define AHCI_CAP_ISS_SHIFT   20
#define AHCI_CAP_SCLO        (1 << 24)
#define AHCI_CAP_SNCQ        (1 << 30)
#define AHCI_CAP_S64A        (1u << 31)

// GHC - Global HBA Control (spec 3.1.2)
#define AHCI_GHC_HR          (1 << 0)
#define AHCI_GHC_IE          (1 << 1)
#define AHCI_GHC_AE          (1u << 31)

#define AHCI_VERSION_1_3_1   0x00010301

// PxIS - Port Interrupt Status (spec 3.3.5)
#define AHCI_PxIS_DHRS       (1 << 0)
#define AHCI_PxIS_PSS        (1 << 1)
#define AHCI_PxIS_DSS        (1 << 2)
#define AHCI_PxIS_SDBS       (1 << 3)
#define AHCI_PxIS_UFS        (1 << 4)
#define AHCI_PxIS_DPS        (1 << 5)
#define AHCI_PxIS_PCS        (1 << 6)
#define AHCI_PxIS_DMPS       (1 << 7)
#define AHCI_PxIS_PRCS       (1 << 22)
#define AHCI_PxIS_IPMS       (1 << 23)
#define AHCI_PxIS_OFS        (1 << 24)
#define AHCI_PxIS_INFS       (1 << 26)
#define AHCI_PxIS_IFS        (1 << 27)
#define AHCI_PxIS_HBDS       (1 << 28)
#define AHCI_PxIS_HBFS       (1 << 29)
#define AHCI_PxIS_TFES       (1 << 30)
#define AHCI_PxIS_CPDS       (1u << 31)
// UFS, PCS and PRCS reflect PxSERR bits and are not cleared by writing PxIS
#define AHCI_PxIS_RWC_MASK   0xfd8000af
// no port multiplier and no cold presence detect: DMPE and CPDE are reserved
#define AHCI_PxIE_RW_MASK    0x7dc0007f

// PxCMD - Port Command and Status (spec 3.3.7)
#define AHCI_PxCMD_ST        (1 << 0)
#define AHCI_PxCMD_SUD       (1 << 1)
#define AHCI_PxCMD_POD       (1 << 2)
#define AHCI_PxCMD_CLO       (1 << 3)
#define AHCI_PxCMD_FRE       (1 << 4)
#define AHCI_PxCMD_CCS_SHIFT 8
#define AHCI_PxCMD_CCS_MASK  (0x1f << AHCI_PxCMD_CCS_SHIFT)
#define AHCI_PxCMD_FR        (1 << 14)
#define AHCI_PxCMD_CR        (1 << 15)
#define AHCI_PxCMD_ATAPI     (1 << 24)
#define AHCI_PxCMD_DLAE      (1 << 25)
#define AHCI_PxCMD_ICC_MASK  (0xfu << 28)
// bits software may change directly; ST, CLO, FRE and ICC need extra handling
#define AHCI_PxCMD_RW_MASK   (AHCI_PxCMD_ATAPI | AHCI_PxCMD_DLAE)

// PxTFD - Task File Data (spec 3.3.8)
#define AHCI_TFD_STS_ERR     0x01
#define AHCI_TFD_STS_DRQ     0x08
#define AHCI_TFD_STS_DSC     0x10
#define AHCI_TFD_STS_DRDY    0x40
#define AHCI_TFD_STS_BSY     0x80

// PxSSTS / PxSCTL - SStatus / SControl (spec 3.3.10, 3.3.11)
#define AHCI_SSTS_DET_MASK   0x0f
#define AHCI_SSTS_DET_PHY    0x03
#define AHCI_SSTS_SPD_SHIFT  4
#define AHCI_SPD_GEN3        3
#define AHCI_SSTS_IPM_ACTIVE 0x100
#define AHCI_SCTL_DET_MASK   0x0f
#define AHCI_SCTL_DET_INIT   0x01
#define AHCI_SCTL_SPD_SHIFT  4
#define AHCI_SCTL_RW_MASK    0x00000fff

// PxSERR - SError (spec 3.3.12)
#define AHCI_SERR_DIAG_N     (1 << 16)
#define AHCI_SERR_DIAG_X     (1 << 26)
#define AHCI_SERR_RWC_MASK   0x07ff0f03

// Device signatures (spec 3.3.9)
#define AHCI_SIG_ATA         0x00000101
#define AHCI_SIG_ATAPI       0xeb140101

// Received FIS area layout (spec 4.2.1)
#define AHCI_RFIS_DSFIS      0x00
#define AHCI_RFIS_PSFIS      0x20
#define AHCI_RFIS_RFIS       0x40
#define AHCI_RFIS_SDBFIS     0x58

// FIS types
#define AHCI_FIS_TYPE_REG_D2H 0x34

enum {
  AHCI_DEVICE_NONE = 0,
  AHCI_DEVICE_DISK,
  AHCI_DEVICE_CDROM
};

class device_image_t;
class cdrom_base_c;

typedef struct {
  // port registers
  Bit32u clb;
  Bit32u clbu;
  Bit32u fb;
  Bit32u fbu;
  Bit32u is;
  Bit32u ie;
  Bit32u cmd;
  Bit32u tfd;
  Bit32u sig;
  Bit32u ssts;
  Bit32u sctl;
  Bit32u serr;
  Bit32u sact;
  Bit32u ci;
  Bit32u sntf;
  // device reset signature FIS not yet posted to the received FIS area
  bool init_d2h_pending;
  // attached device (not part of the saved state)
  Bit8u device_type;
  device_image_t *hdimage;
  cdrom_base_c *cdrom;
} ahci_port_t;

class bx_ahci_c : public bx_pci_device_c {
public:
  bx_ahci_c();
  virtual ~bx_ahci_c();
  virtual void init(void);
  virtual void reset(unsigned type);
  virtual void register_state(void);
  virtual void after_restore_state(void);

  virtual void pci_write_handler(Bit8u address, Bit32u value, unsigned io_len);

  static bool mem_read_handler(bx_phy_address addr, unsigned len, void *data, void *param);
  static bool mem_write_handler(bx_phy_address addr, unsigned len, void *data, void *param);

  Bit32u read_reg(Bit32u offset);
  void write_reg(Bit32u offset, Bit32u value, Bit32u byte_mask);

private:
  void attach_device(unsigned port);
  void hba_reset(void);
  void port_reset(unsigned port);
  void device_reset(unsigned port);
  void post_init_d2h_fis(unsigned port);
  void write_port_cmd(unsigned port, Bit32u value);
  void write_port_sctl(unsigned port, Bit32u value);
  Bit32u read_port_reg(unsigned port, Bit32u reg);
  void write_port_reg(unsigned port, Bit32u reg, Bit32u value, Bit32u byte_mask);
  bool bus_master_enabled(void) const { return (pci_conf[0x04] & 0x04) != 0; }
  void update_irq(void);

  Bit8u devfunc;

  struct {
    Bit32u cap;
    Bit32u ghc;
    Bit32u is;
    Bit32u pi;
    ahci_port_t port[AHCI_MAX_PORTS];
  } s;
};

#endif
