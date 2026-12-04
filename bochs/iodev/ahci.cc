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

// Intel ICH9 style AHCI controller (6 ports), see Serial ATA AHCI 1.3.1.

// Define BX_PLUGGABLE in files that can be compiled into plugins.  For
// platforms that require a special tag on exported symbols, BX_PLUGGABLE
// is used to know when we are exporting symbols and when we are importing.
#define BX_PLUGGABLE

#include "iodev.h"
#include "pc_system.h"

#if BX_SUPPORT_PCI && BX_SUPPORT_AHCI

#include "pci.h"
#include "ahci.h"
#include "hdimage/hdimage.h"
#include "hdimage/cdrom.h"

#define LOG_THIS theAHCI->

bx_ahci_c *theAHCI = NULL;

static const char *ahci_device_type_names[] = { "none", "disk", "cdrom", NULL };

// builtin configuration handling functions

void ahci_init_options(void)
{
  char name[8], label[16];

  bx_list_c *pci = (bx_list_c*) SIM->get_param("pci");
  bx_list_c *ahci = new bx_list_c(pci, "ahci", "AHCI SATA Controller");
  ahci->set_options(ahci->SHOW_PARENT | ahci->USE_BOX_TITLE);
  new bx_param_bool_c(ahci,
    "enabled",
    "Enable AHCI emulation",
    "Enables the AHCI SATA controller emulation",
    0);
  for (int p = 0; p < AHCI_MAX_PORTS; p++) {
    sprintf(name, "port%d", p);
    sprintf(label, "SATA port %d", p);
    bx_list_c *port = new bx_list_c(ahci, name, label);
    port->set_options(port->SERIES_ASK);
    new bx_param_enum_c(port,
      "type",
      "Type of SATA device",
      "Type of SATA device (disk or cdrom)",
      ahci_device_type_names,
      AHCI_DEVICE_NONE,
      AHCI_DEVICE_NONE);
    bx_param_filename_c *path = new bx_param_filename_c(port,
      "path",
      "Path or physical device name",
      "Pathname of the image or physical device (cdrom only)",
      "", BX_PATHNAME_LEN);
    path->set_extension("img");
    new bx_param_enum_c(port,
      "mode",
      "Type of disk image",
      "Mode of the SATA harddisk",
      bx_hdimage_ctl.get_mode_names(),
      0, 0);
    new bx_param_filename_c(port,
      "journal",
      "Path of journal file",
      "Pathname of the journal file",
      "", BX_PATHNAME_LEN);
    new bx_param_enum_c(port,
      "status",
      "Status",
      "CD-ROM media status (inserted / ejected)",
      media_status_names,
      BX_EJECTED,
      BX_EJECTED);
    new bx_param_string_c(port,
      "model",
      "Model name",
      "String returned by the 'identify device' command",
      "Generic SATA 1234", 41);
  }
}

Bit32s ahci_options_parser(const char *context, int num_params, char *params[])
{
  char name[8];

  if (!strcmp(params[0], "ahci")) {
    bx_list_c *base = (bx_list_c*) SIM->get_param(BXPN_AHCI);
    for (int i = 1; i < num_params; i++) {
      // portN=type or portN.param=value
      if (!strncmp(params[i], "port", 4) && (params[i][4] >= '0') && (params[i][4] <= '9')) {
        int idx = params[i][4] - '0';
        if (idx >= AHCI_MAX_PORTS) {
          BX_ERROR(("%s: ahci: port number out of range: '%s'", context, params[i]));
          return -1;
        }
        sprintf(name, "port%d", idx);
        bx_list_c *port = (bx_list_c*) SIM->get_param(name, base);
        if (params[i][5] == '=') {
          if (!SIM->get_param_enum("type", port)->set_by_name(&params[i][6])) {
            BX_ERROR(("%s: ahci: unknown device type '%s'", context, &params[i][6]));
            return -1;
          }
        } else if (params[i][5] == '.') {
          if (SIM->parse_param_from_list(context, &params[i][6], port) < 0) {
            return -1;
          }
        } else {
          BX_ERROR(("%s: ahci: malformed parameter '%s'", context, params[i]));
          return -1;
        }
      } else if (SIM->parse_param_from_list(context, params[i], base) < 0) {
        BX_ERROR(("%s: unknown parameter '%s' for ahci ignored.", context, params[i]));
      }
    }
  } else {
    BX_PANIC(("%s: unknown directive '%s'", context, params[0]));
  }
  return 0;
}

Bit32s ahci_options_save(FILE *fp)
{
  char name[8];

  bx_list_c *base = (bx_list_c*) SIM->get_param(BXPN_AHCI);
  fprintf(fp, "ahci: enabled=%d", SIM->get_param_bool("enabled", base)->get());
  for (int p = 0; p < AHCI_MAX_PORTS; p++) {
    sprintf(name, "port%d", p);
    bx_list_c *port = (bx_list_c*) SIM->get_param(name, base);
    int type = SIM->get_param_enum("type", port)->get();
    if (type == AHCI_DEVICE_NONE) continue;
    fprintf(fp, ", %s=%s, %s.path=\"%s\"", name, ahci_device_type_names[type], name,
            SIM->get_param_string("path", port)->getptr());
    if (type == AHCI_DEVICE_DISK) {
      fprintf(fp, ", %s.mode=%s", name, SIM->get_param_enum("mode", port)->get_selected());
      if (!SIM->get_param_string("journal", port)->isempty()) {
        fprintf(fp, ", %s.journal=\"%s\"", name, SIM->get_param_string("journal", port)->getptr());
      }
    } else {
      fprintf(fp, ", %s.status=%s", name, SIM->get_param_enum("status", port)->get_selected());
    }
    fprintf(fp, ", %s.model=\"%s\"", name, SIM->get_param_string("model", port)->getptr());
  }
  fprintf(fp, "\n");
  return 0;
}

// device plugin entry point

PLUGIN_ENTRY_FOR_MODULE(ahci)
{
  if (mode == PLUGIN_INIT) {
    theAHCI = new bx_ahci_c();
    BX_REGISTER_DEVICE_DEVMODEL(plugin, type, theAHCI, BX_PLUGIN_AHCI);
    // add new configuration parameter for the config interface
    ahci_init_options();
    // register add-on option for bochsrc and command line
    SIM->register_addon_option("ahci", ahci_options_parser, ahci_options_save);
  } else if (mode == PLUGIN_FINI) {
    SIM->unregister_addon_option("ahci");
    bx_list_c *menu = (bx_list_c*) SIM->get_param("pci");
    delete theAHCI;
    menu->remove("ahci");
  } else if (mode == PLUGIN_PROBE) {
    return (int)PLUGTYPE_OPTIONAL;
  } else if (mode == PLUGIN_FLAGS) {
    return PLUGFLAG_PCI;
  }
  return 0; // Success
}

// the device object

bx_ahci_c::bx_ahci_c()
{
  put("ahci", "AHCI");
  memset((void*)&s, 0, sizeof(s));
  devfunc = 0x00;
}

bx_ahci_c::~bx_ahci_c()
{
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    if (s.port[p].hdimage != NULL) {
      s.port[p].hdimage->close();
      delete s.port[p].hdimage;
    }
    if (s.port[p].cdrom != NULL) {
      delete s.port[p].cdrom;
    }
  }
  SIM->get_bochs_root()->remove("ahci");
  BX_DEBUG(("Exit"));
}

void bx_ahci_c::init(void)
{
  bx_list_c *base = (bx_list_c*) SIM->get_param(BXPN_AHCI);
  if (!SIM->get_param_bool("enabled", base)->get()) {
    BX_INFO(("AHCI disabled"));
    // mark unused plugin for removal
    ((bx_param_bool_c*)((bx_list_c*)SIM->get_param(BXPN_PLUGIN_CTRL))->get_by_name("ahci"))->set(0);
    return;
  }

  devfunc = 0x00;
  DEV_register_pci_handlers(this, &devfunc, BX_PLUGIN_AHCI, "Experimental AHCI SATA controller");

  // Intel ICH9 6-port SATA AHCI controller
  init_pci_conf(0x8086, 0x2922, 0x02, 0x010601, 0x00, BX_PCI_INTA);
  init_bar_mem(5, AHCI_MMIO_SIZE, mem_read_handler, mem_write_handler);
  pci_conf[0x06] = 0x10; // capabilities list
  pci_conf[0x07] = 0x02; // DEVSEL timing medium
  pci_conf[0x34] = 0x80; // capabilities pointer
  // PCI power management capability (no next capability)
  pci_conf[0x80] = 0x01;
  pci_conf[0x81] = 0x00;
  pci_conf[0x82] = 0x03; // PM spec version 1.2
  pci_conf[0x83] = 0x00;

  s.cap = (AHCI_MAX_PORTS - 1) | ((AHCI_NUM_CMD_SLOTS - 1) << AHCI_CAP_NCS_SHIFT) |
          AHCI_CAP_PMD | AHCI_CAP_SAM | (3 << AHCI_CAP_ISS_SHIFT) |
          AHCI_CAP_SCLO | AHCI_CAP_S64A;
  s.pi = (1 << AHCI_MAX_PORTS) - 1;

  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    attach_device(p);
  }

  BX_INFO(("AHCI initialized"));
}

void bx_ahci_c::attach_device(unsigned port)
{
  char name[8];

  sprintf(name, "port%d", port);
  bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));
  ahci_port_t *pr = &s.port[port];
  const char *path = SIM->get_param_string("path", base)->getptr();

  pr->device_type = (Bit8u) SIM->get_param_enum("type", base)->get();
  if (pr->device_type == AHCI_DEVICE_DISK) {
    const char *image_mode = SIM->get_param_enum("mode", base)->get_selected();
    pr->hdimage = DEV_hdimage_init_image(image_mode, 0, SIM->get_param_string("journal", base)->getptr());
    if (pr->hdimage == NULL) {
      BX_PANIC(("port %d: could not create disk image object (mode '%s')", port, image_mode));
      pr->device_type = AHCI_DEVICE_NONE;
      return;
    }
    // we need sect_size defined before the open() call
    pr->hdimage->sect_size = 512;
    if (pr->hdimage->open(path) < 0) {
      BX_PANIC(("port %d: could not open hard drive image file '%s'", port, path));
      delete pr->hdimage;
      pr->hdimage = NULL;
      pr->device_type = AHCI_DEVICE_NONE;
      return;
    }
    pr->hdimage->heads = 16;
    pr->hdimage->spt = 63;
    pr->hdimage->cylinders = (unsigned) (pr->hdimage->hd_size / 16 / 63 / 512);
    BX_INFO(("port %d: HD '%s', '%s' mode, " FMT_LL "u sectors", port, path, image_mode,
             pr->hdimage->hd_size / 512));
  } else if (pr->device_type == AHCI_DEVICE_CDROM) {
    pr->cdrom = DEV_hdimage_init_cdrom(path);
    if (SIM->get_param_enum("status", base)->get() == BX_INSERTED) {
      if (pr->cdrom->insert_cdrom()) {
        BX_INFO(("port %d: CD-ROM '%s'", port, path));
      } else {
        BX_INFO(("port %d: CD-ROM media '%s' not present", port, path));
        SIM->get_param_enum("status", base)->set(BX_EJECTED);
      }
    } else {
      BX_INFO(("port %d: CD-ROM, media ejected", port));
    }
  }
}

void bx_ahci_c::reset(unsigned type)
{
  if (type == BX_RESET_HARDWARE) {
    pci_conf[0x04] = 0x00;
    pci_conf[0x05] = 0x00;
    pci_conf[0x84] = 0x00;
    pci_conf[0x85] = 0x00;
    for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
      s.port[p].clb = 0;
      s.port[p].clbu = 0;
      s.port[p].fb = 0;
      s.port[p].fbu = 0;
    }
  }
  hba_reset();
}

void bx_ahci_c::register_state(void)
{
  char name[8];

  bx_list_c *list = new bx_list_c(SIM->get_bochs_root(), "ahci", "AHCI State");
  register_pci_state(list);
  BXRS_HEX_PARAM_FIELD(list, ghc, s.ghc);
  BXRS_HEX_PARAM_FIELD(list, is, s.is);
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    sprintf(name, "port%d", p);
    bx_list_c *port = new bx_list_c(list, name);
    BXRS_HEX_PARAM_FIELD(port, clb, s.port[p].clb);
    BXRS_HEX_PARAM_FIELD(port, clbu, s.port[p].clbu);
    BXRS_HEX_PARAM_FIELD(port, fb, s.port[p].fb);
    BXRS_HEX_PARAM_FIELD(port, fbu, s.port[p].fbu);
    BXRS_HEX_PARAM_FIELD(port, is, s.port[p].is);
    BXRS_HEX_PARAM_FIELD(port, ie, s.port[p].ie);
    BXRS_HEX_PARAM_FIELD(port, cmd, s.port[p].cmd);
    BXRS_HEX_PARAM_FIELD(port, tfd, s.port[p].tfd);
    BXRS_HEX_PARAM_FIELD(port, sig, s.port[p].sig);
    BXRS_HEX_PARAM_FIELD(port, ssts, s.port[p].ssts);
    BXRS_HEX_PARAM_FIELD(port, sctl, s.port[p].sctl);
    BXRS_HEX_PARAM_FIELD(port, serr, s.port[p].serr);
    BXRS_HEX_PARAM_FIELD(port, sact, s.port[p].sact);
    BXRS_HEX_PARAM_FIELD(port, ci, s.port[p].ci);
    BXRS_HEX_PARAM_FIELD(port, sntf, s.port[p].sntf);
    BXRS_PARAM_BOOL(port, init_d2h_pending, s.port[p].init_d2h_pending);
  }
}

void bx_ahci_c::after_restore_state(void)
{
  bx_pci_device_c::after_restore_pci_state();
  update_irq();
}

// HBA and port reset

void bx_ahci_c::hba_reset(void)
{
  // GHC.AE is read-only one because CAP.SAM is set
  s.ghc = AHCI_GHC_AE;
  s.is = 0;
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    port_reset(p);
  }
  update_irq();
}

// GHC.HR keeps PxCLB/PxCLBU/PxFB/PxFBU, all other port registers are reset
// and every port performs a COMRESET (spec 10.4.3)
void bx_ahci_c::port_reset(unsigned port)
{
  ahci_port_t *pr = &s.port[port];

  pr->is = 0;
  pr->ie = 0;
  // no staggered spin-up and no cold presence detect: SUD and POD read as one
  pr->cmd = AHCI_PxCMD_SUD | AHCI_PxCMD_POD;
  pr->sctl = 0;
  pr->serr = 0;
  pr->sact = 0;
  pr->ci = 0;
  pr->sntf = 0;
  device_reset(port);
}

// device answers the COMRESET: link comes up and the device reports its
// signature with a D2H Register FIS
void bx_ahci_c::device_reset(unsigned port)
{
  ahci_port_t *pr = &s.port[port];

  if (pr->device_type == AHCI_DEVICE_NONE) {
    pr->ssts = 0;
    pr->tfd = 0x7f;
    pr->sig = 0xffffffff;
    pr->init_d2h_pending = false;
    return;
  }
  // negotiate the fastest speed allowed by PxSCTL.SPD (0 = no restriction)
  Bit32u speed = AHCI_SPD_GEN3;
  Bit32u speed_limit = (pr->sctl >> AHCI_SCTL_SPD_SHIFT) & 0xf;
  if ((speed_limit != 0) && (speed_limit < speed)) speed = speed_limit;
  pr->ssts = AHCI_SSTS_IPM_ACTIVE | (speed << AHCI_SSTS_SPD_SHIFT) | AHCI_SSTS_DET_PHY;
  // COMINIT received
  pr->serr |= AHCI_SERR_DIAG_X;
  if (pr->device_type == AHCI_DEVICE_DISK) {
    pr->sig = AHCI_SIG_ATA;
    pr->tfd = (0x01 << 8) | AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  } else {
    pr->sig = AHCI_SIG_ATAPI;
    pr->tfd = (0x01 << 8);
  }
  pr->init_d2h_pending = true;
  if (pr->cmd & AHCI_PxCMD_FRE) {
    post_init_d2h_fis(port);
  }
}

void bx_ahci_c::post_init_d2h_fis(unsigned port)
{
  ahci_port_t *pr = &s.port[port];
  Bit8u fis[20];

  if (!bus_master_enabled()) {
    BX_DEBUG(("port %d: bus master disabled, signature FIS delayed", port));
    return;
  }
  memset(fis, 0, sizeof(fis));
  fis[0] = AHCI_FIS_TYPE_REG_D2H;
  fis[2] = (Bit8u) pr->tfd;           // status
  fis[3] = (Bit8u) (pr->tfd >> 8);    // error
  fis[4] = (Bit8u) (pr->sig >> 8);    // LBA low
  fis[5] = (Bit8u) (pr->sig >> 16);   // LBA mid
  fis[6] = (Bit8u) (pr->sig >> 24);   // LBA high
  fis[12] = (Bit8u) pr->sig;          // sector count
  bx_phy_address addr = (((bx_phy_address) pr->fbu) << 32) | pr->fb;
  DEV_MEM_WRITE_PHYSICAL_DMA(addr + AHCI_RFIS_RFIS, sizeof(fis), fis);
  pr->init_d2h_pending = false;
  pr->is |= AHCI_PxIS_DHRS;
  BX_DEBUG(("port %d: signature FIS posted (sig=0x%08x tfd=0x%04x)", port, pr->sig, pr->tfd));
  update_irq();
}

// interrupts

// PCS and PRCS are not latched in PxIS, they mirror PxSERR.DIAG.X / DIAG.N
static Bit32u ahci_port_irq_status(const ahci_port_t *pr)
{
  Bit32u status = pr->is;
  if (pr->serr & AHCI_SERR_DIAG_X) status |= AHCI_PxIS_PCS;
  if (pr->serr & AHCI_SERR_DIAG_N) status |= AHCI_PxIS_PRCS;
  return status;
}

void bx_ahci_c::update_irq(void)
{
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    if (ahci_port_irq_status(&s.port[p]) & s.port[p].ie) {
      s.is |= (1 << p);
    }
  }
  bool level = (s.ghc & AHCI_GHC_IE) && (s.is != 0) && !(pci_conf[0x05] & 0x04);
  DEV_pci_set_irq(devfunc, pci_conf[0x3d], level);
}

// register access

bool bx_ahci_c::mem_read_handler(bx_phy_address addr, unsigned len, void *data, void *param)
{
  Bit8u *out = (Bit8u*) data;
  Bit32u offset = (Bit32u) (addr - theAHCI->pci_bar[5].addr);
  Bit32u dword_offset = 0xffffffff, value = 0;

  for (unsigned i = 0; i < len; i++) {
    Bit32u byte_offset = offset + i;
    if ((byte_offset & ~3) != dword_offset) {
      dword_offset = byte_offset & ~3;
      value = theAHCI->read_reg(dword_offset);
    }
    out[i] = (Bit8u) (value >> ((byte_offset & 3) * 8));
  }
  if (len == 4) {
    BX_DEBUG(("read  0x%03x = 0x%08x", offset, *((Bit32u*) data)));
  }
  return true;
}

bool bx_ahci_c::mem_write_handler(bx_phy_address addr, unsigned len, void *data, void *param)
{
  const Bit8u *in = (const Bit8u*) data;
  Bit32u offset = (Bit32u) (addr - theAHCI->pci_bar[5].addr);
  unsigned i = 0;

  if (len == 4) {
    BX_DEBUG(("write 0x%03x = 0x%08x", offset, *((Bit32u*) data)));
  }
  while (i < len) {
    Bit32u dword_offset = (offset + i) & ~3;
    Bit32u value = 0, byte_mask = 0;
    while ((i < len) && (((offset + i) & ~3) == dword_offset)) {
      unsigned shift = ((offset + i) & 3) * 8;
      value |= ((Bit32u) in[i]) << shift;
      byte_mask |= 0xff << shift;
      i++;
    }
    theAHCI->write_reg(dword_offset, value, byte_mask);
  }
  return true;
}

Bit32u bx_ahci_c::read_reg(Bit32u offset)
{
  if (offset >= AHCI_PORT_REGS_BASE) {
    unsigned port = (offset - AHCI_PORT_REGS_BASE) / AHCI_PORT_REGS_SIZE;
    if (port < AHCI_MAX_PORTS) {
      return read_port_reg(port, (offset - AHCI_PORT_REGS_BASE) % AHCI_PORT_REGS_SIZE);
    }
    return 0;
  }

  switch (offset) {
    case AHCI_REG_CAP:
      return s.cap;
    case AHCI_REG_GHC:
      return s.ghc;
    case AHCI_REG_IS:
      return s.is;
    case AHCI_REG_PI:
      return s.pi;
    case AHCI_REG_VS:
      return AHCI_VERSION_1_3_1;
    default:
      // CCC, enclosure management, CAP2, BOHC and vendor specific registers
      // are not implemented
      return 0;
  }
}

void bx_ahci_c::write_reg(Bit32u offset, Bit32u value, Bit32u byte_mask)
{
  if (offset >= AHCI_PORT_REGS_BASE) {
    unsigned port = (offset - AHCI_PORT_REGS_BASE) / AHCI_PORT_REGS_SIZE;
    if (port < AHCI_MAX_PORTS) {
      write_port_reg(port, (offset - AHCI_PORT_REGS_BASE) % AHCI_PORT_REGS_SIZE, value, byte_mask);
    }
    return;
  }

  switch (offset) {
    case AHCI_REG_GHC:
      value &= byte_mask;
      if (value & AHCI_GHC_HR) {
        BX_DEBUG(("HBA reset"));
        hba_reset();
      } else if (byte_mask & 0xff) {
        s.ghc = AHCI_GHC_AE | (value & AHCI_GHC_IE);
        update_irq();
      }
      break;
    case AHCI_REG_IS:
      s.is &= ~(value & byte_mask);
      update_irq();
      break;
    default:
      // read-only or not implemented
      break;
  }
}

Bit32u bx_ahci_c::read_port_reg(unsigned port, Bit32u reg)
{
  const ahci_port_t *pr = &s.port[port];

  switch (reg) {
    case AHCI_PxCLB:
      return pr->clb;
    case AHCI_PxCLBU:
      return pr->clbu;
    case AHCI_PxFB:
      return pr->fb;
    case AHCI_PxFBU:
      return pr->fbu;
    case AHCI_PxIS:
      return ahci_port_irq_status(pr);
    case AHCI_PxIE:
      return pr->ie;
    case AHCI_PxCMD:
      return pr->cmd;
    case AHCI_PxTFD:
      return pr->tfd;
    case AHCI_PxSIG:
      return pr->sig;
    case AHCI_PxSSTS:
      return pr->ssts;
    case AHCI_PxSCTL:
      return pr->sctl;
    case AHCI_PxSERR:
      return pr->serr;
    case AHCI_PxSACT:
      return pr->sact;
    case AHCI_PxCI:
      return pr->ci;
    case AHCI_PxSNTF:
      return pr->sntf;
    default:
      // PxFBS, PxDEVSLP and vendor specific registers are not implemented
      return 0;
  }
}

void bx_ahci_c::write_port_reg(unsigned port, Bit32u reg, Bit32u value, Bit32u byte_mask)
{
  ahci_port_t *pr = &s.port[port];

  // registers with read/write fields keep the bytes that are not written,
  // write-1 registers only see the written bytes
  Bit32u merged = (read_port_reg(port, reg) & ~byte_mask) | (value & byte_mask);
  value &= byte_mask;

  switch (reg) {
    case AHCI_PxCLB:
      pr->clb = merged & 0xfffffc00;
      break;
    case AHCI_PxCLBU:
      pr->clbu = merged;
      break;
    case AHCI_PxFB:
      pr->fb = merged & 0xffffff00;
      break;
    case AHCI_PxFBU:
      pr->fbu = merged;
      break;
    case AHCI_PxIS:
      pr->is &= ~(value & AHCI_PxIS_RWC_MASK);
      update_irq();
      break;
    case AHCI_PxIE:
      pr->ie = merged & AHCI_PxIE_RW_MASK;
      update_irq();
      break;
    case AHCI_PxCMD:
      write_port_cmd(port, merged);
      break;
    case AHCI_PxSCTL:
      write_port_sctl(port, merged);
      break;
    case AHCI_PxSERR:
      pr->serr &= ~(value & AHCI_SERR_RWC_MASK);
      update_irq();
      break;
    case AHCI_PxSACT:
      if (pr->cmd & AHCI_PxCMD_ST) {
        pr->sact |= value;
      }
      break;
    case AHCI_PxCI:
      if (pr->cmd & AHCI_PxCMD_ST) {
        pr->ci |= value;
        BX_DEBUG(("port %d: command issue 0x%08x (ci=0x%08x)", port, value, pr->ci));
      }
      break;
    case AHCI_PxSNTF:
      pr->sntf &= ~(value & 0xffff);
      break;
    default:
      // read-only or not implemented
      break;
  }
}

void bx_ahci_c::write_port_cmd(unsigned port, Bit32u value)
{
  ahci_port_t *pr = &s.port[port];
  Bit32u old_cmd = pr->cmd;

  pr->cmd = (old_cmd & ~AHCI_PxCMD_RW_MASK) | (value & AHCI_PxCMD_RW_MASK);

  // FIS receive enable, FR follows FRE
  if (value & AHCI_PxCMD_FRE) {
    pr->cmd |= AHCI_PxCMD_FRE | AHCI_PxCMD_FR;
    if (!(old_cmd & AHCI_PxCMD_FRE) && pr->init_d2h_pending) {
      post_init_d2h_fis(port);
    }
  } else {
    pr->cmd &= ~(AHCI_PxCMD_FRE | AHCI_PxCMD_FR);
  }

  // command list start, CR follows ST
  if (value & AHCI_PxCMD_ST) {
    pr->cmd |= AHCI_PxCMD_ST | AHCI_PxCMD_CR;
  } else if (old_cmd & AHCI_PxCMD_ST) {
    // clearing ST clears the command slots and the current command slot
    pr->cmd &= ~(AHCI_PxCMD_ST | AHCI_PxCMD_CR | AHCI_PxCMD_CCS_MASK);
    pr->ci = 0;
    pr->sact = 0;
  }

  // command list override clears BSY and DRQ, CLO reads back as zero
  if (value & AHCI_PxCMD_CLO) {
    pr->tfd &= ~(AHCI_TFD_STS_BSY | AHCI_TFD_STS_DRQ);
  }

  // ICC transitions complete immediately and ICC reads back as zero
}

void bx_ahci_c::write_port_sctl(unsigned port, Bit32u value)
{
  ahci_port_t *pr = &s.port[port];
  Bit32u old_det = pr->sctl & AHCI_SCTL_DET_MASK;

  pr->sctl = value & AHCI_SCTL_RW_MASK;
  Bit32u new_det = pr->sctl & AHCI_SCTL_DET_MASK;

  if (new_det == AHCI_SCTL_DET_INIT) {
    // COMRESET asserted: link down, device busy
    pr->ssts = 0;
    pr->tfd = AHCI_TFD_STS_BSY;
    pr->init_d2h_pending = false;
  } else if (new_det != 0) {
    // interface disabled (DET=4) or reserved value: link offline
    pr->ssts = 4;
  } else if (old_det != 0) {
    BX_DEBUG(("port %d: COMRESET", port));
    device_reset(port);
    update_irq();
  }
}

// pci configuration space write callback handler
void bx_ahci_c::pci_write_handler(Bit8u address, Bit32u value, unsigned io_len)
{
  bool irq_change = false;

  BX_DEBUG_PCI_WRITE(address, value, io_len);
  for (unsigned i = 0; i < io_len; i++) {
    Bit8u value8 = (value >> (i*8)) & 0xff;
    switch (address + i) {
      case 0x04:
        // memory space and bus master enable, no i/o space
        pci_conf[0x04] = value8 & 0x06;
        break;
      case 0x05:
        // interrupt disable
        irq_change = ((pci_conf[0x05] ^ value8) & 0x04) != 0;
        pci_conf[0x05] = value8 & 0x04;
        break;
      case 0x0c:
      case 0x0d:
        pci_conf[address + i] = value8;
        break;
      case 0x84:
        // power state
        pci_conf[0x84] = value8 & 0x03;
        break;
      default:
        // read-only or not implemented
        break;
    }
  }
  if (irq_change) {
    update_irq();
  }
  // a signature FIS waiting for bus master enable
  if (bus_master_enabled()) {
    for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
      if (s.port[p].init_d2h_pending && (s.port[p].cmd & AHCI_PxCMD_FRE)) {
        post_init_d2h_fis(p);
      }
    }
  }
}

#endif // BX_SUPPORT_PCI && BX_SUPPORT_AHCI
