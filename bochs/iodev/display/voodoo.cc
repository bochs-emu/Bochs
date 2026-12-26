/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//  Copyright (C) 2012-2026  The Bochs Project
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

/*
 *  Portion of this software comes with the following license
 */

/***************************************************************************

    Copyright Aaron Giles
    All rights reserved.

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions are
    met:

        * Redistributions of source code must retain the above copyright
          notice, this list of conditions and the following disclaimer.
        * Redistributions in binary form must reproduce the above copyright
          notice, this list of conditions and the following disclaimer in
          the documentation and/or other materials provided with the
          distribution.
        * Neither the name 'MAME' nor the names of its contributors may be
          used to endorse or promote products derived from this software
          without specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY AARON GILES ''AS IS'' AND ANY EXPRESS OR
    IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
    WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
    DISCLAIMED. IN NO EVENT SHALL AARON GILES BE LIABLE FOR ANY DIRECT,
    INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
    (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
    SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
    HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
    STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
    IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
    POSSIBILITY OF SUCH DAMAGE.

***************************************************************************/

// 3dfx Voodoo Graphics (SST-1/2) emulation (based on a patch for DOSBox)

// Define BX_PLUGGABLE in files that can be compiled into plugins.  For
// platforms that require a special tag on exported symbols, BX_PLUGGABLE
// is used to know when we are exporting symbols and when we are importing.
#define BX_PLUGGABLE

#include "iodev.h"
#if BX_SUPPORT_PCI && BX_SUPPORT_VOODOO

#include "pci.h"
#include "vgacore.h"
#include "ddc.h"
#include "voodoo.h"
#include "virt_timer.h"
#include "bxthread.h"
#define BX_USE_BINARY_FWD_ROP
#define BX_USE_BINARY_BKWD_ROP
#include "bitblt.h"

#include "bx_debug/debug.h"

#define LOG_THIS theVoodooDevice->

bx_voodoo_base_c* theVoodooDevice = NULL;
bx_voodoo_vga_c* theVoodooVga = NULL;

#include "voodoo_types.h"
#include "voodoo_data.h"
#include "voodoo_main.h"
voodoo_state *v;
#include "voodoo_func.h"

// builtin configuration handling functions

static const char *voodoo_model_list[] = {
  "voodoo1",
  "voodoo2",
  "banshee",
  "voodoo3",
  NULL
};

void voodoo_init_options(Bit16u type)
{
  if (type == PLUGTYPE_OPTIONAL) {
    bx_param_c *display = SIM->get_param("display");
    bx_list_c *menu = new bx_list_c(display, "voodoo", "Voodoo Graphics");
    menu->set_options(menu->SHOW_PARENT);
    bx_param_bool_c *enabled = new bx_param_bool_c(menu,
      "enabled",
      "Enable Voodoo Graphics emulation",
      "Enables the 3dfx Voodoo Graphics emulation",
      1);
    new bx_param_enum_c(menu,
      "model",
      "Voodoo model",
      "Selects the Voodoo model to emulate.",
      voodoo_model_list,
      VOODOO_1, VOODOO_1);
    enabled->set_dependent_list(menu->clone());
  } else {
    bx_param_enum_c *model = SIM->get_param_enum(BXPN_VGA_EXT_MODEL);
    model->set_enabled(1);
    model->set_label("Voodoo model");
    model->set_description("Selects the Voodoo model to emulate");
    model->set_choices(voodoo_model_list, VOODOO_BANSHEE, VOODOO_1);
  }
}

void voodoo_cleanup_options(void)
{
  if (theVoodooVga == NULL) {
    bx_list_c *menu = (bx_list_c*)SIM->get_param("display");
    menu->remove("voodoo");
  } else {
    bx_param_enum_c *model = SIM->get_param_enum(BXPN_VGA_EXT_MODEL);
    model->set_choices(NULL, 0, 0);
    model->set_label("Model");
    model->set_enabled(0);
  }
}

Bit32s voodoo_options_parser(const char *context, int num_params, char *params[])
{
  if (!strcmp(params[0], "voodoo")) {
    if (theVoodooVga == NULL) {
      bx_list_c *base = (bx_list_c*) SIM->get_param(BXPN_VOODOO);
      for (int i = 1; i < num_params; i++) {
        if (SIM->parse_param_from_list(context, params[i], base) < 0) {
          if (theVoodooDevice != NULL) {
            BX_ERROR(("%s: unknown parameter '%s' for voodoo ignored.", context, params[i]));
          }
        }
      }
    } else {
      for (int i = 1; i < num_params; i++) {
        if (!strncmp(params[i], "model=", 6)) {
          SIM->get_param_enum(BXPN_VGA_EXT_MODEL)->set_by_name(&params[i][6]);
        } else {
          theVoodooVga->error("%s: unknown parameter '%s' for voodoo ignored.", context, params[i]);
        }
      }
    }
  }
  return 0;
}

Bit32s voodoo_options_save(FILE *fp)
{
  if (theVoodooVga == NULL) {
    return SIM->write_param_list(fp, (bx_list_c*) SIM->get_param(BXPN_VOODOO), NULL, 0);
  } else {
    return fprintf(fp, "voodoo: model=%s\n", SIM->get_param_enum(BXPN_VGA_EXT_MODEL)->get_selected());
  }
}

// device plugin entry point

PLUGIN_ENTRY_FOR_MODULE(voodoo)
{
  if (mode == PLUGIN_INIT) {
    if (type == PLUGTYPE_VGA) {
      theVoodooVga = new bx_voodoo_vga_c();
      bx_devices.pluginVgaDevice = theVoodooVga;
      BX_REGISTER_DEVICE_DEVMODEL(plugin, type, theVoodooVga, BX_PLUGIN_VOODOO);
    } else {
      theVoodooDevice = new bx_voodoo_1_2_c();
      BX_REGISTER_DEVICE_DEVMODEL(plugin, type, theVoodooDevice, BX_PLUGIN_VOODOO);
    }
    // add new configuration parameter for the config interface
    voodoo_init_options(type);
    // register add-on option for bochsrc and command line
    SIM->register_addon_option("voodoo", voodoo_options_parser, voodoo_options_save);
  } else if (mode == PLUGIN_FINI) {
    voodoo_cleanup_options();
    SIM->unregister_addon_option("voodoo");
    if (theVoodooVga != NULL) {
      delete theVoodooVga;
      theVoodooVga = NULL;
    }
    if (theVoodooDevice != NULL) {
      delete theVoodooDevice;
      theVoodooDevice = NULL;
    }
  } else if (mode == PLUGIN_PROBE) {
    return (int)(PLUGTYPE_VGA | PLUGTYPE_OPTIONAL);
  } else if (mode == PLUGIN_FLAGS) {
    return PLUGFLAG_PCI;
  }
  return 0; // Success
}

// FIFO thread

static bool voodoo_keep_alive = 0;

BX_THREAD_FUNC(fifo_thread, indata)
{
  Bit32u type, offset = 0, data = 0, regnum;
  fifo_state *fifo;

  UNUSED(indata);
  while (voodoo_keep_alive) {
    if (bx_wait_sem(&fifo_wakeup),1) {
      if (!voodoo_keep_alive) break;
      BX_LOCK(fifo_mutex);
      while (voodoo_keep_alive) {
        if (v->fbi.vblank_swap_pending) {
          // wait for the swap at the vertical retrace (vertical_timer)
          break;
        }
        if (!fifo_empty(&v->fbi.fifo)) {
          fifo = &v->fbi.fifo;
        } else if (!fifo_empty(&v->pci.fifo)) {
          fifo = &v->pci.fifo;
        } else {
          break;
        }
        type = fifo_remove(fifo, &offset, &data);
        fifo_thread_busy = 1;
        BX_UNLOCK(fifo_mutex);
        switch (type) {
          case FIFO_WR_REG:
            if ((offset & 0x800c0) == 0x80000 && v->alt_regmap)
              regnum = register_alias_map[offset & 0x3f];
            else
              regnum = offset & 0xff;
            register_w(offset, data, 0);
            if ((regnum == triangleCMD) || (regnum == ftriangleCMD) || (regnum == nopCMD) ||
                (regnum == fastfillCMD) || (regnum == swapbufferCMD)) {
              BX_LOCK(fifo_mutex);
              if (v->pci.op_pending > 0)
                v->pci.op_pending--;
              BX_UNLOCK(fifo_mutex);
            }
            break;
          case FIFO_WR_TEX:
            texture_w(offset, data);
            break;
          case FIFO_WR_FBI_32:
            lfb_w(offset, data, 0xffffffff);
            break;
          case FIFO_WR_FBI_16L:
            lfb_w(offset, data, 0x0000ffff);
            break;
          case FIFO_WR_FBI_16H:
            lfb_w(offset, data, 0xffff0000);
            break;
        }
        BX_LOCK(fifo_mutex);
        fifo_thread_busy = 0;
      }
      if (fifo_empty(&v->pci.fifo) && fifo_empty(&v->fbi.fifo)) {
        v->pci.op_pending = 0;
      }
      // wake up a CPU thread waiting in fifo_drain()
      bx_set_sem(&fifo_not_full);
      BX_UNLOCK(fifo_mutex);
      for (int i = 0; i < 2; i++) {
        if (v->fbi.cmdfifo[i].enabled) {
          while (v->fbi.cmdfifo[i].enabled && v->fbi.cmdfifo[i].cmd_ready &&
                 !v->fbi.vblank_swap_pending) {
            BX_LOCK(cmdfifo_mutex);
            cmdfifo_process(&v->fbi.cmdfifo[i]);
            BX_UNLOCK(cmdfifo_mutex);
          }
        }
      }
    }
  }
  BX_THREAD_EXIT;
}

// the device objects

// the base class bx_voodoo_base_c

bx_voodoo_base_c::bx_voodoo_base_c()
{
  put("VOODOO");
  s.vertical_timer_id = BX_NULL_TIMER_HANDLE;
  s.vga_tile_updated = NULL;
  v = NULL;
}

bx_voodoo_base_c::~bx_voodoo_base_c()
{
  if (voodoo_keep_alive) {
    voodoo_keep_alive = 0;
    v->vtimer_running = 0;
    bx_set_sem(&fifo_wakeup);
    bx_set_sem(&fifo_not_full);
    BX_THREAD_JOIN(fifo_thread_var);
    BX_FINI_MUTEX(fifo_mutex);
    BX_FINI_MUTEX(render_mutex);
    BX_FINI_MUTEX(blt_mutex);
    if (s.model >= VOODOO_2) {
      BX_FINI_MUTEX(cmdfifo_mutex);
    }
    bx_destroy_sem(&fifo_wakeup);
    bx_destroy_sem(&fifo_not_full);
  }
  if (s.vga_tile_updated != NULL) {
    delete [] s.vga_tile_updated;
  }
  if (v != NULL) {
    free(v->fbi.ram);
    if (s.model < VOODOO_BANSHEE) {
      free(v->tmu[0].ram);
      free(v->tmu[1].ram);
    }
    delete [] v->thread_stats;
    delete v;
  }

  BX_DEBUG(("Exit"));
}

void bx_voodoo_base_c::init(void)
{
  // Read in values from config interface
  if (theVoodooVga == NULL) {
    bx_list_c *base = (bx_list_c*) SIM->get_param(BXPN_VOODOO);
    // Check if the device is disabled or not configured
    if (!SIM->get_param_bool("enabled", base)->get()) {
      BX_INFO(("Voodoo disabled"));
      // mark unused plugin for removal
      ((bx_param_bool_c*)((bx_list_c*)SIM->get_param(BXPN_PLUGIN_CTRL))->get_by_name("voodoo"))->set(0);
      return;
    }
    s.model = (Bit8u)SIM->get_param_enum("model", base)->get();
  } else {
    s.model = (Bit8u)SIM->get_param_enum(BXPN_VGA_EXT_MODEL)->get();
  }
  s.devfunc = 0x00;
  v = new voodoo_state;
  memset(v, 0, sizeof(voodoo_state));
  init_model();
  if (s.vertical_timer_id == BX_NULL_TIMER_HANDLE) {
    s.vertical_timer_id = bx_virt_timer.register_timer(this, vertical_timer_handler,
       50000, 1, 0, 0, "vertical_timer");
  }
  s.vdraw.gui_update_pending = 0;

  BX_INIT_MUTEX(fifo_mutex);
  BX_INIT_MUTEX(render_mutex);
  BX_INIT_MUTEX(blt_mutex);
  if (s.model >= VOODOO_2) {
    v->fbi.cmdfifo[0].depth_needed = BX_MAX_BIT32U;
    v->fbi.cmdfifo[1].depth_needed = BX_MAX_BIT32U;
    BX_INIT_MUTEX(cmdfifo_mutex);
  }

  voodoo_init(s.model);
  if (s.model >= VOODOO_BANSHEE) {
    banshee_bitblt_init();
    s.max_xres = 1920;
    s.max_yres = 1440;
  } else {
    s.max_xres = 800;
    s.max_yres = 680;
  }
  s.num_x_tiles = (s.max_xres + X_TILESIZE - 1) / X_TILESIZE;
  s.num_y_tiles = (s.max_yres + Y_TILESIZE - 1) / Y_TILESIZE;
  s.vga_tile_updated = new bool[s.num_x_tiles * s.num_y_tiles];
  for (unsigned y = 0; y < s.num_y_tiles; y++)
    for (unsigned x = 0; x < s.num_x_tiles; x++)
      SET_TILE_UPDATED(BX_VOODOO_THIS, x, y, 0);

  if (!SIM->get_param_bool(BXPN_RESTORE_FLAG)->get()) {
    start_fifo_thread();
  }

  BX_INFO(("3dfx Voodoo Graphics adapter (model=%s) initialized", voodoo_model_list[s.model]));
}

void bx_voodoo_base_c::voodoo_register_state(bx_list_c *parent)
{
  char name[8];
  int i, j, k;

  bx_list_c *vstate = new bx_list_c(parent, "vstate", "Voodoo Device State");
  new bx_shadow_data_c(vstate, "reg", (Bit8u*)v->reg, sizeof(v->reg));
  new bx_shadow_num_c(vstate, "alt_regmap", &v->alt_regmap);
  new bx_shadow_num_c(vstate, "pci_init_enable", &v->pci.init_enable, BASE_HEX);
  bx_list_c *pcififo = new bx_list_c(vstate, "pci_fifo", "PCI FIFO");
  BXRS_PARAM_BOOL(pcififo, enabled, v->pci.fifo.enabled);
  new bx_shadow_num_c(pcififo, "in", &v->pci.fifo.in);
  new bx_shadow_num_c(pcififo, "out", &v->pci.fifo.out);
  new bx_shadow_num_c(pcififo, "op_pending", &v->pci.op_pending);
  new bx_shadow_data_c(pcififo, "mem", (Bit8u*)v->pci.fifo_mem, sizeof(v->pci.fifo_mem));
  bx_list_c *dac = new bx_list_c(vstate, "dac", "DAC");
  for (i = 0; i < 8; i++) {
    sprintf(name, "reg%d", i);
    new bx_shadow_num_c(dac, name, &v->dac.reg[i], BASE_HEX);
  }
  new bx_shadow_num_c(dac, "read_result", &v->dac.read_result, BASE_HEX);
  new bx_shadow_num_c(dac, "vidclk", &v->vidclk);
  new bx_shadow_num_c(dac, "data_size", &v->dac.data_size);
  new bx_shadow_num_c(dac, "clk0_m", &v->dac.clk0_m);
  new bx_shadow_num_c(dac, "clk0_n", &v->dac.clk0_n);
  new bx_shadow_num_c(dac, "clk0_p", &v->dac.clk0_p);
  BXRS_PARAM_BOOL(vstate, vtimer_running, v->vtimer_running);
  bx_list_c *fbi = new bx_list_c(vstate, "fbi", "framebuffer");
  if ((s.model < VOODOO_BANSHEE) || (theVoodooVga == NULL)) {
    new bx_shadow_data_c(fbi, "ram", v->fbi.ram, v->fbi.mask + 1);
  }
  new bx_shadow_num_c(fbi, "rgboffs0", &v->fbi.rgboffs[0], BASE_HEX);
  new bx_shadow_num_c(fbi, "rgboffs1", &v->fbi.rgboffs[1], BASE_HEX);
  new bx_shadow_num_c(fbi, "rgboffs2", &v->fbi.rgboffs[2], BASE_HEX);
  new bx_shadow_num_c(fbi, "auxoffs", &v->fbi.auxoffs, BASE_HEX);
  new bx_shadow_num_c(fbi, "frontbuf", &v->fbi.frontbuf);
  new bx_shadow_num_c(fbi, "backbuf", &v->fbi.backbuf);
  new bx_shadow_num_c(fbi, "swaps_pending", &v->fbi.swaps_pending);
  new bx_shadow_num_c(fbi, "lfb_base", &v->fbi.lfb_base, BASE_HEX);
  new bx_shadow_num_c(fbi, "lfb_stride", &v->fbi.lfb_stride);
  new bx_shadow_num_c(fbi, "yorigin", &v->fbi.yorigin);
  new bx_shadow_num_c(fbi, "width", &v->fbi.width);
  new bx_shadow_num_c(fbi, "height", &v->fbi.height);
  new bx_shadow_num_c(fbi, "rowpixels", &v->fbi.rowpixels);
  new bx_shadow_num_c(fbi, "vblank_count", &v->fbi.vblank_count);
  BXRS_PARAM_BOOL(fbi, vblank_swap_pending, v->fbi.vblank_swap_pending);
  new bx_shadow_num_c(fbi, "vblank_swap", &v->fbi.vblank_swap);
  new bx_shadow_num_c(fbi, "vblank_dont_swap", &v->fbi.vblank_dont_swap);
  BXRS_PARAM_BOOL(fbi, cheating_allowed, v->fbi.cheating_allowed);
  new bx_shadow_num_c(fbi, "sign", &v->fbi.sign);
  new bx_shadow_num_c(fbi, "ax", &v->fbi.ax);
  new bx_shadow_num_c(fbi, "ay", &v->fbi.ay);
  new bx_shadow_num_c(fbi, "bx", &v->fbi.bx);
  new bx_shadow_num_c(fbi, "by", &v->fbi.by);
  new bx_shadow_num_c(fbi, "cx", &v->fbi.cx);
  new bx_shadow_num_c(fbi, "cy", &v->fbi.cy);
  new bx_shadow_num_c(fbi, "startr", &v->fbi.startr);
  new bx_shadow_num_c(fbi, "startg", &v->fbi.startg);
  new bx_shadow_num_c(fbi, "startb", &v->fbi.startb);
  new bx_shadow_num_c(fbi, "starta", &v->fbi.starta);
  new bx_shadow_num_c(fbi, "startz", &v->fbi.startz);
  new bx_shadow_num_c(fbi, "startw", &v->fbi.startw);
  new bx_shadow_num_c(fbi, "drdx", &v->fbi.drdx);
  new bx_shadow_num_c(fbi, "dgdx", &v->fbi.dgdx);
  new bx_shadow_num_c(fbi, "dbdx", &v->fbi.dbdx);
  new bx_shadow_num_c(fbi, "dadx", &v->fbi.dadx);
  new bx_shadow_num_c(fbi, "dzdx", &v->fbi.dzdx);
  new bx_shadow_num_c(fbi, "dwdx", &v->fbi.dwdx);
  new bx_shadow_num_c(fbi, "drdy", &v->fbi.drdy);
  new bx_shadow_num_c(fbi, "dgdy", &v->fbi.dgdy);
  new bx_shadow_num_c(fbi, "dbdy", &v->fbi.dbdy);
  new bx_shadow_num_c(fbi, "dady", &v->fbi.dady);
  new bx_shadow_num_c(fbi, "dzdy", &v->fbi.dzdy);
  new bx_shadow_num_c(fbi, "dwdy", &v->fbi.dwdy);
  new bx_shadow_num_c(fbi, "pingpong", &v->fbi.pingpong);
  new bx_shadow_num_c(fbi, "sverts", &v->fbi.sverts);
  bx_list_c *svert = new bx_list_c(fbi, "svert", "");
  for (i = 0; i < 3; i++) {
    sprintf(name, "%d", i);
    bx_list_c *num = new bx_list_c(svert, name, "");
    new bx_shadow_num_c(num, "x", &v->fbi.svert[i].x);
    new bx_shadow_num_c(num, "y", &v->fbi.svert[i].y);
    new bx_shadow_num_c(num, "a", &v->fbi.svert[i].a);
    new bx_shadow_num_c(num, "r", &v->fbi.svert[i].r);
    new bx_shadow_num_c(num, "g", &v->fbi.svert[i].g);
    new bx_shadow_num_c(num, "b", &v->fbi.svert[i].b);
    new bx_shadow_num_c(num, "z", &v->fbi.svert[i].z);
    new bx_shadow_num_c(num, "wb", &v->fbi.svert[i].wb);
    new bx_shadow_num_c(num, "w0", &v->fbi.svert[i].w0);
    new bx_shadow_num_c(num, "s0", &v->fbi.svert[i].s0);
    new bx_shadow_num_c(num, "t0", &v->fbi.svert[i].t0);
    new bx_shadow_num_c(num, "w1", &v->fbi.svert[i].w1);
    new bx_shadow_num_c(num, "s1", &v->fbi.svert[i].s1);
    new bx_shadow_num_c(num, "t1", &v->fbi.svert[i].t1);
  }
  BXRS_PARAM_BOOL(fbi, fifo_enabled, v->fbi.fifo.enabled);
  // memory FIFO data is part of the framebuffer memory
  new bx_shadow_num_c(fbi, "fifo_in", &v->fbi.fifo.in);
  new bx_shadow_num_c(fbi, "fifo_out", &v->fbi.fifo.out);
  bx_list_c *cmdfifo = new bx_list_c(fbi, "cmdfifo", "");
  for (i = 0; i < 2; i++) {
    sprintf(name, "%d", i);
    bx_list_c *num = new bx_list_c(cmdfifo, name, "");
    BXRS_PARAM_BOOL(num, enabled, v->fbi.cmdfifo[i].enabled);
    BXRS_PARAM_BOOL(num, count_holes, v->fbi.cmdfifo[i].count_holes);
    new bx_shadow_num_c(num, "base", &v->fbi.cmdfifo[i].base, BASE_HEX);
    new bx_shadow_num_c(num, "end", &v->fbi.cmdfifo[i].end, BASE_HEX);
    new bx_shadow_num_c(num, "rdptr", &v->fbi.cmdfifo[i].rdptr, BASE_HEX);
    new bx_shadow_num_c(num, "amin", &v->fbi.cmdfifo[i].amin, BASE_HEX);
    new bx_shadow_num_c(num, "amax", &v->fbi.cmdfifo[i].amax, BASE_HEX);
    new bx_shadow_num_c(num, "depth", &v->fbi.cmdfifo[i].depth);
    new bx_shadow_num_c(num, "depth_needed", &v->fbi.cmdfifo[i].depth_needed);
    new bx_shadow_num_c(num, "holes", &v->fbi.cmdfifo[i].holes);
    BXRS_PARAM_BOOL(num, cmd_ready, v->fbi.cmdfifo[i].cmd_ready);
    BXRS_PARAM_BOOL(num, jsr, v->fbi.cmdfifo[i].jsr);
    new bx_shadow_num_c(num, "retAddr", &v->fbi.cmdfifo[i].retAddr, BASE_HEX);
  }
  bx_list_c *fogblend = new bx_list_c(fbi, "fogblend", "");
  for (i = 0; i < 64; i++) {
    sprintf(name, "%d", i);
    new bx_shadow_num_c(fogblend, name, &v->fbi.fogblend[i]);
  }
  bx_list_c *fogdelta = new bx_list_c(fbi, "fogdelta", "");
  for (i = 0; i < 64; i++) {
    sprintf(name, "%d", i);
    new bx_shadow_num_c(fogdelta, name, &v->fbi.fogdelta[i]);
  }
  new bx_shadow_data_c(fbi, "clut", (Bit8u*)v->fbi.clut, sizeof(v->fbi.clut));
  bx_list_c *tmu = new bx_list_c(vstate, "tmu", "textures");
  for (i = 0; i < MAX_TMU; i++) {
    sprintf(name, "%d", i);
    bx_list_c *num = new bx_list_c(tmu, name, "");
    if (s.model < VOODOO_BANSHEE) {
      new bx_shadow_data_c(num, "ram", v->tmu[i].ram, (4 << 20));
    }
    BXRS_PARAM_BOOL(num, regdirty, v->tmu[i].regdirty);
    new bx_shadow_num_c(num, "starts", &v->tmu[i].starts);
    new bx_shadow_num_c(num, "startt", &v->tmu[i].startt);
    new bx_shadow_num_c(num, "startw", &v->tmu[i].startw);
    new bx_shadow_num_c(num, "dsdx", &v->tmu[i].dsdx);
    new bx_shadow_num_c(num, "dtdx", &v->tmu[i].dtdx);
    new bx_shadow_num_c(num, "dwdx", &v->tmu[i].dwdx);
    new bx_shadow_num_c(num, "dsdy", &v->tmu[i].dsdy);
    new bx_shadow_num_c(num, "dtdy", &v->tmu[i].dtdy);
    new bx_shadow_num_c(num, "dwdy", &v->tmu[i].dwdy);
    new bx_shadow_num_c(num, "lodmin", &v->tmu[i].lodmin);
    new bx_shadow_num_c(num, "lodmax", &v->tmu[i].lodmax);
    new bx_shadow_num_c(num, "lodbias", &v->tmu[i].lodbias);
    new bx_shadow_num_c(num, "lodmask", &v->tmu[i].lodmask);
    bx_list_c *lodoffs = new bx_list_c(num, "lodoffset", "");
    for (j = 0; j < 9; j++) {
      sprintf(name, "%d", j);
      new bx_shadow_num_c(lodoffs, name, &v->tmu[i].lodoffset[j]);
    }
    new bx_shadow_num_c(num, "detailmax", &v->tmu[i].detailmax);
    new bx_shadow_num_c(num, "detailbias", &v->tmu[i].detailbias);
    new bx_shadow_num_c(num, "wmask", &v->tmu[i].wmask);
    new bx_shadow_num_c(num, "hmask", &v->tmu[i].hmask);
    bx_list_c *ncc = new bx_list_c(num, "ncc", "");
    for (j = 0; j < 2; j++) {
      sprintf(name, "%d", j);
      bx_list_c *ncct = new bx_list_c(ncc, name, "");
      BXRS_PARAM_BOOL(ncct, dirty, v->tmu[i].ncc[j].dirty);
      bx_list_c *ir = new bx_list_c(ncct, "ir", "");
      bx_list_c *ig = new bx_list_c(ncct, "ig", "");
      bx_list_c *ib = new bx_list_c(ncct, "ib", "");
      bx_list_c *qr = new bx_list_c(ncct, "qr", "");
      bx_list_c *qg = new bx_list_c(ncct, "qg", "");
      bx_list_c *qb = new bx_list_c(ncct, "qb", "");
      for (k = 0; k < 4; k++) {
        sprintf(name, "%d", k);
        new bx_shadow_num_c(ir, name, &v->tmu[i].ncc[j].ir[k]);
        new bx_shadow_num_c(ig, name, &v->tmu[i].ncc[j].ig[k]);
        new bx_shadow_num_c(ib, name, &v->tmu[i].ncc[j].ib[k]);
        new bx_shadow_num_c(qr, name, &v->tmu[i].ncc[j].qr[k]);
        new bx_shadow_num_c(qg, name, &v->tmu[i].ncc[j].qg[k]);
        new bx_shadow_num_c(qb, name, &v->tmu[i].ncc[j].qb[k]);
      }
      bx_list_c *y = new bx_list_c(ncct, "y", "");
      for (k = 0; k < 16; k++) {
        sprintf(name, "%d", k);
        new bx_shadow_num_c(y, name, &v->tmu[i].ncc[j].y[k]);
      }
      new bx_shadow_data_c(ncct, "texel", (Bit8u*)v->tmu[i].ncc[j].texel, 256 * sizeof(rgb_t));
    }
    new bx_shadow_data_c(num, "palette", (Bit8u*)v->tmu[i].palette, 256 * sizeof(rgb_t));
    new bx_shadow_data_c(num, "palettea", (Bit8u*)v->tmu[i].palettea, 256 * sizeof(rgb_t));
  }
  new bx_shadow_num_c(vstate, "send_config", &v->send_config);
  // Voodoo2 blitter (plain data, no pointers)
  new bx_shadow_data_c(vstate, "blt", (Bit8u*)&v->blt, sizeof(v->blt));

  register_pci_state(parent);
}

void bx_voodoo_base_c::start_fifo_thread(void)
{
  voodoo_keep_alive = 1;
  bx_create_sem(&fifo_wakeup);
  bx_create_sem(&fifo_not_full);
  bx_set_sem(&fifo_not_full);
  BX_THREAD_CREATE(fifo_thread, this, fifo_thread_var);
}

void bx_voodoo_base_c::refresh_display(bool redraw)
{
  if (redraw) {
    v->fbi.video_changed = 1;
  }
  vertical_timer_handler(this);
  update();
}

void bx_voodoo_base_c::redraw_area(unsigned x0, unsigned y0, unsigned width,
                                   unsigned height)
{
  unsigned xt0, xt1, xti, yt0, yt1, yti;

  if (v->banshee.needs_update_mode) {
    return;
  }
  // nothing to do for an empty area (no display mode set yet), the tile
  // range calculation below would wrap around
  if ((width == 0) || (height == 0)) {
    return;
  }

  xt0 = x0 / X_TILESIZE;
  yt0 = y0 / Y_TILESIZE;
  xt1 = (x0 + width  - 1) / X_TILESIZE;
  yt1 = (y0 + height - 1) / Y_TILESIZE;
  if (xt1 >= s.num_x_tiles) xt1 = s.num_x_tiles - 1;
  if (yt1 >= s.num_y_tiles) yt1 = s.num_y_tiles - 1;
  for (yti=yt0; yti<=yt1; yti++) {
    for (xti=xt0; xti<=xt1; xti++) {
      SET_TILE_UPDATED(BX_VOODOO_THIS, xti, yti, 1);
    }
  }
}

bool bx_voodoo_base_c::update(void)
{
  Bit32u start;
  unsigned iHeight, iWidth, riHeight, riWidth;
  unsigned pitch, xc, yc, xti, yti;
  unsigned r, c, w, h;
  int i;
  Bit32u colour;
  Bit8u *vid_ptr, *vid_ptr2;
  Bit8u *tile_ptr, *tile_ptr2;
  Bit16u index;
  Bit32u offset;
  Bit16u x0 = 0, y0 = 0, x, y;
  bx_svga_tileinfo_t info;

  if (bx_gui->display_out_of_range())
    return false;
  BX_LOCK(render_mutex);
  bool retval = s.vdraw.vfreq_update;
  s.vdraw.vfreq_update = false;
  if (!s.vdraw.gui_update_pending) {
    BX_UNLOCK(render_mutex);
    return retval;
  }
  BX_LOCK(fifo_mutex);
  if (s.model >= VOODOO_BANSHEE) {
    start = v->fbi.rgboffs[0];
    pitch = (v->banshee.io[io_vidDesktopOverlayStride] >> 16) & 0x7fff;
#if !BANSHEE_TILED_FB
    if (v->banshee.overlay_tiled) {
      pitch *= 128;
    }
#endif
  } else {
    start = v->fbi.rgboffs[v->fbi.frontbuf];
    pitch = v->fbi.rowpixels * 2;
  }
  BX_UNLOCK(fifo_mutex);
  iWidth = s.vdraw.width;
  iHeight = s.vdraw.height;
  if (v->banshee.half_mode) {
    riHeight = iHeight / 2;
    if (v->banshee.double_width) {
      riWidth = iWidth / 2;
    } else {
      riWidth = iWidth;
    }
  } else {
    riHeight = iHeight;
    riWidth = iWidth;
  }
  if (v->banshee.overlay_tiled) {
#if BANSHEE_TILED_FB
    pitch &= 0x7f;
    offset = start - v->fbi.lfb_base;
    x0 = offset & 0x7f;
    y0 = (offset >> 7) & 0x1f;
    offset >>= 12;
    x0 += ((offset % pitch) << 7);
    y0 += ((offset / pitch) << 5);
#else
    offset = start - v->fbi.lfb_base;
    x0 = (offset % pitch) / 2;
    y0 = offset / pitch;
#endif
  }
  start &= v->fbi.mask;
  Bit8u *disp_ptr = &v->fbi.ram[start];
  // 16 bits per pixel, the last row ends riWidth pixels after its start
  if ((start + (Bit64u)pitch * (riHeight - 1) + riWidth * 2) > (v->fbi.mask + 1)) {
    BX_ERROR(("skip address wrap during update() (start = 0x%08x)", start));
    BX_UNLOCK(render_mutex);
    return retval;
  }
  if (bx_gui->graphics_tile_info_common(&info)) {
    if (info.snapshot_mode) {
      vid_ptr = disp_ptr;
      tile_ptr = bx_gui->get_snapshot_buffer();
      if (tile_ptr != NULL) {
        for (yc = 0; yc < iHeight; yc++) {
          vid_ptr2  = vid_ptr;
          tile_ptr2 = tile_ptr;
          for (xc = 0; xc < iWidth; xc++) {
            index = *(vid_ptr2);
            index |= *(vid_ptr2 + 1) << 8;
            colour = MAKE_COLOUR(
              v->fbi.pen[index] & 0x0000ff, 8, info.blue_shift, info.blue_mask,
              v->fbi.pen[index] & 0x00ff00, 16, info.green_shift, info.green_mask,
              v->fbi.pen[index] & 0xff0000, 24, info.red_shift, info.red_mask);
            *(tile_ptr2++) = (colour & 0xff);
            *(tile_ptr2++) = (Bit8u)(colour >> 8);
            if (!v->banshee.double_width || (xc & 1)) {
              vid_ptr2 += 2;
            }
          }
          if (!v->banshee.half_mode || (yc & 1)) {
            vid_ptr += pitch;
          }
          tile_ptr += info.pitch;
        }
        if (v->banshee.hwcursor.enabled) {
          draw_hwcursor(0, 0, &info);
        }
      }
    } else if (info.is_indexed) {
      BX_ERROR(("current guest pixel format is unsupported on indexed colour host displays"));
    } else {
      for (yc=0, yti = 0; yc<iHeight; yc+=Y_TILESIZE, yti++) {
        for (xc=0, xti = 0; xc<iWidth; xc+=X_TILESIZE, xti++) {
          if (GET_TILE_UPDATED(xti, yti)) {
#if !BANSHEE_TILED_FB
            if (v->banshee.half_mode) {
              if (v->banshee.double_width) {
                vid_ptr = disp_ptr + ((yc >> 1) * pitch + xc);
              } else {
                vid_ptr = disp_ptr + ((yc >> 1) * pitch + (xc << 1));
              }
            }
            else
#endif
            {
              vid_ptr = disp_ptr + (yc * pitch + (xc << 1));
            }
            tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
            for (r=0; r<h; r++) {
              vid_ptr2  = vid_ptr;
              tile_ptr2 = tile_ptr;
              for (c=0; c<w; c++) {
                if (v->banshee.overlay_tiled) {
                  if (v->banshee.half_mode) {
                    y = y0 + ((yc + r) >> 1);
                    if (v->banshee.double_width) {
                      x = x0 + xc + c;
                    } else {
                      x = x0 + ((xc + c) << 1);
                    }
                  } else {
                    x = x0 + ((xc + c) << 1);
                    y = y0 + yc + r;
                  }
#if BANSHEE_TILED_FB
                  offset = v->fbi.lfb_base + (x & 127) + ((x >> 7) * 128 * 32) + ((y & 31) * 128) + (y >> 5) * pitch * 128 * 32;
#else
                  offset = v->fbi.lfb_base + y * pitch + x;
#endif
                  vid_ptr2 = &v->fbi.ram[offset & v->fbi.mask];
                }
                index = *(vid_ptr2);
                index |= *(vid_ptr2 + 1) << 8;
                if (!v->banshee.double_width || (c & 1)) {
                  vid_ptr2 += 2;
                }
                colour = MAKE_COLOUR(
                  v->fbi.pen[index] & 0x0000ff, 8, info.blue_shift, info.blue_mask,
                  v->fbi.pen[index] & 0x00ff00, 16, info.green_shift, info.green_mask,
                  v->fbi.pen[index] & 0xff0000, 24, info.red_shift, info.red_mask);
                if (info.is_little_endian) {
                  for (i=0; i<info.bpp; i+=8) {
                    *(tile_ptr2++) = (Bit8u)(colour >> i);
                  }
                } else {
                  for (i=info.bpp-8; i>-8; i-=8) {
                    *(tile_ptr2++) = (Bit8u)(colour >> i);
                  }
                }
              }
              if (!v->banshee.half_mode || (r & 1)) {
                vid_ptr += pitch;
              }
              tile_ptr += info.pitch;
            }
            if (v->banshee.hwcursor.enabled) {
              draw_hwcursor(xc, yc, &info);
            }
            SET_TILE_UPDATED(BX_VOODOO_THIS, xti, yti, 0);
            bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
          }
        }
      }
    }
  } else {
    BX_PANIC(("cannot get svga tile info"));
  }
  s.vdraw.gui_update_pending = 0;
  BX_UNLOCK(render_mutex);
  return retval;
}

void bx_voodoo_base_c::reg_write(Bit32u reg, Bit32u value)
{
  // CMDFIFO register packet: registers with side effects (video timing,
  // DAC, fbiInit, CMDFIFO setup) take the same path as direct writes
  if (register_w_has_side_effects(reg & 0xff)) {
    register_w_common(reg, value);
  } else {
    register_w(reg, value, 1);
  }
}

void bx_voodoo_base_c::vertical_timer_handler(void *this_ptr)
{
  bx_voodoo_base_c *class_ptr = (bx_voodoo_base_c*)this_ptr;
  class_ptr->vertical_timer();
}

void bx_voodoo_base_c::vertical_timer(void)
{
  s.vdraw.frame_start = bx_virt_timer.time_usec(0);

  BX_LOCK(fifo_mutex);
  if (!fifo_empty(&v->pci.fifo) || !fifo_empty(&v->fbi.fifo)) {
    bx_set_sem(&fifo_wakeup);
  }
  BX_UNLOCK(fifo_mutex);
  if (v->fbi.cmdfifo[0].cmd_ready || v->fbi.cmdfifo[1].cmd_ready) {
    bx_set_sem(&fifo_wakeup);
  }

  /* count the retraces since the last swap (swap interval, swap history) */
  if (v->fbi.vblank_count < 255)
    v->fbi.vblank_count++;
  if (v->fbi.vblank_swap_pending && (v->fbi.vblank_count >= v->fbi.vblank_swap)) {
    swap_buffers(v);
    // the FIFO thread stopped processing until this swap
    bx_set_sem(&fifo_wakeup);
  }

  if (v->fbi.video_changed || v->fbi.clut_dirty) {
    // TODO: use tile-based update mechanism
    if (v->fbi.clut_dirty || (s.model < VOODOO_BANSHEE) || v->banshee.overlay.redraw) {
      redraw_area(0, 0, s.vdraw.width, s.vdraw.height);
    } else {
      if (v->banshee.double_width) {
        redraw_area((v->banshee.overlay.x0 << 1), v->banshee.overlay.y0,
                    (v->banshee.overlay.x1 - v->banshee.overlay.x0 + 1) << 1,
                    v->banshee.overlay.y1 - v->banshee.overlay.y0 + 1);
      } else {
        redraw_area(v->banshee.overlay.x0, v->banshee.overlay.y0,
                    v->banshee.overlay.x1 - v->banshee.overlay.x0 + 1,
                    v->banshee.overlay.y1 - v->banshee.overlay.y0 + 1);
      }
    }
    BX_LOCK(fifo_mutex);
    if (v->fbi.clut_dirty) {
      update_pens();
    }
    BX_UNLOCK(fifo_mutex);
    v->fbi.video_changed = 0;
    v->banshee.overlay.redraw = false;
    s.vdraw.gui_update_pending = 1;
  }
}

void bx_voodoo_base_c::set_irq_level(bool level)
{
  DEV_pci_set_irq(s.devfunc, pci_conf[0x3d], level);
}

// the class bx_voodoo_1_2_c

bx_voodoo_1_2_c::bx_voodoo_1_2_c() : bx_voodoo_base_c()
{
  s.mode_change_timer_id = BX_NULL_TIMER_HANDLE;
}

bx_voodoo_1_2_c::~bx_voodoo_1_2_c()
{
  SIM->get_bochs_root()->remove("voodoo");
}

void bx_voodoo_1_2_c::init_model(void)
{
  if (s.mode_change_timer_id == BX_NULL_TIMER_HANDLE) {
    s.mode_change_timer_id = bx_virt_timer.register_timer(this, mode_change_timer_handler,
       1000, 0, 0, 0, "voodoo_mode_change");
  }
  DEV_register_pci_handlers(this, &s.devfunc, BX_PLUGIN_VOODOO,
                            "3dfx Voodoo Graphics (SST-1/2)");
  if (s.model == VOODOO_1) {
    init_pci_conf(0x121a, 0x0001, 0x02, 0x000000, 0x00, BX_PCI_INTA);
  } else if (s.model == VOODOO_2) {
    init_pci_conf(0x121a, 0x0002, 0x02, 0x038000, 0x00, BX_PCI_INTA);
    pci_conf[0x10] = 0x08;
  }
  init_bar_mem(0, 0x1000000, mem_read_handler, mem_write_handler);
  s.vdraw.clock_enabled = 1;
  s.vdraw.output_on = 0;
  s.vdraw.override_on = 0;
  s.vdraw.screen_update_pending = 0;
  s.vdraw.vsync_usec = 0; // prevents crash in get_retrace
#if BX_DEBUGGER
  // register device for the 'info device' command (calls debug_dump())
  bx_dbg_register_debug_info("voodoo", theVoodooDevice);
#endif
}

void bx_voodoo_1_2_c::reset(unsigned type)
{
  unsigned i;

  static const struct reset_vals_t {
    unsigned      addr;
    unsigned char val;
  } reset_vals[] = {
    { 0x04, 0x00 }, { 0x05, 0x00 }, // command io / memory
    { 0x06, 0x00 }, { 0x07, 0x00 }, // status
    { 0x3c, 0x00 },                 // IRQ
    // initEnable
    { 0x40, 0x00 }, { 0x41, 0x00 },
    { 0x42, 0x00 }, { 0x43, 0x00 },
    // busSnoop0
    { 0x44, 0x00 }, { 0x45, 0x00 },
    { 0x46, 0x00 }, { 0x47, 0x00 },
    // busSnoop1
    { 0x48, 0x00 }, { 0x49, 0x00 },
    { 0x4a, 0x00 }, { 0x4b, 0x00 },

  };
  for (i = 0; i < sizeof(reset_vals) / sizeof(*reset_vals); ++i) {
    pci_conf[reset_vals[i].addr] = reset_vals[i].val;
  }
  if (s.model == VOODOO_2) {
    pci_conf[0x41] = 0x50;
    v->pci.init_enable = 0x5000;
  } else {
    v->pci.init_enable = 0x0000;
  }

  // registers, FIFOs and CMDFIFO return to the power-on state
  voodoo_reset_state();

  s.vdraw.output_on = 0;
  if (s.vdraw.override_on) {
    mode_change_timer_handler(this);
  }

  // Deassert IRQ
  set_irq_level(0);
}

void bx_voodoo_1_2_c::register_state(void)
{
  bx_list_c *list = new bx_list_c(SIM->get_bochs_root(), "voodoo", "Voodoo 1/2 State");
  voodoo_register_state(list);
  bx_list_c *vdraw = new bx_list_c(list, "vdraw", "Voodoo Draw State");
  BXRS_PARAM_BOOL(vdraw, clock_enabled, s.vdraw.clock_enabled);
  BXRS_PARAM_BOOL(vdraw, output_on, s.vdraw.output_on);
  BXRS_PARAM_BOOL(vdraw, override_on, s.vdraw.override_on);
}

void bx_voodoo_1_2_c::after_restore_state(void)
{
  Bit32s fifo_in = v->fbi.fifo.in, fifo_out = v->fbi.fifo.out;

  bx_pci_device_c::after_restore_pci_state();

  // the memory layout and memory FIFO location are derived from the
  // registers (keep the restored FIFO positions)
  recompute_video_memory(v);
  v->fbi.fifo.in = fifo_in;
  v->fbi.fifo.out = fifo_out;

  // texture lookup tables are not saved
  for (int i = 0; i < MAX_TMU; i++) {
    v->tmu[i].regdirty = 1;
    v->tmu[i].ncc[0].dirty = 1;
    v->tmu[i].ncc[1].dirty = 1;
  }

  if (s.vdraw.override_on) {
    // force update
    v->fbi.video_changed = 1;
    v->fbi.clut_dirty = 1;
    s.vdraw.frame_start = bx_virt_timer.time_usec(0);
    update_timing();
    DEV_vga_set_override(1, BX_VOODOO_THIS_PTR);
  }

  start_fifo_thread();
}

bool bx_voodoo_1_2_c::mem_read_handler(bx_phy_address addr, unsigned len,
                                       void *data, void *param)
{
  Bit32u val;
  if ((len == 8) || (len == 16)) {
    // MMX / SSE copies: read as dwords
    for (unsigned i = 0; i < (len >> 2); i++) {
      val = voodoo_r(((addr>>2) + i) & 0x3FFFFF);
#ifdef BX_LITTLE_ENDIAN
      ((Bit32u*)data)[i] = val;
#else
      ((Bit32u*)data)[(len >> 2) - 1 - i] = val;
#endif
    }
    return 1;
  }
  val = voodoo_r((addr>>2) & 0x3FFFFF);
  if (len == 4)
    *(Bit32u*)data = val;
  else if ((len == 2) && ((addr & 3) != 3))
    *(Bit16u*)data = val >> ((addr & 3) * 8);
  else if (len == 1)
    *(Bit8u*)data = val >> ((addr & 3) * 8);
  else {
    BX_ERROR(("Voodoo mem_read_handler: unknown len=%d", len));
    memset(data, 0xff, len);
  }

  return 1;
}

bool bx_voodoo_1_2_c::mem_write_handler(bx_phy_address addr, unsigned len,
                                        void *data, void *param)
{
  bx_voodoo_1_2_c *class_ptr = (bx_voodoo_1_2_c*)param;
  if (len == 16) {
    Bit64u *data64 = (Bit64u*)data;
#ifdef BX_LITTLE_ENDIAN
    class_ptr->mem_write(addr, 8, &data64[0]);
    class_ptr->mem_write(addr + 8, 8, &data64[1]);
#else
    class_ptr->mem_write(addr, 8, &data64[1]);
    class_ptr->mem_write(addr + 8, 8, &data64[0]);
#endif
  } else {
    class_ptr->mem_write(addr, len, data);
  }
  return 1;
}

void bx_voodoo_1_2_c::mem_write(bx_phy_address addr, unsigned len, void *data)
{
  Bit64u value = 0;

#ifdef BX_LITTLE_ENDIAN
  Bit8u *data_ptr = (Bit8u *) data;
#else // BX_BIG_ENDIAN
  Bit8u *data_ptr = (Bit8u *) data + (len - 1);
#endif
  for (unsigned i = 0; i < len; i++) {
    value |= ((Bit64u)*data_ptr << (i * 8));
#ifdef BX_LITTLE_ENDIAN
    data_ptr++;
#else // BX_BIG_ENDIAN
    data_ptr--;
#endif
  }
  if (len == 8) {
    voodoo_w((addr >> 2) & 0x3FFFFF, (Bit32u)value, 0xffffffff);
    voodoo_w(((addr >> 2) + 1) & 0x3FFFFF, (Bit32u)(value >> 32), 0xffffffff);
  } else if (len == 4) {
    voodoo_w((addr >> 2) & 0x3FFFFF, (Bit32u)value, 0xffffffff);
  } else if (len == 2) {
    if (addr & 3) {
      voodoo_w((addr >> 2) & 0x3FFFFF, Bit32u(value << 16), 0xffff0000);
    } else {
      voodoo_w((addr >> 2) & 0x3FFFFF, (Bit32u)value, 0x0000ffff);
    }
  } else if (len == 1) {
    voodoo_w((addr >> 2) & 0x3FFFFF, (Bit32u)(value << (8 * (addr & 3))), 0xffffffff);
  } else {
    BX_ERROR(("Voodoo mem_write(): unknown len=%d", len));
  }
}

void bx_voodoo_1_2_c::mode_change_timer_handler(void *this_ptr)
{
  bx_voodoo_1_2_c *class_ptr = (bx_voodoo_1_2_c*)this_ptr;
  class_ptr->mode_change_timer();
}

void bx_voodoo_1_2_c::mode_change_timer()
{
  s.vdraw.screen_update_pending = 0;

  if ((!s.vdraw.clock_enabled || !s.vdraw.output_on) && s.vdraw.override_on) {
    // switching off
    bx_virt_timer.deactivate_timer(s.vertical_timer_id);
    v->vtimer_running = 0;
    if (v->fbi.vblank_swap_pending) {
      // no more vertical retrace: swap now
      swap_buffers(v);
      bx_set_sem(&fifo_wakeup);
    }
    DEV_vga_set_override(0, NULL);
    s.vdraw.override_on = 0;
    s.vdraw.width = 0;
    s.vdraw.height = 0;
    v->fbi.vblank_swap_pending = 0;
    v->fbi.frontbuf = 0;
    v->fbi.backbuf = 1;
    v->fbi.video_changed = 0;
    s.vdraw.gui_update_pending = 0;
    BX_INFO(("Voodoo output disabled"));
  }

  if ((s.vdraw.clock_enabled && s.vdraw.output_on) && !s.vdraw.override_on) {
    // switching on
    if (!update_timing())
      return;
    DEV_vga_set_override(1, BX_VOODOO_THIS_PTR);
    s.vdraw.override_on = 1;
  }
}

bool bx_voodoo_1_2_c::update_timing(void)
{
  int htotal, vtotal, hsync, vsync;
  float hfreq, old_vertfreq = v->vertfreq;

  if (!s.vdraw.clock_enabled || !s.vdraw.output_on)
    return 0;
  if ((v->reg[hSync].u == 0) || (v->reg[vSync].u == 0))
    return 0;
  if (s.model == VOODOO_2) {
    htotal = ((v->reg[hSync].u >> 16) & 0x7ff) + 1 + (v->reg[hSync].u & 0x1ff) + 1;
    vtotal = ((v->reg[vSync].u >> 16) & 0x1fff) + (v->reg[vSync].u & 0x1fff);
    hsync = ((v->reg[hSync].u >> 16) & 0x7ff);
    vsync = ((v->reg[vSync].u >> 16) & 0x1fff);
  } else {
    htotal = ((v->reg[hSync].u >> 16) & 0x3ff) + 1 + (v->reg[hSync].u & 0xff) + 1;
    vtotal = ((v->reg[vSync].u >> 16) & 0xfff) + (v->reg[vSync].u & 0xfff);
    hsync = ((v->reg[hSync].u >> 16) & 0x3ff);
    vsync = ((v->reg[vSync].u >> 16) & 0xfff);
  }
  hfreq = v->vidclk / (float)htotal;
  if (((v->reg[fbiInit1].u >> 20) & 3) == 1) { // VCLK div 2
    hfreq /= 2;
  }
  if ((vtotal <= 0) || (hfreq <= 0.0f)) {
    // video timing or pixel clock not programmed (yet)
    return 0;
  }
  v->vertfreq = hfreq / (float)vtotal;
  s.vdraw.vfreq_update = (v->vertfreq != old_vertfreq);
  s.vdraw.htotal_usec = (unsigned)(1000000.0 / hfreq);
  s.vdraw.vtotal_usec = (unsigned)(1000000.0 / v->vertfreq);
  if (s.vdraw.vtotal_usec == 0)
    s.vdraw.vtotal_usec = 1;
  s.vdraw.htime_to_pixel = (double)htotal / (1000000.0 / hfreq);
  s.vdraw.hsync_usec = s.vdraw.htotal_usec * hsync / htotal;
  s.vdraw.vsync_usec = vsync * s.vdraw.htotal_usec;
  if ((s.vdraw.width != v->fbi.width) ||
      (s.vdraw.height != v->fbi.height)) {
    s.vdraw.width = v->fbi.width;
    s.vdraw.height = v->fbi.height;
    bx_gui->dimension_update_common(v->fbi.width, v->fbi.height, 0, 0, 16);
    if (v->fbi.vblank_swap_pending) {
      // do not lose the swap the FIFO thread is waiting for
      swap_buffers(v);
      bx_set_sem(&fifo_wakeup);
    }
    vertical_timer_handler(this);
  }
  v->fbi.swaps_pending = 0;
  if (v->vidclk != 0.0) {
    BX_INFO(("Voodoo output %dx%d@%uHz", v->fbi.width, v->fbi.height, (unsigned)v->vertfreq));
    bx_virt_timer.activate_timer(s.vertical_timer_id, (Bit32u)s.vdraw.vtotal_usec, 1);
    v->vtimer_running = 1;
  }
  return 1;
}

Bit32u bx_voodoo_1_2_c::get_retrace(bool hv)
{
  Bit64u time_in_frame = bx_virt_timer.time_usec(0) - s.vdraw.frame_start;
  if (time_in_frame >= s.vdraw.vsync_usec) {
    return 0;
  } else {
    Bit32u value = (Bit32u)(time_in_frame / s.vdraw.htotal_usec + 1);
    if (hv) {
      Bit32u time_in_line = (Bit32u)(time_in_frame % s.vdraw.htotal_usec);
      Bit32u hpixel = (Bit32u)(time_in_line * s.vdraw.htime_to_pixel);
      if (time_in_line < s.vdraw.hsync_usec) {
        value |= ((hpixel + 1) << 16);
      }
    }
    return value;
  }
}

Bit32u bx_voodoo_1_2_c::get_vtotal_usec(void)
{
  return (Bit32u)s.vdraw.vtotal_usec;
}

void bx_voodoo_1_2_c::output_enable(bool enabled)
{
  if (s.vdraw.output_on != enabled) {
    s.vdraw.output_on = enabled;
    update_screen_start();
  }
}

void bx_voodoo_1_2_c::update_screen_start(void)
{
  if (!s.vdraw.screen_update_pending) {
    s.vdraw.screen_update_pending = 1;
    bx_virt_timer.activate_timer(s.mode_change_timer_id, 1000, 0);
  }
}

// pci configuration space write callback handler
void bx_voodoo_1_2_c::pci_write_handler(Bit8u address, Bit32u value, unsigned io_len)
{
  Bit8u value8, oldval;

  if ((address >= 0x14) && (address < 0x34))
    return;

  BX_DEBUG_PCI_WRITE(address, value, io_len);
  for (unsigned i=0; i<io_len; i++) {
    value8 = (value >> (i*8)) & 0xFF;
    oldval = pci_conf[address+i];
    switch (address+i) {
      case 0x04:
        value8 &= 0x02;
        break;
      case 0x40:
      case 0x41:
      case 0x42:
      case 0x43:
        if (((address+i) == 0x40) && ((value8 ^ oldval) & 0x02)) {
          if ((value8 & 0x02) == 0) {
            // writes are processed directly from now on, finish the queued ones
            fifo_drain();
          }
          v->pci.fifo.enabled = ((value8 & 0x02) > 0);
          BX_DEBUG(("PCI FIFO now %sabled", v->pci.fifo.enabled ? "en":"dis"));
        }
        if (((address+i) == 0x41) && (s.model == VOODOO_2)) {
          value8 &= 0x0f;
          value8 |= 0x50;
        }
        v->pci.init_enable &= ~(0xffU << (((address+i) - 0x40) * 8));
        v->pci.init_enable |= ((Bit32u)value8 << (((address+i) - 0x40) * 8));
        break;
      case 0xc0:
        s.vdraw.clock_enabled = 1;
        update_screen_start();
        break;
      case 0xe0:
        s.vdraw.clock_enabled = 0;
        update_screen_start();
        break;
      default:
        value8 = oldval;
    }
    pci_conf[address+i] = value8;
  }
}

#if BX_DEBUGGER
void bx_voodoo_1_2_c::debug_dump(int argc, char **argv)
{
  dbg_printf("Voodoo%d adapter\n\n", (s.model == VOODOO_1) ? 1 : 2);
  if (s.vdraw.override_on) {
    dbg_printf("Current mode : %u x %u\n", v->fbi.width, v->fbi.height);
    dbg_printf("Start addresses:\n");
    dbg_printf("3D display:      0x%08x\n", v->fbi.rgboffs[v->fbi.frontbuf]);
    dbg_printf("3D draw buffer:  0x%08x\n", v->fbi.rgboffs[v->fbi.backbuf]);
    dbg_printf("3D depth buffer: 0x%08x\n", v->fbi.auxoffs);
  } else {
    dbg_printf("Output disabled\n");
  }
  if (argc > 0) {
    dbg_printf("\nAdditional options not supported\n");
  }
}
#endif

#endif // BX_SUPPORT_PCI && BX_SUPPORT_VOODOO
