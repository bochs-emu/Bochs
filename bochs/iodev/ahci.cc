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
//  ATA command layer and IDENTIFY data ported from the QEMU IDE emulation:
//
//  Copyright (c) 2003 Fabrice Bellard
//  Copyright (c) 2006 Openedhand Ltd.
//
//  Permission is hereby granted, free of charge, to any person obtaining a copy
//  of this software and associated documentation files (the "Software"), to deal
//  in the Software without restriction, including without limitation the rights
//  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//  copies of the Software, and to permit persons to whom the Software is
//  furnished to do so, subject to the following conditions:
//
//  The above copyright notice and this permission notice shall be included in
//  all copies or substantial portions of the Software.
//
//  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
//  THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
//  THE SOFTWARE.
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
#include "usb/scsi_device.h"

#define LOG_THIS theAHCI->

bx_ahci_c *theAHCI = NULL;

// i/o BAR: legacy bus master IDE registers (00h - 0Fh), Index-Data Pair (Index: word/dword, Data: dword only)
static const Bit8u ahci_idp_iomask[AHCI_IDP_BAR_SIZE] = {
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  6, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static const char *ahci_device_type_names[] = { "none", "disk", "cdrom", NULL };

// builtin configuration handling functions

void ahci_init_options(void)
{
  char name[8], label[16];

  bx_list_c *pci = (bx_list_c*) SIM->get_param("pci");
  bx_list_c *ahci = new bx_list_c(pci, "ahci", "AHCI SATA Controller");
  ahci->set_options(ahci->SHOW_PARENT | ahci->USE_BOX_TITLE);
  bx_param_bool_c *enabled = new bx_param_bool_c(ahci,
    "enabled",
    "Enable AHCI emulation",
    "Enables the AHCI SATA controller emulation",
    1);
  for (int p = 0; p < AHCI_MAX_PORTS; p++) {
    sprintf(name, "port%d", p);
    sprintf(label, "SATA port %d", p);
    bx_list_c *port = new bx_list_c(ahci, name, label);
    port->set_options(port->SERIES_ASK);
    bx_param_enum_c *type = new bx_param_enum_c(port,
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
    bx_param_enum_c *mode = new bx_param_enum_c(port,
      "mode",
      "Type of disk image",
      "Mode of the SATA harddisk",
      bx_hdimage_ctl.get_mode_names(),
      0, 0);
    bx_param_filename_c *journal = new bx_param_filename_c(port,
      "journal",
      "Path of journal file",
      "Pathname of the journal file",
      "", BX_PATHNAME_LEN);
    journal->set_ask_format("Enter path of journal file: [%s]");
    bx_list_c *deplist = new bx_list_c(NULL);
    deplist->add(journal);
    mode->set_dependent_list(deplist, 0);
    mode->set_dependent_bitmap(bx_hdimage_ctl.get_mode_id("undoable"), 1);
    mode->set_dependent_bitmap(bx_hdimage_ctl.get_mode_id("volatile"), 1);
    mode->set_dependent_bitmap(bx_hdimage_ctl.get_mode_id("vvfat"), 1);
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
    type->set_dependent_list(port->clone(), 0);
    type->set_dependent_bitmap(AHCI_DEVICE_DISK, 0x2f);
    type->set_dependent_bitmap(AHCI_DEVICE_CDROM, 0x33);
  }
  enabled->set_dependent_list(ahci->clone());
}

Bit32s ahci_options_parser(const char *context, int num_params, char *params[])
{
  char name[16];
  long nport = -1;

  if (!strcmp(params[0], "ahci")) {
    bx_list_c *base = (bx_list_c*) SIM->get_param(BXPN_AHCI);
    for (int i = 1; i < num_params; i++) {
      if (!strncmp(params[i], "enabled=", 8)) {
        SIM->get_param_bool(BXPN_AHCI_ENABLED)->set(atol(&params[i][8]));
      } else if (!strncmp(params[i], "port=", 5)) {
        nport = atol(&params[i][5]);
        if ((nport < 0) || (nport >= AHCI_MAX_PORTS)) {
          BX_ERROR(("%s: ahci: port number out of range: '%s'", context, params[i]));
          return -1;
        }
      } else if (nport >= 0) {
        sprintf(name, "port%d", (int)nport);
        bx_list_c *port = (bx_list_c*) SIM->get_param(name, base);
        if (SIM->parse_param_from_list(context, params[i], port) < 0) {
          BX_ERROR(("%s: ahci: malformed parameter '%s'", context, params[i]));
          return -1;
        }
      } else {
        BX_ERROR(("%s: ahci: no port number selected", context));
        return -1;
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
  bool enabled = SIM->get_param_bool(BXPN_AHCI_ENABLED)->get();
  if (!enabled) {
    fprintf(fp, "ahci: enabled=0\n");
  } else {
    for (int p = 0; p < AHCI_MAX_PORTS; p++) {
      sprintf(name, "port%d", p);
      bx_list_c *port = (bx_list_c*) SIM->get_param(name, base);
      int type = SIM->get_param_enum("type", port)->get();
      if (type != AHCI_DEVICE_NONE) {
        fprintf(fp, "ahci: port=%d, type=%s, path=\"%s\"", p, ahci_device_type_names[type],
                SIM->get_param_string("path", port)->getptr());
        if (type == AHCI_DEVICE_DISK) {
          fprintf(fp, ", mode=%s", SIM->get_param_enum("mode", port)->get_selected());
          if (!SIM->get_param_string("journal", port)->isempty()) {
            fprintf(fp, ", journal=\"%s\"", SIM->get_param_string("journal", port)->getptr());
          }
        } else {
          fprintf(fp, ", status=%s", SIM->get_param_enum("status", port)->get_selected());
        }
        fprintf(fp, ", model=\"%s\"\n", SIM->get_param_string("model", port)->getptr());
      }
    }
  }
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
  timer_index = BX_NULL_TIMER_HANDLE;
  rt_conf_id = -1;
  io_buffer = NULL;
  scsi_done = false;
  scsi_status = 0;
  scsi_data_len = 0;
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    s.port[p].busy_slot = -1;
    s.port[p].statusbar_id = -1;
  }
}

bx_ahci_c::~bx_ahci_c()
{
  char name[8];

  if (rt_conf_id >= 0) {
    SIM->unregister_runtime_config_handler(rt_conf_id);
  }
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    if (s.port[p].hdimage != NULL) {
      s.port[p].hdimage->close();
      delete s.port[p].hdimage;
    }
    if (s.port[p].scsi_dev != NULL) {
      delete s.port[p].scsi_dev;
      sprintf(name, "port%d", p);
      bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));
      SIM->get_param_string("path", base)->set_handler(NULL);
      SIM->get_param_enum("status", base)->set_handler(NULL);
      sprintf(name, "sata%d", p);
      ((bx_list_c*) SIM->get_param(BXPN_MENU_RUNTIME_CDROM))->remove(name);
    }
    if (s.port[p].cdrom != NULL) {
      delete s.port[p].cdrom;
    }
  }
  if (io_buffer != NULL) {
    delete [] io_buffer;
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
  init_bar_io(AHCI_IDP_BAR, AHCI_IDP_BAR_SIZE, idp_read_handler, idp_write_handler, &ahci_idp_iomask[0]);
  init_bar_mem(5, AHCI_MMIO_SIZE, mem_read_handler, mem_write_handler);
  pci_conf[0x06] = 0x10; // capabilities list
  pci_conf[0x07] = 0x02; // DEVSEL timing medium
  pci_conf[0x34] = 0x80; // capabilities pointer
  // PCI power management capability (next: SATA capability)
  pci_conf[0x80] = 0x01;
  pci_conf[0x81] = 0xa8;
  pci_conf[0x82] = 0x03; // PM spec version 1.2
  pci_conf[0x83] = 0x00;
  // SATA capability (no next capability), locates the Index-Data Pair
  pci_conf[0xa8] = 0x12;
  pci_conf[0xa9] = 0x00;
  pci_conf[0xaa] = 0x10; // SATA capability revision 1.0
  pci_conf[0xab] = 0x00;
  // SATACR1: BAROFST (bits 23:4, in dwords), BARLOC (bits 3:0, BAR config register in dwords)
  pci_conf[0xac] = ((AHCI_IDP_INDEX >> 2) << 4) | ((0x10 >> 2) + AHCI_IDP_BAR);

  // ICH8: section 12.1.33 (byte sized)
  // ICH9: section 14.1.30 (word sized)
  //  bits 7:6 = 00 = IDE mode
  //             01 = AHCI mode
  //             10 = RAID mode
  //             11 = reserved
  //     bit 5 =  0 = Up to 4 ports on controller 1 (0,1,2,3) (ex: dev 31, func 2)
  //                    and 2 ports on controller 2 (4,5) (ex: dev 31, func 5)
  //              1 = Up to 6 ports on controller 1 (0,1,2,3,4,5) (ex: dev 31, func 2)
  //                    and 0 ports on controller 2 (ex: dev 31, func 5)
  //   (specs state that in AHCI mode, bit 5 should be 1, only one controller)
  pci_conf[0x90] = 0x60;
  pci_conf[0x91] = 0x00;

  s.cap = (AHCI_MAX_PORTS - 1) | ((AHCI_NUM_CMD_SLOTS - 1) << AHCI_CAP_NCS_SHIFT) |
          AHCI_CAP_PMD | AHCI_CAP_SAM | (3 << AHCI_CAP_ISS_SHIFT) | AHCI_CAP_SAL |
          AHCI_CAP_SCLO | AHCI_CAP_SNCQ | AHCI_CAP_S64A;
  s.pi = (1 << AHCI_MAX_PORTS) - 1;

  io_buffer = new Bit8u[AHCI_IO_BUFFER_SECTORS * 512];
  timer_index = DEV_register_timer(this, timer_handler, AHCI_CMD_DELAY, 0, 0, "ahci");

  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    attach_device(p);
    if ((s.port[p].device_type == AHCI_DEVICE_CDROM) && (rt_conf_id < 0)) {
      rt_conf_id = SIM->register_runtime_config_handler(this, runtime_config_handler);
    }
  }

  BX_INFO(("AHCI initialized"));
}

void bx_ahci_c::attach_device(unsigned port)
{
  char name[8], sbtext[8];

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
    sprintf(sbtext, "SATA%d", port);
    pr->statusbar_id = bx_gui->register_statusitem(sbtext, 1);
  } else if (pr->device_type == AHCI_DEVICE_CDROM) {
    pr->cdrom = DEV_hdimage_init_cdrom(path);
    // the SCSI device executes the ATAPI commands
    sprintf(sbtext, "SATACD%d", port);
    pr->scsi_dev = new scsi_device_t(pr->cdrom, 0, scsi_completion, this, sbtext);
    if (SIM->get_param_enum("status", base)->get() == BX_INSERTED) {
      if (pr->cdrom->insert_cdrom()) {
        BX_INFO(("port %d: CD-ROM '%s'", port, path));
        pr->scsi_dev->set_inserted(true);
      } else {
        BX_INFO(("port %d: CD-ROM media '%s' not present", port, path));
        SIM->get_param_enum("status", base)->set(BX_EJECTED);
      }
    } else {
      BX_INFO(("port %d: CD-ROM, media ejected", port));
    }
    // media change at runtime
    bx_list_c *cdrom_rt = (bx_list_c*) SIM->get_param(BXPN_MENU_RUNTIME_CDROM);
    sprintf(name, "sata%d", port);
    bx_list_c *menu = new bx_list_c(cdrom_rt, name, base->get_title());
    menu->set_options(menu->SERIES_ASK | menu->USE_BOX_TITLE);
    menu->add(SIM->get_param("path", base));
    menu->add(SIM->get_param("status", base));
    base->set_device_param(pr);
    SIM->get_param_string("path", base)->set_handler(cdrom_path_handler);
    SIM->get_param_enum("status", base)->set_handler(cdrom_status_handler);
  }
}

void bx_ahci_c::reset(unsigned type)
{
  if (type == BX_RESET_HARDWARE) {
    pci_conf[0x04] = 0x00;
    pci_conf[0x05] = 0x00;
    pci_conf[0x84] = 0x00;
    pci_conf[0x85] = 0x00;
    pci_conf[0x90] = 0x60;
    pci_conf[0x91] = 0x00;
    s.idp_index = 0;
    for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
      s.port[p].clb = 0;
      s.port[p].clbu = 0;
      s.port[p].fb = 0;
      s.port[p].fbu = 0;
      // power-on defaults of the device settings
      ahci_drive_t *d = &s.port[p].drive;
      if (s.port[p].hdimage != NULL) {
        d->heads = s.port[p].hdimage->heads;
        d->sectors = s.port[p].hdimage->spt;
      }
      d->xfer_mode = AHCI_XFER_MODE_DEFAULT;
      d->write_cache = true;
      d->reset_reverts = false;
    }
  }
  bx_pc_system.deactivate_timer(timer_index);
  hba_reset();
}

void bx_ahci_c::register_state(void)
{
  char name[8];

  bx_list_c *list = new bx_list_c(SIM->get_bochs_root(), "ahci", "AHCI State");
  register_pci_state(list);
  BXRS_HEX_PARAM_FIELD(list, ghc, s.ghc);
  BXRS_HEX_PARAM_FIELD(list, is, s.is);
  BXRS_HEX_PARAM_FIELD(list, idp_index, s.idp_index);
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
    BXRS_HEX_PARAM_FIELD(port, port_state, s.port[p].port_state);
    if (s.port[p].hdimage != NULL) {
      s.port[p].hdimage->register_state(port);
    }
    if (s.port[p].scsi_dev != NULL) {
      s.port[p].scsi_dev->register_state(port, "scsidev");
      BXRS_DEC_PARAM_FIELD(port, cdrom_changed, s.port[p].cdrom_changed);
    }
    ahci_drive_t *d = &s.port[p].drive;
    bx_list_c *drive = new bx_list_c(port, "drive");
    BXRS_HEX_PARAM_FIELD(drive, feature, d->feature);
    BXRS_HEX_PARAM_FIELD(drive, hob_feature, d->hob_feature);
    BXRS_HEX_PARAM_FIELD(drive, error, d->error);
    BXRS_HEX_PARAM_FIELD(drive, status, d->status);
    BXRS_HEX_PARAM_FIELD(drive, nsector, d->nsector);
    BXRS_HEX_PARAM_FIELD(drive, sector, d->sector);
    BXRS_HEX_PARAM_FIELD(drive, lcyl, d->lcyl);
    BXRS_HEX_PARAM_FIELD(drive, hcyl, d->hcyl);
    BXRS_HEX_PARAM_FIELD(drive, hob_sector, d->hob_sector);
    BXRS_HEX_PARAM_FIELD(drive, hob_lcyl, d->hob_lcyl);
    BXRS_HEX_PARAM_FIELD(drive, hob_hcyl, d->hob_hcyl);
    BXRS_HEX_PARAM_FIELD(drive, select, d->select);
    BXRS_PARAM_BOOL(drive, lba48, d->lba48);
    BXRS_DEC_PARAM_FIELD(drive, heads, d->heads);
    BXRS_DEC_PARAM_FIELD(drive, sectors, d->sectors);
    BXRS_DEC_PARAM_FIELD(drive, mult_sectors, d->mult_sectors);
    BXRS_HEX_PARAM_FIELD(drive, xfer_mode, d->xfer_mode);
    BXRS_PARAM_BOOL(drive, write_cache, d->write_cache);
    BXRS_PARAM_BOOL(drive, reset_reverts, d->reset_reverts);
    BXRS_DEC_PARAM_FIELD(drive, req_nb_sectors, d->req_nb_sectors);
  }
}

void bx_ahci_c::after_restore_state(void)
{
  bx_pci_device_c::after_restore_pci_state();
  update_irq();
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    if ((s.port[p].cmd & AHCI_PxCMD_ST) && s.port[p].ci) {
      start_cmd_timer();
    }
  }
}

// CD-ROM media change

void bx_ahci_c::runtime_config_handler(void *this_ptr)
{
  ((bx_ahci_c *) this_ptr)->runtime_config();
}

void bx_ahci_c::runtime_config(void)
{
  char name[8];

  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    if (s.port[p].status_changed) {
      sprintf(name, "port%d", p);
      bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));
      bool inserted = (SIM->get_param_enum("status", base)->get() == BX_INSERTED);
      set_cd_media(p, false);
      if (inserted) {
        set_cd_media(p, true);
      }
      // setting the status parameter above marks the port changed again
      s.port[p].status_changed = false;
    }
  }
}

void bx_ahci_c::set_cd_media(unsigned port, bool inserted)
{
  ahci_port_t *pr = &s.port[port];
  char name[8];

  sprintf(name, "port%d", port);
  bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));
  if (inserted) {
    const char *path = SIM->get_param_string("path", base)->getptr();
    if (pr->cdrom->insert_cdrom(path)) {
      BX_INFO(("port %d: CD-ROM media '%s' inserted", port, path));
      pr->scsi_dev->set_inserted(true);
      // the guest is told about the new media by its next command
      pr->cdrom_changed = 1;
    } else {
      BX_ERROR(("port %d: could not open CD-ROM media '%s'", port, path));
      inserted = false;
    }
  } else if (pr->scsi_dev->get_inserted()) {
    pr->cdrom->eject_cdrom();
    pr->scsi_dev->set_inserted(false);
    BX_INFO(("port %d: CD-ROM media ejected", port));
  }
  SIM->get_param_enum("status", base)->set(inserted ? BX_INSERTED : BX_EJECTED);
}

Bit64s bx_ahci_c::cdrom_status_handler(bx_param_c *param, bool set, Bit64s val)
{
  if (set) {
    ahci_port_t *pr = (ahci_port_t *) param->get_parent()->get_device_param();
    if (pr != NULL) {
      if ((val == BX_INSERTED) || !pr->scsi_dev->get_locked()) {
        pr->status_changed = true;
      } else {
        BX_ERROR(("cdrom tray locked: eject failed"));
        return BX_INSERTED;
      }
    }
  }
  return val;
}

const char *bx_ahci_c::cdrom_path_handler(bx_param_string_c *param, bool set,
                                          const char *oldval, const char *val, int maxlen)
{
  if (set) {
    if (strlen(val) < 1) {
      val = "none";
    }
    ahci_port_t *pr = (ahci_port_t *) param->get_parent()->get_device_param();
    if (pr != NULL) {
      if (!pr->scsi_dev->get_locked()) {
        pr->status_changed = true;
      } else {
        val = oldval;
        BX_ERROR(("cdrom tray locked: path change failed"));
      }
    }
  }
  return val;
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
  pr->port_state = AHCI_PORT_STATE_RUN;
  pr->busy_slot = -1;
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
  // like QEMU, PxSERR.DIAG.X is not set: it would keep PxIS.PCS pending and
  // Windows 7 msahci enables PxIE.PCS before its interrupt handler is connected
  drive_reset(port);
}

// device reset by COMRESET or by SRST (QEMU ahci_reset_port)
void bx_ahci_c::drive_reset(unsigned port)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;

  pr->sact = 0;
  pr->ci = 0;
  pr->busy_slot = -1;
  pr->port_state = AHCI_PORT_STATE_RUN;

  ide_reset(port);
  // the device reports its signature with diagnostic code 01h; unlike QEMU
  // the status is DRDY|DSC for ATA and 0 for ATAPI devices
  if (pr->device_type == AHCI_DEVICE_DISK) {
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  } else {
    d->status = 0;
  }
  d->error = 0x01;
  // PxTFD and PxSIG follow the first D2H FIS even if it can not be posted yet
  pr->tfd = (d->error << 8) | d->status;
  pr->sig = (d->hcyl << 24) | (d->lcyl << 16) | (d->sector << 8) | (d->nsector & 0xff);
  pr->init_d2h_pending = true;
  init_d2h(port);
}

void bx_ahci_c::ide_reset(unsigned port)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;

  if (d->reset_reverts && (pr->hdimage != NULL)) {
    d->reset_reverts = false;
    d->heads = pr->hdimage->heads;
    d->sectors = pr->hdimage->spt;
  }
  d->mult_sectors = AHCI_MAX_MULT_SECTORS;
  d->feature = 0;
  d->error = 0;
  d->nsector = 0;
  d->sector = 0;
  d->lcyl = 0;
  d->hcyl = 0;
  d->hob_feature = 0;
  d->hob_sector = 0;
  d->hob_lcyl = 0;
  d->hob_hcyl = 0;
  d->select = ATA_DEV_ALWAYS_ON;
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  d->lba48 = false;
  set_signature(port);
}

void bx_ahci_c::set_signature(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  d->select &= ~ATA_DEV_HS;
  d->nsector = 1;
  d->sector = 1;
  if (s.port[port].device_type == AHCI_DEVICE_CDROM) {
    d->lcyl = 0x14;
    d->hcyl = 0xeb;
  } else {
    d->lcyl = 0;
    d->hcyl = 0;
  }
}

// post the signature FIS once the FIS receive area is enabled
void bx_ahci_c::init_d2h(unsigned port)
{
  if (s.port[port].init_d2h_pending && write_fis_d2h(port, true)) {
    s.port[port].init_d2h_pending = false;
    BX_DEBUG(("port %d: signature FIS posted (sig=0x%08x tfd=0x%04x)", port,
              s.port[port].sig, s.port[port].tfd));
  }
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

// Index-Data Pair: access to the memory mapped registers through i/o ports

Bit32u bx_ahci_c::idp_read_handler(void *this_ptr, Bit32u address, unsigned io_len)
{
  bx_ahci_c *class_ptr = (bx_ahci_c *) this_ptr;
  Bit32u offset = address - class_ptr->pci_bar[AHCI_IDP_BAR].addr;
  Bit32u value = 0;

  switch (offset) {
    case AHCI_IDP_INDEX:
      value = class_ptr->s.idp_index;
      break;
    case AHCI_IDP_DATA:
      value = class_ptr->read_reg(class_ptr->s.idp_index);
      BX_DEBUG(("IDP read  0x%03x = 0x%08x", class_ptr->s.idp_index, value));
      break;
    default:
      // legacy bus master IDE registers are not implemented
      break;
  }
  return value;
}

void bx_ahci_c::idp_write_handler(void *this_ptr, Bit32u address, Bit32u value, unsigned io_len)
{
  bx_ahci_c *class_ptr = (bx_ahci_c *) this_ptr;
  Bit32u offset = address - class_ptr->pci_bar[AHCI_IDP_BAR].addr;

  switch (offset) {
    case AHCI_IDP_INDEX:
      class_ptr->s.idp_index = value & (AHCI_MMIO_SIZE - 1) & ~3;
      break;
    case AHCI_IDP_DATA:
      BX_DEBUG(("IDP write 0x%03x = 0x%08x", class_ptr->s.idp_index, value));
      class_ptr->write_reg(class_ptr->s.idp_index, value, 0xffffffff);
      break;
    default:
      // legacy bus master IDE registers are not implemented
      break;
  }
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
        start_cmd_timer();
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
    if (!(old_cmd & AHCI_PxCMD_FRE)) {
      init_d2h(port);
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
  if ((pr->cmd & AHCI_PxCMD_ST) && pr->ci) {
    start_cmd_timer();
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

// command list processing
//
// The command engine and the ATA command set are ported from the QEMU AHCI
// (hw/ide/ahci.c) and IDE core (hw/ide/core.c) emulation. QEMU completes
// data transfers asynchronously, here every command completes inside the
// timer handler: QEMU completion callbacks are folded into loops.

static Bit32u ahci_get_le32(const Bit8u *p)
{
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((Bit32u) p[3] << 24);
}

void bx_ahci_c::timer_handler(void *this_ptr)
{
  ((bx_ahci_c *) this_ptr)->timer();
}

void bx_ahci_c::timer(void)
{
  for (unsigned p = 0; p < AHCI_MAX_PORTS; p++) {
    check_cmd(p);
  }
}

void bx_ahci_c::start_cmd_timer(void)
{
  bx_pc_system.activate_timer(timer_index, AHCI_CMD_DELAY, 0);
}

void bx_ahci_c::trigger_irq(unsigned port, Bit32u irq)
{
  s.port[port].is |= irq;
  update_irq();
}

void bx_ahci_c::check_cmd(unsigned port)
{
  ahci_port_t *pr = &s.port[port];

  if (!(pr->cmd & AHCI_PxCMD_ST)) return;
  // like QEMU, a failed command (still set in PxCI) does not stop the
  // engine: it runs again when software writes PxCI. Guests rely on it,
  // e.g. SeaBIOS before 1.16.3 never clears PxCMD.ST after a timeout.
  for (unsigned slot = 0; (slot < AHCI_NUM_CMD_SLOTS) && pr->ci; slot++) {
    if (pr->ci & (1 << slot)) {
      handle_cmd(port, slot);
    }
  }
}

void bx_ahci_c::handle_cmd(unsigned port, unsigned slot)
{
  ahci_port_t *pr = &s.port[port];
  Bit8u hdr[16], cmd_fis[AHCI_CMD_TBL_PRDT];

  if (pr->device_type == AHCI_DEVICE_NONE) {
    BX_DEBUG(("port %d: command issued with no device attached", port));
    return;
  }
  if (!bus_master_enabled()) {
    BX_ERROR(("port %d: command issued with bus master disabled", port));
    return;
  }
  pr->cmd_hdr = ((((Bit64u) pr->clbu) << 32) | pr->clb) + slot * 32;
  DEV_MEM_READ_PHYSICAL_DMA(pr->cmd_hdr, sizeof(hdr), hdr);
  Bit32u dw0 = ahci_get_le32(hdr);
  pr->cmd_opts = (Bit16u) dw0;
  pr->cmd_prdtl = (Bit16u) (dw0 >> 16);
  pr->cmd_tbl = ((((Bit64u) ahci_get_le32(hdr + 12)) << 32) | ahci_get_le32(hdr + 8)) & ~BX_CONST64(0x7f);
  DEV_MEM_READ_PHYSICAL_DMA(pr->cmd_tbl, sizeof(cmd_fis), cmd_fis);

  pr->cmd = (pr->cmd & ~AHCI_PxCMD_CCS_MASK) | (slot << AHCI_PxCMD_CCS_SHIFT);

  if (cmd_fis[0] == AHCI_FIS_TYPE_REG_H2D) {
    handle_reg_h2d_fis(port, slot, cmd_fis);
  } else {
    BX_ERROR(("port %d slot %d: unhandled FIS type 0x%02x", port, slot, cmd_fis[0]));
  }
}

void bx_ahci_c::handle_reg_h2d_fis(unsigned port, unsigned slot, const Bit8u *cmd_fis)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;

  if (cmd_fis[1] & 0x0f) {
    BX_ERROR(("port %d: port multiplier FIS ignored (pmp=%d)", port, cmd_fis[1] & 0x0f));
    return;
  }
  if (cmd_fis[1] & 0x70) {
    BX_ERROR(("port %d: H2D FIS with reserved bits set ignored", port));
    return;
  }

  if (!(cmd_fis[1] & AHCI_FIS_H2D_C)) {
    // device control register update: software reset (spec 10.4.1)
    if (pr->port_state == AHCI_PORT_STATE_RUN) {
      if (cmd_fis[15] & ATA_CTL_SRST) {
        pr->port_state = AHCI_PORT_STATE_RESET;
        // the device sends no D2H FIS for SRST set, software has to use
        // "Clear Busy upon R_OK" to complete the command
        if (pr->cmd_opts & AHCI_CMD_CLR_BUSY) {
          clear_cmd_issue(port, slot);
        }
      }
    } else {
      if (!(cmd_fis[15] & ATA_CTL_SRST)) {
        // SRST cleared: the device runs diagnostics and sends the signature
        BX_DEBUG(("port %d: software reset", port));
        drive_reset(port);
      }
    }
    return;
  }

  // READ/WRITE FPDMA QUEUED, on a CD-ROM they are aborted by exec_cmd
  if (((cmd_fis[2] == ATA_CMD_READ_FPDMA_QUEUED) ||
       (cmd_fis[2] == ATA_CMD_WRITE_FPDMA_QUEUED)) &&
      (pr->device_type == AHCI_DEVICE_DISK)) {
    process_ncq_command(port, slot, cmd_fis);
    return;
  }

  // load the shadow registers from the FIS
  d->feature = cmd_fis[3];
  d->sector = cmd_fis[4];       // LBA 7:0
  d->lcyl = cmd_fis[5];         // LBA 15:8
  d->hcyl = cmd_fis[6];         // LBA 23:16
  d->select = cmd_fis[7];       // LBA 27:24 (LBA28)
  d->hob_sector = cmd_fis[8];   // LBA 31:24
  d->hob_lcyl = cmd_fis[9];     // LBA 39:32
  d->hob_hcyl = cmd_fis[10];    // LBA 47:40
  d->hob_feature = cmd_fis[11];
  d->nsector = (cmd_fis[13] << 8) | cmd_fis[12];

  // copy the ATAPI command packet for the PACKET command
  if (pr->cmd_opts & AHCI_CMD_ATAPI) {
    memcpy(pr->atapi_packet, &cmd_fis[AHCI_CMD_TBL_ACMD], sizeof(pr->atapi_packet));
  }

  d->error = 0;
  pr->done_first_drq = false;
  // reset the transferred byte count
  pr->io_buffer_offset = 0;
  commit_buf(port, 0);

  // a non-NCQ command clears its PxCI bit when it has completed
  pr->busy_slot = slot;

  BX_DEBUG(("port %d slot %d: ATA command 0x%02x", port, slot, cmd_fis[2]));
  exec_cmd(port, cmd_fis[2]);
}

void bx_ahci_c::clear_cmd_issue(unsigned port, unsigned slot)
{
  ahci_port_t *pr = &s.port[port];

  if (!(pr->drive.status & AHCI_TFD_STS_ERR) &&
      !(pr->drive.status & (AHCI_TFD_STS_BSY | AHCI_TFD_STS_DRQ))) {
    pr->ci &= ~(1 << slot);
  }
}

// non-NCQ command is done
void bx_ahci_c::cmd_done(unsigned port)
{
  ahci_port_t *pr = &s.port[port];

  if (pr->busy_slot != -1) {
    clear_cmd_issue(port, pr->busy_slot);
    pr->busy_slot = -1;
  }
  // PxCI is cleared after the D2H FIS has been received, but the FIS raises
  // the interrupt, so the two are done in reverse order
  write_fis_d2h(port, true);
}

bool bx_ahci_c::write_fis_d2h(unsigned port, bool d2h_fis_i)
{
  ahci_port_t *pr = &s.port[port];
  const ahci_drive_t *d = &pr->drive;
  Bit8u fis[20];

  if (!(pr->cmd & AHCI_PxCMD_FR) || !bus_master_enabled()) {
    return false;
  }
  memset(fis, 0, sizeof(fis));
  fis[0] = AHCI_FIS_TYPE_REG_D2H;
  fis[1] = d2h_fis_i ? (1 << 6) : 0;  // interrupt bit
  fis[2] = d->status;
  fis[3] = d->error;
  fis[4] = d->sector;
  fis[5] = d->lcyl;
  fis[6] = d->hcyl;
  fis[7] = d->select;
  fis[8] = d->hob_sector;
  fis[9] = d->hob_lcyl;
  fis[10] = d->hob_hcyl;
  fis[12] = (Bit8u) d->nsector;
  fis[13] = (Bit8u) (d->nsector >> 8);
  bx_phy_address addr = (((bx_phy_address) pr->fbu) << 32) | pr->fb;
  DEV_MEM_WRITE_PHYSICAL_DMA(addr + AHCI_RFIS_RFIS, sizeof(fis), fis);

  // update shadow registers
  pr->tfd = (d->error << 8) | d->status;

  // TFES is raised if ERR is set, regardless of the I bit
  if (d->status & AHCI_TFD_STS_ERR) {
    trigger_irq(port, AHCI_PxIS_TFES);
  } else if (d2h_fis_i) {
    trigger_irq(port, AHCI_PxIS_DHRS);
  }
  return true;
}

void bx_ahci_c::write_fis_pio(unsigned port, Bit16u len, bool to_host, bool pio_fis_i)
{
  ahci_port_t *pr = &s.port[port];
  const ahci_drive_t *d = &pr->drive;
  Bit8u fis[20];

  if (!(pr->cmd & AHCI_PxCMD_FR) || !bus_master_enabled()) {
    return;
  }
  memset(fis, 0, sizeof(fis));
  fis[0] = AHCI_FIS_TYPE_PIO_SETUP;
  fis[1] = (to_host ? (1 << 5) : 0) |  // direction bit (device to host)
           (pio_fis_i ? (1 << 6) : 0); // interrupt bit
  fis[2] = d->status;
  fis[3] = d->error;
  fis[4] = d->sector;
  fis[5] = d->lcyl;
  fis[6] = d->hcyl;
  fis[7] = d->select;
  fis[8] = d->hob_sector;
  fis[9] = d->hob_lcyl;
  fis[10] = d->hob_hcyl;
  fis[12] = (Bit8u) d->nsector;
  fis[13] = (Bit8u) (d->nsector >> 8);
  fis[15] = d->status;                // E_Status
  fis[16] = (Bit8u) len;              // transfer count
  fis[17] = (Bit8u) (len >> 8);
  bx_phy_address addr = (((bx_phy_address) pr->fbu) << 32) | pr->fb;
  DEV_MEM_WRITE_PHYSICAL_DMA(addr + AHCI_RFIS_PSFIS, sizeof(fis), fis);

  // update shadow registers
  pr->tfd = (d->error << 8) | d->status;

  if (d->status & AHCI_TFD_STS_ERR) {
    trigger_irq(port, AHCI_PxIS_TFES);
  }
}

// NCQ (QEMU process_ncq_command / execute_ncq_command / ncq_cb). The command
// is queued (PxCI cleared, the tag stays set in PxSACT), the data is moved and
// the completion is reported with a Set Device Bits FIS. Commands complete
// inside the timer handler, so no tag is ever still in use here.
void bx_ahci_c::process_ncq_command(unsigned port, unsigned slot, const Bit8u *cmd_fis)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;
  unsigned tag = cmd_fis[12] >> 3;
  bool is_write = (cmd_fis[2] == ATA_CMD_WRITE_FPDMA_QUEUED);

  // PxCI is cleared after the D2H FIS (without the I bit) has been received,
  // but the FIS can raise an interrupt on error, so the two are done in
  // reverse order
  clear_cmd_issue(port, slot);
  write_fis_d2h(port, false);

  Bit64s sector_num = ((Bit64s) cmd_fis[10] << 40) | ((Bit64s) cmd_fis[9] << 32) |
                      ((Bit64s) cmd_fis[8] << 24) | ((Bit64s) cmd_fis[6] << 16) |
                      ((Bit64s) cmd_fis[5] << 8) | cmd_fis[4];
  // the sector count is in the feature field, 0 means 65536
  Bit32u n = (cmd_fis[11] << 8) | cmd_fis[3];
  if (n == 0) n = 0x10000;
  BX_DEBUG(("port %d slot %d: NCQ %s tag %d sector " FMT_LL "d count %d (sact=0x%08x)",
            port, slot, is_write ? "write" : "read", tag, sector_num, n, pr->sact));
  if (tag != slot) {
    BX_DEBUG(("port %d: NCQ tag %d does not match slot %d", port, tag, slot));
  }

  pr->io_buffer_offset = 0;
  int prep_size = prdt_transfer(port, NULL, n * 512, false);
  if ((prep_size < 0) || ((Bit32u) prep_size < n * 512)) {
    // like QEMU: no Set Device Bits FIS, only the overflow interrupt
    BX_ERROR(("port %d: PRDT length for NCQ command is smaller than the requested size", port));
    ncq_err(port);
    trigger_irq(port, AHCI_PxIS_OFS);
    return;
  }
  bool ok = sect_range_ok(port, sector_num, n);
  while (ok && (n > 0)) {
    Bit32u chunk = (n > AHCI_IO_BUFFER_SECTORS) ? AHCI_IO_BUFFER_SECTORS : n;
    if (is_write) {
      prdt_transfer(port, io_buffer, chunk * 512, false);
      ok = write_sectors(port, sector_num, chunk);
    } else {
      ok = read_sectors(port, sector_num, chunk);
      if (ok) {
        prdt_transfer(port, io_buffer, chunk * 512, true);
      }
    }
    // QEMU does not update PxPRDBC for NCQ commands
    pr->io_buffer_offset += chunk * 512;
    sector_num += chunk;
    n -= chunk;
  }
  if (ok) {
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
    write_fis_sdb(port, 1 << tag);
  } else {
    // a failed command does not clear its PxSACT bit
    ncq_err(port);
    write_fis_sdb(port, 0);
  }
}

void bx_ahci_c::ncq_err(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  d->error = ATA_ERR_ABRT;
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_ERR;
}

// Set Device Bits FIS: report the completed NCQ tags
void bx_ahci_c::write_fis_sdb(unsigned port, Bit32u finished)
{
  ahci_port_t *pr = &s.port[port];
  const ahci_drive_t *d = &pr->drive;
  Bit8u fis[8];

  if (!(pr->cmd & AHCI_PxCMD_FR) || !bus_master_enabled()) {
    return;
  }
  fis[0] = AHCI_FIS_TYPE_SDB;
  fis[1] = (1 << 6);                    // interrupt bit, always set for NCQ
  fis[2] = d->status & 0x77;
  fis[3] = d->error;
  fis[4] = (Bit8u) finished;            // SActive
  fis[5] = (Bit8u) (finished >> 8);
  fis[6] = (Bit8u) (finished >> 16);
  fis[7] = (Bit8u) (finished >> 24);
  bx_phy_address addr = (((bx_phy_address) pr->fbu) << 32) | pr->fb;
  DEV_MEM_WRITE_PHYSICAL_DMA(addr + AHCI_RFIS_SDBFIS, sizeof(fis), fis);

  // update the shadow registers, except BSY and DRQ
  pr->tfd = (d->error << 8) | (d->status & 0x77) | (pr->tfd & 0x88);
  pr->sact &= ~finished;

  // TFES is raised if ERR is set, regardless of the I bit
  if (d->status & AHCI_TFD_STS_ERR) {
    trigger_irq(port, AHCI_PxIS_TFES);
  } else {
    trigger_irq(port, AHCI_PxIS_SDBS);
  }
}

// Move data between buf and the guest memory described by the PRDT of the
// current command, starting io_buffer_offset bytes into the PRDT. With buf
// NULL nothing is moved, only the available size is returned.
// Returns the number of bytes (at most len) or -1 for an empty PRDT or an
// offset outside of it.
int bx_ahci_c::prdt_transfer(unsigned port, Bit8u *buf, Bit32u len, bool to_guest)
{
  const ahci_port_t *pr = &s.port[port];
  Bit8u entry[AHCI_PRDT_ENTRY_SIZE];
  Bit64u sum = 0;
  Bit32u done = 0, off_pos = 0;
  unsigned i;

  if (pr->cmd_prdtl == 0) {
    return -1;
  }
  bx_phy_address prdt = (bx_phy_address) (pr->cmd_tbl + AHCI_CMD_TBL_PRDT);

  // find the entry holding the current offset
  for (i = 0; i < pr->cmd_prdtl; i++) {
    DEV_MEM_READ_PHYSICAL_DMA(prdt + i * AHCI_PRDT_ENTRY_SIZE, sizeof(entry), entry);
    Bit32u size = (ahci_get_le32(entry + 12) & AHCI_PRDT_DBC_MASK) + 1;
    if (pr->io_buffer_offset < (sum + size)) {
      off_pos = (Bit32u) (pr->io_buffer_offset - sum);
      break;
    }
    sum += size;
  }
  if (i == pr->cmd_prdtl) {
    return -1;
  }

  for (; (i < pr->cmd_prdtl) && (done < len); i++) {
    if (done > 0) {
      DEV_MEM_READ_PHYSICAL_DMA(prdt + i * AHCI_PRDT_ENTRY_SIZE, sizeof(entry), entry);
    }
    Bit32u size = (ahci_get_le32(entry + 12) & AHCI_PRDT_DBC_MASK) + 1 - off_pos;
    if (size > (len - done)) size = len - done;
    if (buf != NULL) {
      bx_phy_address addr = ((((bx_phy_address) ahci_get_le32(entry + 4)) << 32) |
                             (ahci_get_le32(entry) & ~1)) + off_pos;
      if (to_guest) {
        DEV_MEM_WRITE_PHYSICAL_DMA(addr, size, buf + done);
      } else {
        DEV_MEM_READ_PHYSICAL_DMA(addr, size, buf + done);
      }
    }
    done += size;
    off_pos = 0;
  }
  return (int) done;
}

// update the PRD byte count in the command header
void bx_ahci_c::commit_buf(unsigned port, Bit32u tx_bytes)
{
  ahci_port_t *pr = &s.port[port];
  Bit8u prdbc[4];

  pr->io_buffer_offset += tx_bytes;
  prdbc[0] = (Bit8u) pr->io_buffer_offset;
  prdbc[1] = (Bit8u) (pr->io_buffer_offset >> 8);
  prdbc[2] = (Bit8u) (pr->io_buffer_offset >> 16);
  prdbc[3] = (Bit8u) (pr->io_buffer_offset >> 24);
  DEV_MEM_WRITE_PHYSICAL_DMA((bx_phy_address) (pr->cmd_hdr + 4), 4, prdbc);
}

// ATA device

#define AHCI_HD_OK   (1 << AHCI_DEVICE_DISK)
#define AHCI_CD_OK   (1 << AHCI_DEVICE_CDROM)
#define AHCI_ALL_OK  (AHCI_HD_OK | AHCI_CD_OK)
// set the Disk Seek Completed status bit during completion
#define AHCI_SET_DSC (1 << 8)

// device types allowed to run each command (ACS-2 Table B.2)
static unsigned ahci_ata_cmd_flags(Bit8u cmd)
{
  switch (cmd) {
    case ATA_CMD_READ:
    case ATA_CMD_DIAGNOSE:
    case ATA_CMD_FLUSH_CACHE:
    case ATA_CMD_IDENTIFY:
      return AHCI_ALL_OK;
    case ATA_CMD_SETFEATURES:
      return AHCI_ALL_OK | AHCI_SET_DSC;
    case ATA_CMD_READ_ONCE:
    case ATA_CMD_READ_EXT:
    case ATA_CMD_READDMA_EXT:
    case ATA_CMD_MULTREAD_EXT:
    case ATA_CMD_WRITE:
    case ATA_CMD_WRITE_ONCE:
    case ATA_CMD_WRITE_EXT:
    case ATA_CMD_WRITEDMA_EXT:
    case ATA_CMD_MULTWRITE_EXT:
    case ATA_CMD_WRITE_VERIFY:
    case ATA_CMD_STANDBYNOW2:
    case ATA_CMD_IDLEIMMEDIATE2:
    case ATA_CMD_STANDBY2:
    case ATA_CMD_SETIDLE2:
    case ATA_CMD_SLEEPNOW2:
    case ATA_CMD_MULTREAD:
    case ATA_CMD_MULTWRITE:
    case ATA_CMD_READDMA:
    case ATA_CMD_READDMA_ONCE:
    case ATA_CMD_WRITEDMA:
    case ATA_CMD_WRITEDMA_ONCE:
    case ATA_CMD_STANDBYNOW1:
    case ATA_CMD_IDLEIMMEDIATE:
    case ATA_CMD_STANDBY:
    case ATA_CMD_SETIDLE1:
    case ATA_CMD_SLEEPNOW1:
    case ATA_CMD_FLUSH_CACHE_EXT:
      return AHCI_HD_OK;
    case ATA_CMD_RECAL:
    case ATA_CMD_READ_NATIVE_MAX_EXT:
    case ATA_CMD_VERIFY:
    case ATA_CMD_VERIFY_ONCE:
    case ATA_CMD_VERIFY_EXT:
    case ATA_CMD_SEEK:
    case ATA_CMD_SPECIFY:
    case ATA_CMD_CHECKPOWERMODE2:
    case ATA_CMD_SETMULT:
    case ATA_CMD_CHECKPOWERMODE1:
    case ATA_CMD_READ_NATIVE_MAX:
      return AHCI_HD_OK | AHCI_SET_DSC;
    case ATA_CMD_DEVICE_RESET:
    case ATA_CMD_PACKET:
    case ATA_CMD_PIDENTIFY:
      return AHCI_CD_OK;
    default:
      // DATA SET MANAGEMENT and SMART are not implemented
      return 0;
  }
}

void bx_ahci_c::exec_cmd(unsigned port, Bit8u cmd)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;
  bool complete;

  // only DEVICE RESET is allowed while BSY and/or DRQ are set, and only to
  // ATAPI devices
  if (d->status & (AHCI_TFD_STS_BSY | AHCI_TFD_STS_DRQ)) {
    if ((cmd != ATA_CMD_DEVICE_RESET) || (pr->device_type != AHCI_DEVICE_CDROM)) {
      return;
    }
  }

  unsigned flags = ahci_ata_cmd_flags(cmd);
  if (!(flags & (1 << pr->device_type))) {
    BX_DEBUG(("port %d: ATA command 0x%02x aborted", port, cmd));
    abort_command(port);
    return;
  }

  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_BSY;
  d->error = 0;
  pr->io_buffer_offset = 0;

  switch (cmd) {
    case ATA_CMD_READ:
    case ATA_CMD_READ_ONCE:
    case ATA_CMD_READ_EXT:
      complete = cmd_read_pio(port, cmd);
      break;
    case ATA_CMD_WRITE:
    case ATA_CMD_WRITE_ONCE:
    case ATA_CMD_WRITE_EXT:
    case ATA_CMD_WRITE_VERIFY:
      complete = cmd_write_pio(port, cmd);
      break;
    case ATA_CMD_MULTREAD:
    case ATA_CMD_MULTREAD_EXT:
      complete = cmd_read_multiple(port, cmd);
      break;
    case ATA_CMD_MULTWRITE:
    case ATA_CMD_MULTWRITE_EXT:
      complete = cmd_write_multiple(port, cmd);
      break;
    case ATA_CMD_READDMA:
    case ATA_CMD_READDMA_ONCE:
    case ATA_CMD_READDMA_EXT:
      complete = cmd_read_dma(port, cmd);
      break;
    case ATA_CMD_WRITEDMA:
    case ATA_CMD_WRITEDMA_ONCE:
    case ATA_CMD_WRITEDMA_EXT:
      complete = cmd_write_dma(port, cmd);
      break;
    case ATA_CMD_READ_NATIVE_MAX:
    case ATA_CMD_READ_NATIVE_MAX_EXT:
      complete = cmd_read_native_max(port, cmd);
      break;
    case ATA_CMD_VERIFY:
    case ATA_CMD_VERIFY_ONCE:
    case ATA_CMD_VERIFY_EXT:
      complete = cmd_verify(port, cmd);
      break;
    case ATA_CMD_DIAGNOSE:
      complete = cmd_exec_dev_diagnostic(port);
      break;
    case ATA_CMD_SPECIFY:
      complete = cmd_specify(port);
      break;
    case ATA_CMD_CHECKPOWERMODE1:
    case ATA_CMD_CHECKPOWERMODE2:
      d->nsector = 0xff; // device active or idle
      complete = true;
      break;
    case ATA_CMD_SETMULT:
      complete = cmd_set_multiple_mode(port);
      break;
    case ATA_CMD_FLUSH_CACHE:
    case ATA_CMD_FLUSH_CACHE_EXT:
      complete = cmd_flush_cache(port);
      break;
    case ATA_CMD_IDENTIFY:
      complete = cmd_identify(port);
      break;
    case ATA_CMD_SETFEATURES:
      complete = cmd_set_features(port);
      break;
    case ATA_CMD_DEVICE_RESET:
      complete = cmd_device_reset(port);
      break;
    case ATA_CMD_PACKET:
      complete = cmd_packet(port);
      break;
    case ATA_CMD_PIDENTIFY:
      complete = cmd_identify_packet(port);
      break;
    default:
      // RECALIBRATE, SEEK and the power management commands
      complete = true;
      break;
  }

  if (complete) {
    d->status &= ~AHCI_TFD_STS_BSY;
    if ((flags & AHCI_SET_DSC) && !d->error) {
      d->status |= AHCI_TFD_STS_DSC;
    }
    cmd_done(port);
  }
}

void bx_ahci_c::abort_command(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_ERR;
  d->error = ATA_ERR_ABRT;
  transfer_stop(port);
}

void bx_ahci_c::transfer_stop(unsigned port)
{
  s.port[port].drive.status &= ~AHCI_TFD_STS_DRQ;
  cmd_done(port);
}

// PIO data phase: send the PIO Setup FIS and move size bytes between
// io_buffer and the PRDT
void bx_ahci_c::pio_transfer(unsigned port, Bit32u size)
{
  ahci_port_t *pr = &s.port[port];
  bool is_write = (pr->cmd_opts & AHCI_CMD_WRITE) != 0;
  bool is_atapi = (pr->cmd_opts & AHCI_CMD_ATAPI) != 0;

  if (!(pr->drive.status & AHCI_TFD_STS_ERR)) {
    pr->drive.status |= AHCI_TFD_STS_DRQ;
  }

  // The PIO Setup FIS is received prior to transfer, but the interrupt is
  // only triggered after data is received. The device sets the I bit for
  // device to host transfers and for host to device DRQs after the first.
  bool pio_fis_i = pr->done_first_drq || (!is_atapi && !is_write);
  // the ATAPI command packet is always sent to the device
  bool to_host = !is_write && (!is_atapi || pr->done_first_drq);
  write_fis_pio(port, (Bit16u) size, to_host, pio_fis_i);

  if (!is_atapi || pr->done_first_drq) {
    if (size > 0) {
      prdt_transfer(port, io_buffer, size, !is_write);
    }
    commit_buf(port, size);
  }

  pr->done_first_drq = true;
  if (pio_fis_i) {
    trigger_irq(port, AHCI_PxIS_PSS);
  }
}

Bit64s bx_ahci_c::get_sector(unsigned port)
{
  const ahci_drive_t *d = &s.port[port].drive;
  Bit64s sector_num;

  if (d->select & ATA_DEV_LBA) {
    if (d->lba48) {
      sector_num = ((Bit64s) d->hob_hcyl << 40) | ((Bit64s) d->hob_lcyl << 32) |
                   ((Bit64s) d->hob_sector << 24) | ((Bit64s) d->hcyl << 16) |
                   ((Bit64s) d->lcyl << 8) | d->sector;
    } else {
      // LBA28
      sector_num = ((d->select & ATA_DEV_HS) << 24) | (d->hcyl << 16) |
                   (d->lcyl << 8) | d->sector;
    }
  } else {
    // CHS
    sector_num = ((d->hcyl << 8) | d->lcyl) * d->heads * d->sectors +
                 (d->select & ATA_DEV_HS) * d->sectors + (d->sector - 1);
  }
  return sector_num;
}

void bx_ahci_c::set_sector(unsigned port, Bit64s sector_num)
{
  ahci_drive_t *d = &s.port[port].drive;

  if (d->select & ATA_DEV_LBA) {
    if (d->lba48) {
      d->sector = (Bit8u) sector_num;
      d->lcyl = (Bit8u) (sector_num >> 8);
      d->hcyl = (Bit8u) (sector_num >> 16);
      d->hob_sector = (Bit8u) (sector_num >> 24);
      d->hob_lcyl = (Bit8u) (sector_num >> 32);
      d->hob_hcyl = (Bit8u) (sector_num >> 40);
    } else {
      // LBA28
      d->select = (d->select & ~ATA_DEV_HS) | ((sector_num >> 24) & ATA_DEV_HS);
      d->hcyl = (Bit8u) (sector_num >> 16);
      d->lcyl = (Bit8u) (sector_num >> 8);
      d->sector = (Bit8u) sector_num;
    }
  } else {
    // CHS
    Bit32u cyl = (Bit32u) (sector_num / (d->heads * d->sectors));
    Bit32u r = (Bit32u) (sector_num % (d->heads * d->sectors));
    d->hcyl = (Bit8u) (cyl >> 8);
    d->lcyl = (Bit8u) cyl;
    d->select = (d->select & ~ATA_DEV_HS) | ((r / d->sectors) & ATA_DEV_HS);
    d->sector = (Bit8u) ((r % d->sectors) + 1);
  }
}

// a count of 0 means 256 (LBA28) or 65536 (LBA48) sectors
void bx_ahci_c::cmd_lba48_transform(unsigned port, bool lba48)
{
  ahci_drive_t *d = &s.port[port].drive;

  d->lba48 = lba48;
  if (d->nsector == 0) {
    d->nsector = lba48 ? 65536 : 256;
  }
}

bool bx_ahci_c::sect_range_ok(unsigned port, Bit64u sector, Bit64u nb_sectors)
{
  Bit64u total_sectors = s.port[port].hdimage->hd_size / 512;

  return (sector <= total_sectors) && (nb_sectors <= (total_sectors - sector));
}

bool bx_ahci_c::read_sectors(unsigned port, Bit64s sector_num, unsigned n)
{
  ahci_port_t *pr = &s.port[port];

  bx_gui->statusbar_setitem(pr->statusbar_id, 1);
  for (unsigned i = 0; i < n; i++) {
    if (pr->hdimage->lseek((sector_num + i) * 512, SEEK_SET) < 0) {
      BX_ERROR(("port %d: could not lseek() hard drive image file", port));
      return false;
    }
    if (pr->hdimage->read(io_buffer + i * 512, 512) < 512) {
      BX_ERROR(("port %d: could not read() hard drive image file at sector " FMT_LL "d", port, sector_num + i));
      return false;
    }
  }
  return true;
}

bool bx_ahci_c::write_sectors(unsigned port, Bit64s sector_num, unsigned n)
{
  ahci_port_t *pr = &s.port[port];

  bx_gui->statusbar_setitem(pr->statusbar_id, 1, 1 /* write */);
  for (unsigned i = 0; i < n; i++) {
    if (pr->hdimage->lseek((sector_num + i) * 512, SEEK_SET) < 0) {
      BX_ERROR(("port %d: could not lseek() hard drive image file", port));
      return false;
    }
    if (pr->hdimage->write(io_buffer + i * 512, 512) < 512) {
      BX_ERROR(("port %d: could not write() hard drive image file at sector " FMT_LL "d", port, sector_num + i));
      return false;
    }
  }
  return true;
}

static void ahci_put_le16(Bit8u *buf, unsigned word, Bit16u v)
{
  buf[word * 2] = (Bit8u) v;
  buf[word * 2 + 1] = (Bit8u) (v >> 8);
}

// ATA string: two characters per word, first character in the high byte
static void ahci_padstr(Bit8u *buf, unsigned word, const char *src, unsigned len)
{
  for (unsigned i = 0; i < len; i++) {
    char v = *src ? *src++ : ' ';
    buf[word * 2 + (i ^ 1)] = (Bit8u) v;
  }
}

// IDENTIFY DEVICE data (SMART, TRIM and the world wide name of the QEMU
// version are not reported)
void bx_ahci_c::identify(unsigned port)
{
  const ahci_port_t *pr = &s.port[port];
  const ahci_drive_t *d = &pr->drive;
  Bit8u *p = io_buffer;
  char serial[21];
  char name[8];

  Bit64u nb_sectors = pr->hdimage->hd_size / 512;
  Bit32u cylinders = pr->hdimage->cylinders;
  if (cylinders > 16383) cylinders = 16383;
  sprintf(name, "port%d", port);
  bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));

  memset(p, 0, 512);
  ahci_put_le16(p, 0, 0x0040);
  // words 1, 3 and 6 describe the default translation
  ahci_put_le16(p, 1, (Bit16u) cylinders);
  ahci_put_le16(p, 3, pr->hdimage->heads);
  ahci_put_le16(p, 4, 512 * pr->hdimage->spt);
  ahci_put_le16(p, 5, 512);
  ahci_put_le16(p, 6, pr->hdimage->spt);
  sprintf(serial, "BXSATA%05d", port);
  ahci_padstr(p, 10, serial, 20);          // serial number
  ahci_put_le16(p, 20, 3);
  ahci_put_le16(p, 21, 512);               // cache size in sectors
  ahci_put_le16(p, 22, 4);                 // ecc bytes
  ahci_padstr(p, 23, "ALPHA1", 8);         // firmware version
  ahci_padstr(p, 27, SIM->get_param_string("model", base)->getptr(), 40);
  ahci_put_le16(p, 47, 0x8000 | AHCI_MAX_MULT_SECTORS);
  ahci_put_le16(p, 48, 1);                 // dword I/O
  ahci_put_le16(p, 49, (1 << 11) | (1 << 9) | (1 << 8)); // DMA and LBA supported
  ahci_put_le16(p, 51, 0x200);             // PIO transfer cycle
  ahci_put_le16(p, 52, 0x200);             // DMA transfer cycle
  ahci_put_le16(p, 53, 1 | (1 << 1) | (1 << 2)); // words 54-58,64-70,88 are valid
  ahci_put_le16(p, 54, (Bit16u) cylinders);
  ahci_put_le16(p, 55, d->heads);
  ahci_put_le16(p, 56, d->sectors);
  Bit32u oldsize = cylinders * d->heads * d->sectors;
  ahci_put_le16(p, 57, (Bit16u) oldsize);
  ahci_put_le16(p, 58, (Bit16u) (oldsize >> 16));
  if (d->mult_sectors) {
    ahci_put_le16(p, 59, 0x100 | d->mult_sectors);
  }
  Bit64u nb_sectors_lba28 = nb_sectors;
  if (nb_sectors_lba28 >= (1 << 28)) {
    nb_sectors_lba28 = (1 << 28) - 1;
  }
  ahci_put_le16(p, 60, (Bit16u) nb_sectors_lba28);
  ahci_put_le16(p, 61, (Bit16u) (nb_sectors_lba28 >> 16));
  // single word DMA, multiword DMA and UDMA modes supported and selected
  Bit16u swdma = 0x07, mwdma = 0x07, udma = 0x3f;
  Bit8u mode = d->xfer_mode & 0x07;
  switch (d->xfer_mode >> 3) {
    case 0x02:
      swdma |= 1 << (mode + 8);
      break;
    case 0x04:
      mwdma |= 1 << (mode + 8);
      break;
    case 0x08:
      udma |= 1 << (mode + 8);
      break;
  }
  ahci_put_le16(p, 62, swdma);
  ahci_put_le16(p, 63, mwdma);
  ahci_put_le16(p, 64, 0x03);              // PIO3-4 supported
  ahci_put_le16(p, 65, 120);
  ahci_put_le16(p, 66, 120);
  ahci_put_le16(p, 67, 120);
  ahci_put_le16(p, 68, 120);
  ahci_put_le16(p, 75, AHCI_NUM_CMD_SLOTS - 1); // NCQ queue depth
  ahci_put_le16(p, 76, (1 << 8));          // NCQ supported
  ahci_put_le16(p, 80, 0xf0);              // ATA3 -> ATA6 supported
  ahci_put_le16(p, 81, 0x16);              // conforms to ATA5
  // 14=NOP supported, 5=WCACHE supported
  ahci_put_le16(p, 82, (1 << 14) | (1 << 5));
  // 13=FLUSH CACHE EXT, 12=FLUSH CACHE, 10=LBA48
  ahci_put_le16(p, 83, (1 << 14) | (1 << 13) | (1 << 12) | (1 << 10));
  ahci_put_le16(p, 84, (1 << 14));
  // 14=NOP supported, 5=WCACHE enabled
  ahci_put_le16(p, 85, (1 << 14) | (d->write_cache ? (1 << 5) : 0));
  ahci_put_le16(p, 86, (1 << 13) | (1 << 12) | (1 << 10));
  ahci_put_le16(p, 87, (1 << 14));
  ahci_put_le16(p, 88, udma);
  ahci_put_le16(p, 93, 1 | (1 << 14) | 0x2000);
  ahci_put_le16(p, 100, (Bit16u) nb_sectors);
  ahci_put_le16(p, 101, (Bit16u) (nb_sectors >> 16));
  ahci_put_le16(p, 102, (Bit16u) (nb_sectors >> 32));
  ahci_put_le16(p, 103, (Bit16u) (nb_sectors >> 48));
}

// PIO data-in, req_nb_sectors per DRQ block
void bx_ahci_c::sector_read(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  for (;;) {
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
    d->error = 0; // not needed by the IDE spec, but needed by Windows
    Bit64s sector_num = get_sector(port);
    Bit32u n = d->nsector;
    if (n == 0) {
      transfer_stop(port);
      return;
    }
    d->status |= AHCI_TFD_STS_BSY;
    if (n > d->req_nb_sectors) n = d->req_nb_sectors;
    if (!sect_range_ok(port, sector_num, n) || !read_sectors(port, sector_num, n)) {
      abort_command(port);
      return;
    }
    d->status &= ~AHCI_TFD_STS_BSY;
    set_sector(port, sector_num + n);
    d->nsector -= n;
    pio_transfer(port, n * 512);
  }
}

// PIO data-out: the first DRQ block has been received into io_buffer
void bx_ahci_c::sector_write(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  for (;;) {
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC | AHCI_TFD_STS_BSY;
    Bit64s sector_num = get_sector(port);
    Bit32u n = d->nsector;
    if (n > d->req_nb_sectors) n = d->req_nb_sectors;
    if (!sect_range_ok(port, sector_num, n) || !write_sectors(port, sector_num, n)) {
      abort_command(port);
      return;
    }
    d->status &= ~AHCI_TFD_STS_BSY;
    d->nsector -= n;
    set_sector(port, sector_num + n);
    if (d->nsector == 0) {
      // no more sectors to write
      transfer_stop(port);
      return;
    }
    n = d->nsector;
    if (n > d->req_nb_sectors) n = d->req_nb_sectors;
    pio_transfer(port, n * 512);
  }
}

void bx_ahci_c::sector_dma(unsigned port, bool is_write)
{
  ahci_drive_t *d = &s.port[port].drive;
  Bit32u n = d->nsector;

  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC | AHCI_TFD_STS_DRQ;
  s.port[port].io_buffer_offset = 0;

  int prep_size = prdt_transfer(port, NULL, n * 512, false);
  if (prep_size < 0) {
    dma_error(port);
    return;
  }
  if ((Bit32u) prep_size < n * 512) {
    // the PRDs are too short for this request: QEMU ends the command
    // without error and without moving data
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
    cmd_done(port);
    return;
  }
  Bit64s sector_num = get_sector(port);
  if (!sect_range_ok(port, sector_num, n)) {
    dma_error(port);
    return;
  }
  while (n > 0) {
    Bit32u chunk = (n > AHCI_IO_BUFFER_SECTORS) ? AHCI_IO_BUFFER_SECTORS : n;
    if (is_write) {
      prdt_transfer(port, io_buffer, chunk * 512, false);
      if (!write_sectors(port, sector_num, chunk)) {
        dma_error(port);
        return;
      }
    } else {
      if (!read_sectors(port, sector_num, chunk)) {
        dma_error(port);
        return;
      }
      prdt_transfer(port, io_buffer, chunk * 512, true);
    }
    commit_buf(port, chunk * 512);
    sector_num += chunk;
    set_sector(port, sector_num);
    d->nsector -= chunk;
    n -= chunk;
  }
  // end of transfer
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  cmd_done(port);
}

void bx_ahci_c::dma_error(unsigned port)
{
  abort_command(port);
}

bool bx_ahci_c::cmd_identify(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  if (s.port[port].device_type == AHCI_DEVICE_DISK) {
    identify(port);
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
    pio_transfer(port, 512);
    transfer_stop(port);
    return false;
  }
  set_signature(port);
  abort_command(port);
  return false;
}

bool bx_ahci_c::cmd_verify(unsigned port, Bit8u cmd)
{
  cmd_lba48_transform(port, cmd == ATA_CMD_VERIFY_EXT);
  return true;
}

bool bx_ahci_c::cmd_set_multiple_mode(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;
  Bit32u count = d->nsector & 0xff;

  if ((count != 0) && ((count > AHCI_MAX_MULT_SECTORS) || ((count & (count - 1)) != 0))) {
    abort_command(port);
  } else {
    d->mult_sectors = (Bit8u) count;
  }
  return true;
}

bool bx_ahci_c::cmd_read_multiple(unsigned port, Bit8u cmd)
{
  ahci_drive_t *d = &s.port[port].drive;

  if (!d->mult_sectors) {
    abort_command(port);
    return true;
  }
  cmd_lba48_transform(port, cmd == ATA_CMD_MULTREAD_EXT);
  d->req_nb_sectors = d->mult_sectors;
  sector_read(port);
  return false;
}

bool bx_ahci_c::cmd_write_multiple(unsigned port, Bit8u cmd)
{
  ahci_drive_t *d = &s.port[port].drive;

  if (!d->mult_sectors) {
    abort_command(port);
    return true;
  }
  cmd_lba48_transform(port, cmd == ATA_CMD_MULTWRITE_EXT);
  d->req_nb_sectors = d->mult_sectors;
  Bit32u n = d->nsector;
  if (n > d->req_nb_sectors) n = d->req_nb_sectors;
  d->status = AHCI_TFD_STS_DSC | AHCI_TFD_STS_DRDY;
  pio_transfer(port, n * 512);
  sector_write(port);
  return false;
}

bool bx_ahci_c::cmd_read_pio(unsigned port, Bit8u cmd)
{
  ahci_drive_t *d = &s.port[port].drive;

  if (s.port[port].device_type == AHCI_DEVICE_CDROM) {
    set_signature(port); // odd, but ATA4 8.27.5.2 requires it
    abort_command(port);
    return true;
  }
  cmd_lba48_transform(port, cmd == ATA_CMD_READ_EXT);
  d->req_nb_sectors = 1;
  sector_read(port);
  return false;
}

bool bx_ahci_c::cmd_write_pio(unsigned port, Bit8u cmd)
{
  ahci_drive_t *d = &s.port[port].drive;

  cmd_lba48_transform(port, cmd == ATA_CMD_WRITE_EXT);
  d->req_nb_sectors = 1;
  d->status = AHCI_TFD_STS_DSC | AHCI_TFD_STS_DRDY;
  pio_transfer(port, 512);
  sector_write(port);
  return false;
}

bool bx_ahci_c::cmd_read_dma(unsigned port, Bit8u cmd)
{
  cmd_lba48_transform(port, cmd == ATA_CMD_READDMA_EXT);
  sector_dma(port, false);
  return false;
}

bool bx_ahci_c::cmd_write_dma(unsigned port, Bit8u cmd)
{
  cmd_lba48_transform(port, cmd == ATA_CMD_WRITEDMA_EXT);
  sector_dma(port, true);
  return false;
}

// image writes are not cached, nothing to flush
bool bx_ahci_c::cmd_flush_cache(unsigned port)
{
  s.port[port].drive.status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  cmd_done(port);
  return false;
}

bool bx_ahci_c::cmd_read_native_max(unsigned port, Bit8u cmd)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;
  Bit64u nb_sectors = pr->hdimage->hd_size / 512;

  if (nb_sectors == 0) {
    abort_command(port);
  } else {
    // report the native maximum with the default translation
    Bit16u aheads = d->heads, asectors = d->sectors;
    d->heads = pr->hdimage->heads;
    d->sectors = pr->hdimage->spt;
    cmd_lba48_transform(port, cmd == ATA_CMD_READ_NATIVE_MAX_EXT);
    set_sector(port, nb_sectors - 1);
    d->heads = aheads;
    d->sectors = asectors;
  }
  return true;
}

// INITIALIZE DEVICE PARAMETERS
bool bx_ahci_c::cmd_specify(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  // ATA-2 D.2.8 limits IDENTIFY DEVICE word 56, and the count, to 1..255
  if ((d->nsector == 0) || (d->nsector > 255)) {
    abort_command(port);
    return true;
  }
  d->heads = (d->select & ATA_DEV_HS) + 1;
  d->sectors = (Bit16u) d->nsector;
  return true;
}

bool bx_ahci_c::cmd_set_features(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  switch (d->feature) {
    case 0x02: // write cache enable
      d->write_cache = true;
      return true;
    case 0x82: // write cache disable
      d->write_cache = false;
      return cmd_flush_cache(port);
    case 0xcc: // reverting to power-on defaults enable
      d->reset_reverts = true;
      return true;
    case 0x66: // reverting to power-on defaults disable
      d->reset_reverts = false;
      return true;
    case 0xaa: // read look-ahead enable
    case 0x55: // read look-ahead disable
    case 0x05: // set advanced power management mode
    case 0x85: // disable advanced power management mode
    case 0x69: // NOP
    case 0x67: // NOP
    case 0x96: // NOP
    case 0x9a: // NOP
    case 0x42: // enable Automatic Acoustic Mode
    case 0xc2: // disable Automatic Acoustic Mode
      return true;
    case 0x03: // set transfer mode
      switch ((d->nsector & 0xff) >> 3) {
        case 0x00: // PIO default
        case 0x01: // PIO mode
        case 0x02: // single word DMA mode
        case 0x04: // multiword DMA mode
        case 0x08: // UDMA mode
          d->xfer_mode = (Bit8u) d->nsector;
          return true;
      }
      break;
  }
  abort_command(port);
  return true;
}

// EXECUTE DEVICE DIAGNOSTIC
bool bx_ahci_c::cmd_exec_dev_diagnostic(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  // clear the device register, set_signature() does not clear LBA bit
  d->select = ATA_DEV_ALWAYS_ON;
  set_signature(port);
  if (s.port[port].device_type == AHCI_DEVICE_CDROM) {
    // packet devices return a clear status register without DRDY
    d->status = 0;
  } else {
    d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  }
  // diagnostic code: device 0 passed (not an error, ERR stays clear)
  d->error = 0x01;
  // QEMU leaves the AHCI command uncompleted here (no IDE interrupt path)
  cmd_done(port);
  return false;
}

// ATAPI device (QEMU hw/ide/atapi.c transport, the commands are executed
// by the SCSI device)

#define ATAPI_ALLOW_UA  0x01  // allowed while UNIT ATTENTION is pending
#define ATAPI_NONDATA   0x02  // never transfers data
#define ATAPI_CONDDATA  0x04  // transfers data depending on the CDB

#define ATAPI_ASC_MEDIUM_MAY_HAVE_CHANGED 0x28
#define ATAPI_ASC_MEDIUM_NOT_PRESENT      0x3a

static unsigned ahci_atapi_cmd_flags(Bit8u cmd)
{
  switch (cmd) {
    case 0x03: // REQUEST SENSE
    case 0x12: // INQUIRY
    case 0x46: // GET CONFIGURATION
    case 0x4a: // GET EVENT STATUS NOTIFICATION
      return ATAPI_ALLOW_UA;
    case 0x00: // TEST UNIT READY
    case 0x1b: // START STOP UNIT
    case 0x1e: // PREVENT ALLOW MEDIUM REMOVAL
    case 0x2b: // SEEK
    case 0x35: // SYNCHRONIZE CACHE
    case 0xbb: // SET CD SPEED
      return ATAPI_NONDATA;
    case 0xbe: // READ CD
      return ATAPI_CONDDATA;
    default:
      return 0;
  }
}

// CDB length of the SCSI command group, the ATAPI packet is always 12 bytes
static Bit8u ahci_scsi_cdb_len(Bit8u cmd)
{
  switch (cmd >> 5) {
    case 0:
      return 6;
    case 1:
    case 2:
      return 10;
    case 4:
      return 16;
    default:
      return 12;
  }
}

// The SCSI device may pass its request instead of dev after a read error,
// so dev is not used. Commands run synchronously from the timer handler.
void bx_ahci_c::scsi_completion(void *dev, int reason, Bit32u tag, Bit32u arg)
{
  if (reason == SCSI_REASON_DONE) {
    theAHCI->scsi_done = true;
    theAHCI->scsi_status = arg;
  } else {
    theAHCI->scsi_data_len = arg;
  }
}

// IDENTIFY PACKET DEVICE data
void bx_ahci_c::atapi_identify(unsigned port)
{
  Bit8u *p = io_buffer;
  char serial[21];
  char name[8];

  sprintf(name, "port%d", port);
  bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));

  memset(p, 0, 512);
  // removable CD-ROM, 50us response, 12 byte packets
  ahci_put_le16(p, 0, (2 << 14) | (5 << 8) | (1 << 7) | (2 << 5));
  sprintf(serial, "BXSATA%05d", port);
  ahci_padstr(p, 10, serial, 20);          // serial number
  ahci_put_le16(p, 20, 3);                 // buffer type
  ahci_put_le16(p, 21, 512);               // cache size in sectors
  ahci_put_le16(p, 22, 4);                 // ecc bytes
  ahci_padstr(p, 23, "ALPHA1", 8);         // firmware version
  ahci_padstr(p, 27, SIM->get_param_string("model", base)->getptr(), 40);
  ahci_put_le16(p, 48, 1);                 // dword I/O
  ahci_put_le16(p, 49, (1 << 9) | (1 << 8)); // DMA and LBA supported
  ahci_put_le16(p, 53, 7);                 // words 54-58,64-70,88 are valid
  ahci_put_le16(p, 62, 7);                 // single word DMA 0-2 supported
  ahci_put_le16(p, 63, 7);                 // multiword DMA 0-2 supported
  ahci_put_le16(p, 64, 3);                 // PIO3-4 supported
  ahci_put_le16(p, 65, 0xb4);              // minimum multiword DMA cycle time
  ahci_put_le16(p, 66, 0xb4);              // recommended multiword DMA cycle time
  ahci_put_le16(p, 67, 0x12c);             // minimum PIO cycle time
  ahci_put_le16(p, 68, 0xb4);              // minimum PIO cycle time with IORDY
  ahci_put_le16(p, 71, 30);
  ahci_put_le16(p, 72, 30);
  ahci_put_le16(p, 80, 0x1e);              // ATA/ATAPI-1 -> ATA/ATAPI-4
  ahci_put_le16(p, 88, 0x3f | (1 << 13));  // UDMA0-5 supported, UDMA5 selected
}

bool bx_ahci_c::cmd_identify_packet(unsigned port)
{
  atapi_identify(port);
  s.port[port].drive.status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  pio_transfer(port, 512);
  transfer_stop(port);
  return false;
}

// DEVICE RESET: the device reports its signature with a clear status
bool bx_ahci_c::cmd_device_reset(unsigned port)
{
  ide_reset(port);
  s.port[port].drive.status = 0;
  cmd_done(port);
  return false;
}

bool bx_ahci_c::cmd_packet(unsigned port)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;

  // overlapping commands not supported
  if (d->feature & 0x02) {
    abort_command(port);
    return false;
  }
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  pr->atapi_dma = (d->feature & 0x01) != 0;
  d->nsector = 1;
  // command packet DRQ, the packet comes from the ACMD area
  pio_transfer(port, ATAPI_PACKET_SIZE);
  atapi_cmd(port);
  return false;
}

void bx_ahci_c::atapi_cmd(unsigned port)
{
  ahci_port_t *pr = &s.port[port];
  Bit8u cmd = pr->atapi_packet[0];
  unsigned flags = ahci_atapi_cmd_flags(cmd);

  BX_DEBUG(("port %d: ATAPI command 0x%02x", port, cmd));
  // while UNIT ATTENTION is pending only the commands flagged ALLOW_UA run
  if ((pr->scsi_dev->get_sense_key() == SENSE_UNIT_ATTENTION) && !(flags & ATAPI_ALLOW_UA)) {
    atapi_check_status(port);
    return;
  }
  // a changed CD is reported as ejected and then as loaded, so that guests
  // not using GET EVENT STATUS NOTIFICATION detect the tray open/close
  if (!(flags & ATAPI_ALLOW_UA) && pr->scsi_dev->get_inserted() && pr->cdrom_changed) {
    if (pr->cdrom_changed == 1) {
      pr->scsi_dev->set_sense(SENSE_NOT_READY, ATAPI_ASC_MEDIUM_NOT_PRESENT, 0);
      atapi_cmd_error(port, SENSE_NOT_READY);
      pr->cdrom_changed = 2;
    } else {
      pr->scsi_dev->set_sense(SENSE_UNIT_ATTENTION, ATAPI_ASC_MEDIUM_MAY_HAVE_CHANGED, 0);
      atapi_cmd_error(port, SENSE_UNIT_ATTENTION);
      pr->cdrom_changed = 0;
    }
    return;
  }
  // a PIO data command needs a byte count limit, the command is aborted
  // at the ATA level without one
  if (!(flags & (ATAPI_NONDATA | ATAPI_CONDDATA)) && !pr->atapi_dma &&
      (atapi_byte_count_limit(port) == 0)) {
    abort_command(port);
    return;
  }

  scsi_done = false;
  scsi_status = STATUS_GOOD;
  Bit32s len = pr->scsi_dev->scsi_send_command(0, pr->atapi_packet, ahci_scsi_cdb_len(cmd), 0, false);
  if (len > 0) {
    if (pr->atapi_dma) {
      atapi_reply_dma(port);
    } else {
      atapi_reply_pio(port, (Bit32u) len);
    }
  } else if (len < 0) {
    // the SCSI CD-ROM fails data-out commands
    pr->scsi_dev->scsi_write_data(0);
  }
  atapi_scsi_done(port);

  // keep the status parameter in sync after an eject by the guest
  char name[8];
  sprintf(name, "port%d", port);
  bx_list_c *base = (bx_list_c*) SIM->get_param(name, SIM->get_param(BXPN_AHCI));
  if (!pr->scsi_dev->get_inserted() && (SIM->get_param_enum("status", base)->get() == BX_INSERTED)) {
    SIM->get_param_enum("status", base)->set(BX_EJECTED);
    pr->status_changed = false;
  }
}

// complete the ATAPI command with the result of the SCSI command
void bx_ahci_c::atapi_scsi_done(unsigned port)
{
  ahci_port_t *pr = &s.port[port];

  if (!scsi_done) {
    BX_ERROR(("port %d: SCSI command 0x%02x did not complete", port, pr->atapi_packet[0]));
    pr->scsi_dev->scsi_cancel_io(0);
    pr->scsi_dev->set_sense(SENSE_HARDWARE_ERROR, 0, 0);
    atapi_cmd_error(port, SENSE_HARDWARE_ERROR);
  } else if (scsi_status == STATUS_GOOD) {
    atapi_cmd_ok(port);
  } else {
    atapi_cmd_error(port, pr->scsi_dev->get_sense_key());
  }
}

void bx_ahci_c::atapi_cmd_ok(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  d->error = 0;
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  d->nsector = (d->nsector & ~7) | ATAPI_INT_REASON_IO | ATAPI_INT_REASON_CD;
  transfer_stop(port);
}

// the sense data of the SCSI device has already been set
void bx_ahci_c::atapi_cmd_error(unsigned port, Bit8u sense_key)
{
  ahci_drive_t *d = &s.port[port].drive;

  BX_DEBUG(("port %d: ATAPI command 0x%02x failed, sense key %d", port,
            s.port[port].atapi_packet[0], sense_key));
  d->error = sense_key << 4;
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_ERR;
  d->nsector = (d->nsector & ~7) | ATAPI_INT_REASON_IO | ATAPI_INT_REASON_CD;
  transfer_stop(port);
}

// UNIT ATTENTION pending: report it with the media change error bit
void bx_ahci_c::atapi_check_status(unsigned port)
{
  ahci_drive_t *d = &s.port[port].drive;

  d->error = ATA_ERR_MC | (SENSE_UNIT_ATTENTION << 4);
  d->status = AHCI_TFD_STS_ERR;
  d->nsector = 0;
  transfer_stop(port);
}

Bit32u bx_ahci_c::atapi_byte_count_limit(unsigned port)
{
  const ahci_drive_t *d = &s.port[port].drive;
  Bit32u bcl = d->lcyl | (d->hcyl << 8);

  return (bcl == 0xffff) ? 0xfffe : bcl;
}

// PIO data-in: size bytes from the SCSI device in DRQ blocks of at most the
// byte count limit
void bx_ahci_c::atapi_reply_pio(unsigned port, Bit32u size)
{
  ahci_port_t *pr = &s.port[port];
  ahci_drive_t *d = &pr->drive;
  Bit8u *buf = NULL;
  Bit32u avail = 0;

  // the byte count limit must be even if it splits the transfer
  Bit32u bcl = atapi_byte_count_limit(port) & ~1;
  if (bcl == 0) bcl = 2;
  d->status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC;
  while (size > 0) {
    Bit32u block = (size > bcl) ? bcl : size;
    // gather the DRQ block from the SCSI data buffers
    Bit32u fill = 0;
    while (fill < block) {
      if (avail == 0) {
        scsi_data_len = 0;
        pr->scsi_dev->scsi_read_data(0);
        if (scsi_done || (scsi_data_len == 0)) {
          return;
        }
        buf = pr->scsi_dev->scsi_get_buf(0);
        avail = scsi_data_len;
      }
      Bit32u n = block - fill;
      if (n > avail) n = avail;
      memcpy(io_buffer + fill, buf, n);
      buf += n;
      avail -= n;
      fill += n;
    }
    d->nsector = (d->nsector & ~7) | ATAPI_INT_REASON_IO;
    d->lcyl = (Bit8u) block;
    d->hcyl = (Bit8u) (block >> 8);
    pio_transfer(port, block);
    size -= block;
  }
  // all data moved, the SCSI command completes with the next read
  if (!scsi_done) {
    pr->scsi_dev->scsi_read_data(0);
  }
}

// DMA data-in: all data of the SCSI device through the PRDT
void bx_ahci_c::atapi_reply_dma(unsigned port)
{
  ahci_port_t *pr = &s.port[port];

  pr->drive.status = AHCI_TFD_STS_DRDY | AHCI_TFD_STS_DSC | AHCI_TFD_STS_DRQ;
  pr->io_buffer_offset = 0;
  for (;;) {
    scsi_data_len = 0;
    pr->scsi_dev->scsi_read_data(0);
    if (scsi_done || (scsi_data_len == 0)) {
      return;
    }
    // data beyond the end of the PRDT is dropped
    int n = prdt_transfer(port, pr->scsi_dev->scsi_get_buf(0), scsi_data_len, true);
    if (n > 0) {
      commit_buf(port, (Bit32u) n);
    }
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
        // i/o space, memory space and bus master enable
        pci_conf[0x04] = value8 & 0x07;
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
      case 0x90:
        // Address Map Register (R/W)
        // Bits 7:6 must be written as 01b since we don't support changing the mode
        if ((value8 & 0xc0) != 0x40) {
          BX_ERROR(("SATA Mode Select other than AHCI mode not implemented."));
        }
        // Bit 5 must be written as 1b since we don't support changing the count of ports per controller
        if ((value8 & 0x20) != 0x20) {
          BX_ERROR(("SATA Port-to-Controller Config other than 1 not implemented."));
        }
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
      init_d2h(p);
    }
  }
}

#endif // BX_SUPPORT_PCI && BX_SUPPORT_AHCI
