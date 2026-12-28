/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//  Experimental AHCI (Serial ATA) host bus adapter (ported from QEMU)
//
//  Copyright (c) 2010 qiaochong@loongson.cn
//  Copyright (c) 2010 Roland Elek <elek.roland@gmail.com>
//  Copyright (c) 2010 Sebastian Herbszt <herbszt@gmx.de>
//  Copyright (c) 2010 Alexander Graf <agraf@suse.de>
//
//  Copyright (C) 2026  The Bochs Project
//
//  This library is free software; you can redistribute it and/or
//  modify it under the terms of the GNU Lesser General Public
//  License as published by the Free Software Foundation; either
//  version 2.1 of the License, or (at your option) any later version.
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
// Index-Data Pair (spec 10.14), located at offset 10h of the i/o BAR like ICH9
#define AHCI_IDP_BAR         4
#define AHCI_IDP_BAR_SIZE    32
#define AHCI_IDP_INDEX       0x10
#define AHCI_IDP_DATA        0x14
// delay from command issue to command execution, in microseconds
#define AHCI_CMD_DELAY       10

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
#define AHCI_CAP_SAL         (1 << 25)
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
#define AHCI_FIS_TYPE_REG_H2D   0x27
#define AHCI_FIS_TYPE_REG_D2H   0x34
#define AHCI_FIS_TYPE_PIO_SETUP 0x5f
#define AHCI_FIS_TYPE_SDB       0xa1

// H2D Register FIS: C bit (command register update) in byte 1
#define AHCI_FIS_H2D_C          0x80

// Command header DW0 (spec 4.2.2)
#define AHCI_CMD_ATAPI       (1 << 5)
#define AHCI_CMD_WRITE       (1 << 6)
#define AHCI_CMD_CLR_BUSY    (1 << 10)

// Command table layout (spec 4.2.3)
#define AHCI_CMD_TBL_CFIS    0x00
#define AHCI_CMD_TBL_ACMD    0x40
#define AHCI_CMD_TBL_PRDT    0x80
#define AHCI_PRDT_ENTRY_SIZE 16
#define AHCI_PRDT_DBC_MASK   0x003fffff

// ATA task file
#define ATA_ERR_ABRT         0x04
#define ATA_ERR_MC           0x20
#define ATA_STAT_DF          0x20
#define ATA_DEV_ALWAYS_ON    0xa0
#define ATA_DEV_LBA          0x40
#define ATA_DEV_HS           0x0f
#define ATA_CTL_SRST         0x04

// ATA commands
#define ATA_CMD_DEVICE_RESET        0x08
#define ATA_CMD_RECAL               0x10
#define ATA_CMD_READ                0x20
#define ATA_CMD_READ_ONCE           0x21
#define ATA_CMD_READ_EXT            0x24
#define ATA_CMD_READDMA_EXT         0x25
#define ATA_CMD_READ_NATIVE_MAX_EXT 0x27
#define ATA_CMD_MULTREAD_EXT        0x29
#define ATA_CMD_WRITE               0x30
#define ATA_CMD_WRITE_ONCE          0x31
#define ATA_CMD_WRITE_EXT           0x34
#define ATA_CMD_WRITEDMA_EXT        0x35
#define ATA_CMD_MULTWRITE_EXT       0x39
#define ATA_CMD_WRITE_VERIFY        0x3c
#define ATA_CMD_VERIFY              0x40
#define ATA_CMD_VERIFY_ONCE         0x41
#define ATA_CMD_VERIFY_EXT          0x42
#define ATA_CMD_READ_FPDMA_QUEUED   0x60
#define ATA_CMD_WRITE_FPDMA_QUEUED  0x61
#define ATA_CMD_SEEK                0x70
#define ATA_CMD_DIAGNOSE            0x90
#define ATA_CMD_SPECIFY             0x91
#define ATA_CMD_STANDBYNOW2         0x94
#define ATA_CMD_IDLEIMMEDIATE2      0x95
#define ATA_CMD_STANDBY2            0x96
#define ATA_CMD_SETIDLE2            0x97
#define ATA_CMD_CHECKPOWERMODE2     0x98
#define ATA_CMD_SLEEPNOW2           0x99
#define ATA_CMD_PACKET              0xa0
#define ATA_CMD_PIDENTIFY           0xa1
#define ATA_CMD_MULTREAD            0xc4
#define ATA_CMD_MULTWRITE           0xc5
#define ATA_CMD_SETMULT             0xc6
#define ATA_CMD_READDMA             0xc8
#define ATA_CMD_READDMA_ONCE        0xc9
#define ATA_CMD_WRITEDMA            0xca
#define ATA_CMD_WRITEDMA_ONCE       0xcb
#define ATA_CMD_STANDBYNOW1         0xe0
#define ATA_CMD_IDLEIMMEDIATE       0xe1
#define ATA_CMD_STANDBY             0xe2
#define ATA_CMD_SETIDLE1            0xe3
#define ATA_CMD_CHECKPOWERMODE1     0xe5
#define ATA_CMD_SLEEPNOW1           0xe6
#define ATA_CMD_FLUSH_CACHE         0xe7
#define ATA_CMD_FLUSH_CACHE_EXT     0xea
#define ATA_CMD_IDENTIFY            0xec
#define ATA_CMD_SETFEATURES         0xef
#define ATA_CMD_READ_NATIVE_MAX     0xf8

// ATAPI
#define ATAPI_PACKET_SIZE       12
// interrupt reason in the sector count register
#define ATAPI_INT_REASON_CD     0x01
#define ATAPI_INT_REASON_IO     0x02

#define AHCI_MAX_MULT_SECTORS   16
#define AHCI_IO_BUFFER_SECTORS  128
// default transfer mode: UDMA mode 5
#define AHCI_XFER_MODE_DEFAULT  0x45

enum {
  AHCI_DEVICE_NONE = 0,
  AHCI_DEVICE_DISK,
  AHCI_DEVICE_CDROM
};

class device_image_t;
class cdrom_base_c;
class scsi_device_t;

enum {
  AHCI_PORT_STATE_RUN = 0,
  AHCI_PORT_STATE_RESET   // SRST set by a control FIS, waiting for SRST clear
};

// ATA device behind a port (shadow registers and settings)
typedef struct {
  Bit8u  feature;
  Bit8u  hob_feature;
  Bit8u  error;
  Bit8u  status;
  Bit32u nsector;         // FIS count bytes 15:0, 0 means 256 / 65536
  Bit8u  sector;
  Bit8u  lcyl;
  Bit8u  hcyl;
  Bit8u  hob_sector;
  Bit8u  hob_lcyl;
  Bit8u  hob_hcyl;
  Bit8u  select;
  bool   lba48;
  // current CHS translation (INITIALIZE DEVICE PARAMETERS)
  Bit16u heads;
  Bit16u sectors;
  Bit8u  mult_sectors;
  Bit8u  xfer_mode;       // SET FEATURES transfer mode
  bool   write_cache;
  bool   reset_reverts;
  Bit32u req_nb_sectors;
} ahci_drive_t;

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
  Bit8u port_state;
  ahci_drive_t drive;
  // command in progress (commands complete inside the timer handler,
  // so this is not part of the saved state)
  int    busy_slot;
  bool   done_first_drq;
  Bit16u cmd_opts;
  Bit16u cmd_prdtl;
  Bit64u cmd_hdr;
  Bit64u cmd_tbl;
  Bit32u io_buffer_offset;  // bytes moved through the PRDT (PxPRDBC)
  Bit8u  atapi_packet[16];  // ATAPI command (ACMD) of the current command
  bool   atapi_dma;
  // ATAPI media change reporting: 1 = report not ready, 2 = unit attention
  Bit8u  cdrom_changed;
  bool   status_changed;    // media change requested by the runtime config
  // attached device (not part of the saved state)
  Bit8u device_type;
  device_image_t *hdimage;
  cdrom_base_c *cdrom;
  scsi_device_t *scsi_dev;
  int statusbar_id;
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

  static Bit32u idp_read_handler(void *this_ptr, Bit32u address, unsigned io_len);
  static void idp_write_handler(void *this_ptr, Bit32u address, Bit32u value, unsigned io_len);

  Bit32u read_reg(Bit32u offset);
  void write_reg(Bit32u offset, Bit32u value, Bit32u byte_mask);

private:
  void attach_device(unsigned port);
  void hba_reset(void);
  void port_reset(unsigned port);
  void device_reset(unsigned port);
  void drive_reset(unsigned port);
  void ide_reset(unsigned port);
  void set_signature(unsigned port);
  void init_d2h(unsigned port);
  void write_port_cmd(unsigned port, Bit32u value);
  void write_port_sctl(unsigned port, Bit32u value);
  Bit32u read_port_reg(unsigned port, Bit32u reg);
  void write_port_reg(unsigned port, Bit32u reg, Bit32u value, Bit32u byte_mask);
  bool bus_master_enabled(void) const { return (pci_conf[0x04] & 0x04) != 0; }
  void update_irq(void);
  void trigger_irq(unsigned port, Bit32u irq);

  // CD-ROM media change
  static void runtime_config_handler(void *this_ptr);
  void runtime_config(void);
  void set_cd_media(unsigned port, bool inserted);
  static Bit64s cdrom_status_handler(bx_param_c *param, bool set, Bit64s val);
  static const char *cdrom_path_handler(bx_param_string_c *param, bool set,
                                        const char *oldval, const char *val, int maxlen);

  // command list processing
  static void timer_handler(void *this_ptr);
  void timer(void);
  void start_cmd_timer(void);
  void check_cmd(unsigned port);
  void handle_cmd(unsigned port, unsigned slot);
  void handle_reg_h2d_fis(unsigned port, unsigned slot, const Bit8u *cmd_fis);
  void clear_cmd_issue(unsigned port, unsigned slot);
  void process_ncq_command(unsigned port, unsigned slot, const Bit8u *cmd_fis);
  void ncq_err(unsigned port);
  void write_fis_sdb(unsigned port, Bit32u finished);
  void cmd_done(unsigned port);
  bool write_fis_d2h(unsigned port, bool d2h_fis_i);
  void write_fis_pio(unsigned port, Bit16u len, bool to_host, bool pio_fis_i);
  int  prdt_transfer(unsigned port, Bit8u *buf, Bit32u len, bool to_guest);
  void commit_buf(unsigned port, Bit32u tx_bytes);

  // ATA device
  void exec_cmd(unsigned port, Bit8u cmd);
  void abort_command(unsigned port);
  void transfer_stop(unsigned port);
  void pio_transfer(unsigned port, Bit32u size);
  Bit64s get_sector(unsigned port);
  void set_sector(unsigned port, Bit64s sector_num);
  void cmd_lba48_transform(unsigned port, bool lba48);
  bool sect_range_ok(unsigned port, Bit64u sector, Bit64u nb_sectors);
  bool read_sectors(unsigned port, Bit64s sector_num, unsigned n);
  bool write_sectors(unsigned port, Bit64s sector_num, unsigned n);
  void identify(unsigned port);
  void sector_read(unsigned port);
  void sector_write(unsigned port);
  void sector_dma(unsigned port, bool is_write);
  void dma_error(unsigned port);
  bool cmd_identify(unsigned port);
  bool cmd_verify(unsigned port, Bit8u cmd);
  bool cmd_set_multiple_mode(unsigned port);
  bool cmd_read_pio(unsigned port, Bit8u cmd);
  bool cmd_write_pio(unsigned port, Bit8u cmd);
  bool cmd_read_multiple(unsigned port, Bit8u cmd);
  bool cmd_write_multiple(unsigned port, Bit8u cmd);
  bool cmd_read_dma(unsigned port, Bit8u cmd);
  bool cmd_write_dma(unsigned port, Bit8u cmd);
  bool cmd_flush_cache(unsigned port);
  bool cmd_read_native_max(unsigned port, Bit8u cmd);
  bool cmd_specify(unsigned port);
  bool cmd_set_features(unsigned port);
  bool cmd_exec_dev_diagnostic(unsigned port);

  // ATAPI device
  static void scsi_completion(void *dev, int reason, Bit32u tag, Bit32u arg);
  void atapi_identify(unsigned port);
  bool cmd_identify_packet(unsigned port);
  bool cmd_device_reset(unsigned port);
  bool cmd_packet(unsigned port);
  void atapi_cmd(unsigned port);
  void atapi_cmd_ok(unsigned port);
  void atapi_cmd_error(unsigned port, Bit8u sense_key);
  void atapi_check_status(unsigned port);
  Bit32u atapi_byte_count_limit(unsigned port);
  void atapi_reply_pio(unsigned port, Bit32u size);
  void atapi_reply_dma(unsigned port);
  void atapi_scsi_done(unsigned port);

  Bit8u devfunc;
  int timer_index;
  int rt_conf_id;
  Bit8u *io_buffer;
  // result of the SCSI command in progress (SCSI commands complete inside
  // the timer handler)
  bool scsi_done;
  Bit32u scsi_status;
  Bit32u scsi_data_len;

  struct {
    Bit32u cap;
    Bit32u ghc;
    Bit32u is;
    Bit32u pi;
    Bit32u idp_index;
    ahci_port_t port[AHCI_MAX_PORTS];
  } s;
};

#endif
