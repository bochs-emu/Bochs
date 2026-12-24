/////////////////////////////////////////////////////////////////////////
// $Id$
/////////////////////////////////////////////////////////////////////////
//
//  Copyright (C) 2025-2026  The Bochs Project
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
//
/////////////////////////////////////////////////////////////////////////

#define BX_PLUGGABLE

#include "iodev.h"
#include "vgacore.h"
#include "pci.h"
#define BX_USE_BINARY_FWD_ROP
#define BX_USE_TERNARY_ROP
#include "bitblt.h"
#include "ddc.h"
#include "pxextract.h"
#include "geforce.h"
#include "virt_timer.h"

#include "bx_debug/debug.h"

#include <math.h>

#if BX_SUPPORT_GEFORCE

#define LOG_THIS theSvga->

#if BX_USE_GEFORCE_SMF
#define VGA_READ(addr,len)       bx_vgacore_c::read_handler(theSvga,addr,len)
#define VGA_WRITE(addr,val,len)  bx_vgacore_c::write_handler(theSvga,addr,val,len)
#define SVGA_READ(addr,len)      svga_read_handler(theSvga,addr,len)
#define SVGA_WRITE(addr,val,len) svga_write_handler(theSvga,addr,val,len)
#else
#define VGA_READ(addr,len)       bx_vgacore_c::read(addr,len)
#define VGA_WRITE(addr,val,len)  bx_vgacore_c::write(addr,val,len,0)
#define SVGA_READ(addr,len)      svga_read(addr,len)
#define SVGA_WRITE(addr,val,len) svga_write(addr,val,len)
#endif // BX_USE_GEFORCE_SMF

#define GEFORCE_PNPMMIO_SIZE        0x1000000

#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))

static bx_geforce_c *theSvga = NULL;

/* enumeration specifying which model of GeForce we are emulating */
enum
{
    GEFORCE_2,
    GEFORCE_3,
    GEFORCE_FX_5900,
    GEFORCE_6800,
    MAX_GEFORCE_TYPES
};


void geforce_init_options(void)
{
  static const char* geforce_model_list[] = {
    "geforce2",
    "geforce3",
    "geforcefx5900",
    "geforce6800",
    NULL
  };

  bx_param_enum_c *model = SIM->get_param_enum(BXPN_VGA_EXT_MODEL);
  model->set_enabled(1);
  model->set_label("GeForce model");
  model->set_description("Selects the GeForce model to emulate");
  model->set_choices(geforce_model_list, GEFORCE_3, GEFORCE_2);
}

void geforce_cleanup_options(void)
{
  bx_param_enum_c *model = SIM->get_param_enum(BXPN_VGA_EXT_MODEL);
  model->set_choices(NULL, 0, 0);
  model->set_label("Model");
  model->set_enabled(0);
}

Bit32s geforce_options_parser(const char *context, int num_params, char *params[])
{
  if (!strcmp(params[0], "geforce")) {
    if (!strncmp(params[1], "model=", 6)) {
      SIM->get_param_enum(BXPN_VGA_EXT_MODEL)->set_by_name(&params[1][6]);
    } else {
      BX_ERROR(("%s: unknown parameter for geforce ignored.", context));
    }
  } else {
    BX_PANIC(("%s: unknown directive '%s'", context, params[0]));
  }
  return 0;
}

Bit32s geforce_options_save(FILE *fp)
{
  return fprintf(fp, "geforce: model=%s\n", SIM->get_param_enum(BXPN_VGA_EXT_MODEL)->get_selected());
}

PLUGIN_ENTRY_FOR_MODULE(geforce)
{
  if (mode == PLUGIN_INIT) {
    theSvga = new bx_geforce_c();
    bx_devices.pluginVgaDevice = theSvga;
    BX_REGISTER_DEVICE_DEVMODEL(plugin, type, theSvga, BX_PLUGIN_GEFORCE);
    // add new configuration parameter for the config interface
    geforce_init_options();
    // register add-on option for bochsrc and command line
    SIM->register_addon_option("geforce", geforce_options_parser, geforce_options_save);
  } else if (mode == PLUGIN_FINI) {
    geforce_cleanup_options();
    SIM->unregister_addon_option("geforce");
    bx_list_c *menu = (bx_list_c*)SIM->get_param("display");
    menu->remove("geforce");
    delete theSvga;
  } else if (mode == PLUGIN_PROBE) {
    return (int)PLUGTYPE_VGA;
  } else if (mode == PLUGIN_FLAGS) {
    return PLUGFLAG_PCI;
  }
  return 0; // Success
}

#undef LOG_THIS
#define LOG_THIS BX_GEFORCE_THIS

bx_geforce_c::bx_geforce_c() : bx_vgacore_c()
{
  // nothing else to do
}

bx_geforce_c::~bx_geforce_c()
{
  SIM->get_bochs_root()->remove("geforce");
  BX_DEBUG(("Exit"));
}

bool bx_geforce_c::init_vga_extension(void)
{
  // Read in value from config interface
  Bit32s model_enum = (Bit8u)SIM->get_param_enum(BXPN_VGA_EXT_MODEL)->get();

  const char* model_string;
  if (model_enum == GEFORCE_2) {
    BX_GEFORCE_THIS card_type = 0x15;
    model_string = "GeForce2 Pro";
  } else if (model_enum == GEFORCE_3) {
    BX_GEFORCE_THIS card_type = 0x20;
    model_string = "GeForce3 Ti 500";
  } else if (model_enum == GEFORCE_FX_5900) {
    BX_GEFORCE_THIS card_type = 0x35;
    model_string = "GeForce FX 5900";
  } else if (model_enum == GEFORCE_6800) {
    BX_GEFORCE_THIS card_type = 0x40;
    model_string = "GeForce 6800 GT";
  } else {
    model_string = nullptr;
    BX_GEFORCE_THIS card_type = 0x00;
    BX_PANIC(("Unknown card type"));
  }

  if (!SIM->is_agp_device(BX_PLUGIN_GEFORCE)) {
    BX_PANIC(("%s should be plugged into AGP slot", model_string));
  }

  BX_GEFORCE_THIS pci_enabled = true;

  BX_GEFORCE_THIS put("GEFORCE");
  // initialize SVGA stuffs.
  BX_GEFORCE_THIS init_iohandlers(svga_read_handler, svga_write_handler, "geforce");
  DEV_register_ioread_handler(this, svga_read_handler, 0x03B4, "geforce", 2);
  DEV_register_ioread_handler(this, svga_read_handler, 0x03D0, "geforce", 7);
  DEV_register_ioread_handler(this, svga_read_handler, 0x03D2, "geforce", 2);
  DEV_register_ioread_handler(this, svga_read_handler, 0x03C3, "geforce", 3);
  DEV_register_iowrite_handler(this, svga_write_handler, 0x03D0, "geforce", 7);
  DEV_register_iowrite_handler(this, svga_write_handler, 0x03D2, "geforce", 2);
  BX_GEFORCE_THIS svga_init_members();
  BX_GEFORCE_THIS svga_init_pcihandlers();
  BX_GEFORCE_THIS bitblt_init();
  BX_GEFORCE_THIS init_method_handlers();
  BX_GEFORCE_THIS s.CRTC.max_reg = GEFORCE_CRTC_MAX;
  BX_GEFORCE_THIS s.max_xres = 2048;
  BX_GEFORCE_THIS s.max_yres = 1536;
  BX_INFO(("%s initialized", model_string));
#if BX_DEBUGGER
  // register device for the 'info device' command (calls debug_dump())
  bx_dbg_register_debug_info("geforce", this);
#endif
  return 1;
}

#define SETUP_BITBLT(num, name, flags) \
  do { \
    BX_GEFORCE_THIS rop_handler[num] = bitblt_rop_fwd_##name; \
    BX_GEFORCE_THIS rop_flags[num] = flags; \
  } while (0);

void bx_geforce_c::bitblt_init()
{
  for (int i = 0; i < 0x100; i++) {
    SETUP_BITBLT(i, nop, BX_ROP_PATTERN);
  }
  SETUP_BITBLT(0x00, 0, 0);                              // 0
  SETUP_BITBLT(0x05, notsrc_and_notdst, BX_ROP_PATTERN); // PSan
  SETUP_BITBLT(0x0a, notsrc_and_dst, BX_ROP_PATTERN);    // DPna
  SETUP_BITBLT(0x0f, notsrc, BX_ROP_PATTERN);            // Pn
  SETUP_BITBLT(0x11, notsrc_and_notdst, 0);              // DSon
  SETUP_BITBLT(0x22, notsrc_and_dst, 0);                 // DSna
  SETUP_BITBLT(0x33, notsrc, 0);                         // Sn
  SETUP_BITBLT(0x44, src_and_notdst, 0);                 // SDna
  SETUP_BITBLT(0x50, src_and_notdst, 0);                 // PDna
  SETUP_BITBLT(0x55, notdst, 0);                         // Dn
  SETUP_BITBLT(0x5a, src_xor_dst, BX_ROP_PATTERN);       // DPx
  SETUP_BITBLT(0x5f, notsrc_or_notdst, BX_ROP_PATTERN);  // DSan
  SETUP_BITBLT(0x66, src_xor_dst, 0);                    // DSx
  SETUP_BITBLT(0x77, notsrc_or_notdst, 0);               // DSan
  SETUP_BITBLT(0x88, src_and_dst, 0);                    // DSa
  SETUP_BITBLT(0x99, src_notxor_dst, 0);                 // DSxn
  SETUP_BITBLT(0xaa, nop, 0);                            // D
  SETUP_BITBLT(0xad, src_and_dst, BX_ROP_PATTERN);       // DPa
  SETUP_BITBLT(0xaf, notsrc_or_dst, BX_ROP_PATTERN);     // DPno
  SETUP_BITBLT(0xbb, notsrc_or_dst, 0);                  // DSno
  SETUP_BITBLT(0xcc, src, 0);                            // S
  SETUP_BITBLT(0xdd, src_and_notdst, 0);                 // SDna
  SETUP_BITBLT(0xee, src_or_dst, 0);                     // DSo
  SETUP_BITBLT(0xf0, src, BX_ROP_PATTERN);               // P
  SETUP_BITBLT(0xf5, src_or_notdst, BX_ROP_PATTERN);     // PDno
  SETUP_BITBLT(0xfa, src_or_dst, BX_ROP_PATTERN);        // DPo
  SETUP_BITBLT(0xff, 1, 0);                              // 1
}

void bx_geforce_c::svga_init_members()
{
  // clear all registers.
  BX_GEFORCE_THIS crtc.index = GEFORCE_CRTC_MAX + 1;
  for (int i = 0; i <= GEFORCE_CRTC_MAX; i++)
    BX_GEFORCE_THIS crtc.reg[i] = 0x00;

  BX_GEFORCE_THIS mc_soft_intr = false;
  BX_GEFORCE_THIS mc_intr_en = 0;
  BX_GEFORCE_THIS mc_enable = 0;
  BX_GEFORCE_THIS bus_intr = 0;
  BX_GEFORCE_THIS bus_intr_en = 0;
  BX_GEFORCE_THIS fifo_wait = false;
  BX_GEFORCE_THIS fifo_wait_soft = false;
  BX_GEFORCE_THIS fifo_wait_notify = false;
  BX_GEFORCE_THIS fifo_wait_flip = false;
  BX_GEFORCE_THIS fifo_wait_acquire = false;
  BX_GEFORCE_THIS fifo_intr = 0;
  BX_GEFORCE_THIS fifo_intr_en = 0;
  BX_GEFORCE_THIS fifo_ramht = 0;
  BX_GEFORCE_THIS fifo_ramfc = 0;
  BX_GEFORCE_THIS fifo_ramro = 0;
  BX_GEFORCE_THIS fifo_mode = 0;
  BX_GEFORCE_THIS fifo_cache1_push0 = 0;
  BX_GEFORCE_THIS fifo_cache1_push1 = 0;
  BX_GEFORCE_THIS fifo_cache1_put = 0;
  BX_GEFORCE_THIS fifo_cache1_dma_push = 0;
  BX_GEFORCE_THIS fifo_cache1_dma_instance = 0;
  BX_GEFORCE_THIS fifo_cache1_dma_put = 0;
  BX_GEFORCE_THIS fifo_cache1_dma_get = 0;
  BX_GEFORCE_THIS fifo_cache1_ref_cnt = 0;
  BX_GEFORCE_THIS fifo_cache1_pull0 = 0;
  BX_GEFORCE_THIS fifo_cache1_semaphore = 0;
  BX_GEFORCE_THIS fifo_cache1_get = 0;
  BX_GEFORCE_THIS fifo_grctx_instance = 0;
  for (int i = 0; i < GEFORCE_CACHE1_SIZE; i++) {
    BX_GEFORCE_THIS fifo_cache1_method[i] = 0;
    BX_GEFORCE_THIS fifo_cache1_data[i] = 0;
  }
  BX_GEFORCE_THIS rma_addr = 0;
  BX_GEFORCE_THIS timer_intr = 0;
  BX_GEFORCE_THIS timer_intr_en = 0;
  BX_GEFORCE_THIS timer_num = 0;
  BX_GEFORCE_THIS timer_den = 0;
  BX_GEFORCE_THIS timer_inittime1 = 0;
  BX_GEFORCE_THIS timer_inittime2 = 0;
  BX_GEFORCE_THIS timer_alarm = 0;
  BX_GEFORCE_THIS graph_intr = 0;
  BX_GEFORCE_THIS graph_nstatus = 0;
  BX_GEFORCE_THIS graph_nsource = 0;
  BX_GEFORCE_THIS graph_intr_en = 0;
  BX_GEFORCE_THIS graph_ctx_switch1 = 0;
  BX_GEFORCE_THIS graph_ctx_switch2 = 0;
  BX_GEFORCE_THIS graph_ctx_switch4 = 0;
  BX_GEFORCE_THIS graph_ctxctl_cur = 0;
  BX_GEFORCE_THIS graph_status = 0;
  BX_GEFORCE_THIS graph_trapped_addr = 0;
  BX_GEFORCE_THIS graph_trapped_data = 0;
  BX_GEFORCE_THIS graph_flip_read = 0;
  BX_GEFORCE_THIS graph_flip_write = 0;
  BX_GEFORCE_THIS graph_flip_modulo = 0;
  BX_GEFORCE_THIS graph_notify = 0;
  BX_GEFORCE_THIS graph_fifo = 0;
  BX_GEFORCE_THIS graph_bpixel = 0;
  BX_GEFORCE_THIS graph_channel_ctx_table = 0;
  BX_GEFORCE_THIS graph_offset0 = 0;
  BX_GEFORCE_THIS graph_pitch0 = 0;
  BX_GEFORCE_THIS crtc_intr = 0;
  BX_GEFORCE_THIS crtc_intr_en = 0;
  BX_GEFORCE_THIS crtc_start = 0;
  BX_GEFORCE_THIS crtc_config = 0;
  BX_GEFORCE_THIS crtc_raster_pos = 0;
  BX_GEFORCE_THIS crtc_cursor_offset = 0;
  BX_GEFORCE_THIS crtc_cursor_config = 0;
  BX_GEFORCE_THIS crtc_gpio_ext = 0;
  BX_GEFORCE_THIS ramdac_cu_start_pos = 0;
  BX_GEFORCE_THIS ramdac_vpll = 0;
  BX_GEFORCE_THIS ramdac_vpll_b = 0;
  BX_GEFORCE_THIS ramdac_pll_select = 0;
  BX_GEFORCE_THIS ramdac_general_control = 0;

  memset(BX_GEFORCE_THIS chs, 0x00, sizeof(BX_GEFORCE_THIS chs));
  for (int i = 0; i < GEFORCE_CHANNEL_COUNT; i++) {
    BX_GEFORCE_THIS chs[i].swzs_color_bytes = 1;
    BX_GEFORCE_THIS chs[i].s2d_color_bytes = 1;
    BX_GEFORCE_THIS chs[i].d3d_color_bytes = 1;
    BX_GEFORCE_THIS chs[i].d3d_depth_bytes = 1;
  }

  for (int i = 0; i < 4 * 1024 * 1024; i++)
    BX_GEFORCE_THIS unk_regs[i] = 0;

  BX_GEFORCE_THIS svga_unlock_special = 0;
  BX_GEFORCE_THIS svga_needs_update_tile = 1;
  BX_GEFORCE_THIS svga_needs_update_dispentire = 1;
  BX_GEFORCE_THIS svga_needs_update_mode = 0;
  BX_GEFORCE_THIS svga_double_width = 0;

  BX_GEFORCE_THIS svga_xres = 640;
  BX_GEFORCE_THIS svga_yres = 480;
  BX_GEFORCE_THIS svga_bpp = 8;
  BX_GEFORCE_THIS svga_pitch = 640;
  BX_GEFORCE_THIS bank_base[0] = 0;
  BX_GEFORCE_THIS bank_base[1] = 0;

  BX_GEFORCE_THIS hw_cursor.x = 0;
  BX_GEFORCE_THIS hw_cursor.y = 0;
  BX_GEFORCE_THIS hw_cursor.size = 32;
  BX_GEFORCE_THIS hw_cursor.offset = 0;
  BX_GEFORCE_THIS hw_cursor.bpp32 = false;
  BX_GEFORCE_THIS hw_cursor.enabled = false;

  if (BX_GEFORCE_THIS card_type == 0x15) {
    BX_GEFORCE_THIS s.memsize = 64 * 1024 * 1024;
    BX_GEFORCE_THIS bar2_size = 0;
    // Guess
    BX_GEFORCE_THIS straps0_primary_original = (0x7FF86C6B | 0x00000180);
  } else if (BX_GEFORCE_THIS card_type == 0x20) {
    BX_GEFORCE_THIS s.memsize = 64 * 1024 * 1024;
    BX_GEFORCE_THIS bar2_size = 0x00080000;
    // Matches real hardware with exception of disabled TV out
    BX_GEFORCE_THIS straps0_primary_original = (0x7FF86C6B | 0x00000180);
  } else {
    if (BX_GEFORCE_THIS card_type == 0x35) {
      BX_GEFORCE_THIS s.memsize = 128 * 1024 * 1024;
      BX_GEFORCE_THIS bar2_size = 0;
    } else {
      BX_GEFORCE_THIS s.memsize = 256 * 1024 * 1024;
      BX_GEFORCE_THIS bar2_size = 0x01000000;
    }
    // Guess
    BX_GEFORCE_THIS straps0_primary_original = (0x7FF86C4B | 0x00000180);
  }
  BX_GEFORCE_THIS straps0_primary = BX_GEFORCE_THIS straps0_primary_original;
  BX_GEFORCE_THIS ramin_flip = BX_GEFORCE_THIS s.memsize - 64;
  BX_GEFORCE_THIS memsize_mask = BX_GEFORCE_THIS s.memsize - 1;
  BX_GEFORCE_THIS class_mask = BX_GEFORCE_THIS card_type < 0x40 ? 0x00000FFF : 0x0000FFFF;

  // memory allocation.
  if (BX_GEFORCE_THIS s.memory == NULL)
    BX_GEFORCE_THIS s.memory = new Bit8u[BX_GEFORCE_THIS s.memsize];
  memset(BX_GEFORCE_THIS s.memory, 0x00, BX_GEFORCE_THIS s.memsize);
  BX_GEFORCE_THIS disp_ptr = BX_GEFORCE_THIS s.memory;
  BX_GEFORCE_THIS disp_offset = 0;
  BX_GEFORCE_THIS disp_end_offset = 0;

  // VCLK defaults after reset
  BX_GEFORCE_THIS s.vclk[0] = 25180000;
  BX_GEFORCE_THIS s.vclk[1] = 28325000;
  BX_GEFORCE_THIS s.vclk[2] = 41165000;
  BX_GEFORCE_THIS s.vclk[3] = 36082000;
}

void bx_geforce_c::reset(unsigned type)
{
  // reset VGA stuffs.
  BX_GEFORCE_THIS bx_vgacore_c::reset(type);
  // reset SVGA stuffs.
  BX_GEFORCE_THIS svga_init_members();
  BX_GEFORCE_THIS update_irq_level();
  BX_GEFORCE_THIS ddc.init();
  // Disable ROM shadowing to allow clearing of VRAM
  BX_GEFORCE_THIS pci_conf[0x50] = 0x00;
}

void bx_geforce_c::register_state(void)
{
  bx_list_c *list = new bx_list_c(SIM->get_bochs_root(), "geforce", "GeForce State");
  BX_GEFORCE_THIS vgacore_register_state(list);
  bx_list_c *crtc = new bx_list_c(list, "crtc");
  new bx_shadow_num_c(crtc, "index", &BX_GEFORCE_THIS crtc.index, BASE_HEX);
  new bx_shadow_data_c(crtc, "reg", BX_GEFORCE_THIS crtc.reg, GEFORCE_CRTC_MAX + 1, 1);
  BX_GEFORCE_THIS ddc.register_state(list);
  BXRS_PARAM_BOOL(list, svga_unlock_special, BX_GEFORCE_THIS svga_unlock_special);
  BXRS_PARAM_BOOL(list, svga_double_width, BX_GEFORCE_THIS svga_double_width);
  new bx_shadow_num_c(list, "svga_xres", &BX_GEFORCE_THIS svga_xres);
  new bx_shadow_num_c(list, "svga_yres", &BX_GEFORCE_THIS svga_yres);
  new bx_shadow_num_c(list, "svga_pitch", &BX_GEFORCE_THIS svga_pitch);
  new bx_shadow_num_c(list, "svga_bpp", &BX_GEFORCE_THIS svga_bpp);
  new bx_shadow_num_c(list, "svga_dispbpp", &BX_GEFORCE_THIS svga_dispbpp);
  new bx_shadow_num_c(list, "bank_base0", &BX_GEFORCE_THIS bank_base[0], BASE_HEX);
  new bx_shadow_num_c(list, "bank_base1", &BX_GEFORCE_THIS bank_base[1], BASE_HEX);
  bx_list_c *cursor = new bx_list_c(list, "hw_cursor");
  BXRS_PARAM_BOOL(cursor, enabled, BX_GEFORCE_THIS hw_cursor.enabled);
  BXRS_PARAM_BOOL(cursor, bpp32, BX_GEFORCE_THIS hw_cursor.bpp32);
  BXRS_PARAM_BOOL(cursor, vram, BX_GEFORCE_THIS hw_cursor.vram);
  new bx_shadow_num_c(cursor, "x", &BX_GEFORCE_THIS hw_cursor.x, BASE_HEX);
  new bx_shadow_num_c(cursor, "y", &BX_GEFORCE_THIS hw_cursor.y, BASE_HEX);
  new bx_shadow_num_c(cursor, "size", &BX_GEFORCE_THIS hw_cursor.size, BASE_HEX);
  new bx_shadow_num_c(cursor, "offset", &BX_GEFORCE_THIS hw_cursor.offset, BASE_HEX);
  BXRS_PARAM_BOOL(list, mc_soft_intr, BX_GEFORCE_THIS mc_soft_intr);
  new bx_shadow_num_c(list, "mc_intr_en", &BX_GEFORCE_THIS mc_intr_en, BASE_HEX);
  new bx_shadow_num_c(list, "mc_enable", &BX_GEFORCE_THIS mc_enable, BASE_HEX);
  new bx_shadow_num_c(list, "bus_intr", &BX_GEFORCE_THIS bus_intr, BASE_HEX);
  new bx_shadow_num_c(list, "bus_intr_en", &BX_GEFORCE_THIS bus_intr_en, BASE_HEX);
  BXRS_PARAM_BOOL(list, fifo_wait, BX_GEFORCE_THIS fifo_wait);
  BXRS_PARAM_BOOL(list, fifo_wait_soft, BX_GEFORCE_THIS fifo_wait_soft);
  BXRS_PARAM_BOOL(list, fifo_wait_notify, BX_GEFORCE_THIS fifo_wait_notify);
  BXRS_PARAM_BOOL(list, fifo_wait_flip, BX_GEFORCE_THIS fifo_wait_flip);
  BXRS_PARAM_BOOL(list, fifo_wait_acquire, BX_GEFORCE_THIS fifo_wait_acquire);
  new bx_shadow_num_c(list, "fifo_intr", &BX_GEFORCE_THIS fifo_intr, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_intr_en", &BX_GEFORCE_THIS fifo_intr_en, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_ramht", &BX_GEFORCE_THIS fifo_ramht, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_ramfc", &BX_GEFORCE_THIS fifo_ramfc, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_ramro", &BX_GEFORCE_THIS fifo_ramro, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_mode", &BX_GEFORCE_THIS fifo_mode, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_push0", &BX_GEFORCE_THIS fifo_cache1_push0, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_push1", &BX_GEFORCE_THIS fifo_cache1_push1, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_put", &BX_GEFORCE_THIS fifo_cache1_put, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_dma_push", &BX_GEFORCE_THIS fifo_cache1_dma_push, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_dma_instance", &BX_GEFORCE_THIS fifo_cache1_dma_instance, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_dma_put", &BX_GEFORCE_THIS fifo_cache1_dma_put, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_dma_get", &BX_GEFORCE_THIS fifo_cache1_dma_get, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_ref_cnt", &BX_GEFORCE_THIS fifo_cache1_ref_cnt, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_pull0", &BX_GEFORCE_THIS fifo_cache1_pull0, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_semaphore", &BX_GEFORCE_THIS fifo_cache1_semaphore, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_cache1_get", &BX_GEFORCE_THIS fifo_cache1_get, BASE_HEX);
  new bx_shadow_num_c(list, "fifo_grctx_instance", &BX_GEFORCE_THIS fifo_grctx_instance, BASE_HEX);
  new bx_shadow_data_c(list, "fifo_cache1_method", (Bit8u*)BX_GEFORCE_THIS fifo_cache1_method, GEFORCE_CACHE1_SIZE << 2, 1);
  new bx_shadow_data_c(list, "fifo_cache1_data", (Bit8u*)BX_GEFORCE_THIS fifo_cache1_data, GEFORCE_CACHE1_SIZE << 2, 1);
  new bx_shadow_num_c(list, "rma_addr", &BX_GEFORCE_THIS rma_addr, BASE_HEX);
  new bx_shadow_num_c(list, "timer_intr", &BX_GEFORCE_THIS timer_intr, BASE_HEX);
  new bx_shadow_num_c(list, "timer_intr_en", &BX_GEFORCE_THIS timer_intr_en, BASE_HEX);
  new bx_shadow_num_c(list, "timer_num", &BX_GEFORCE_THIS timer_num, BASE_HEX);
  new bx_shadow_num_c(list, "timer_den", &BX_GEFORCE_THIS timer_den, BASE_HEX);
  new bx_shadow_num_c(list, "timer_inittime1", &BX_GEFORCE_THIS timer_inittime1, BASE_HEX);
  new bx_shadow_num_c(list, "timer_inittime2", &BX_GEFORCE_THIS timer_inittime2, BASE_HEX);
  new bx_shadow_num_c(list, "timer_alarm", &BX_GEFORCE_THIS timer_alarm, BASE_HEX);
  new bx_shadow_num_c(list, "straps0_primary", &BX_GEFORCE_THIS straps0_primary, BASE_HEX);
  new bx_shadow_num_c(list, "straps0_primary_original", &BX_GEFORCE_THIS straps0_primary_original, BASE_HEX);
  new bx_shadow_num_c(list, "graph_intr", &BX_GEFORCE_THIS graph_intr, BASE_HEX);
  new bx_shadow_num_c(list, "graph_nstatus", &BX_GEFORCE_THIS graph_nstatus, BASE_HEX);
  new bx_shadow_num_c(list, "graph_nsource", &BX_GEFORCE_THIS graph_nsource, BASE_HEX);
  new bx_shadow_num_c(list, "graph_intr_en", &BX_GEFORCE_THIS graph_intr_en, BASE_HEX);
  new bx_shadow_num_c(list, "graph_ctx_switch1", &BX_GEFORCE_THIS graph_ctx_switch1, BASE_HEX);
  new bx_shadow_num_c(list, "graph_ctx_switch2", &BX_GEFORCE_THIS graph_ctx_switch2, BASE_HEX);
  new bx_shadow_num_c(list, "graph_ctx_switch4", &BX_GEFORCE_THIS graph_ctx_switch4, BASE_HEX);
  new bx_shadow_num_c(list, "graph_ctxctl_cur", &BX_GEFORCE_THIS graph_ctxctl_cur, BASE_HEX);
  new bx_shadow_num_c(list, "graph_status", &BX_GEFORCE_THIS graph_status, BASE_HEX);
  new bx_shadow_num_c(list, "graph_trapped_addr", &BX_GEFORCE_THIS graph_trapped_addr, BASE_HEX);
  new bx_shadow_num_c(list, "graph_trapped_data", &BX_GEFORCE_THIS graph_trapped_data, BASE_HEX);
  new bx_shadow_num_c(list, "graph_flip_read", &BX_GEFORCE_THIS graph_flip_read, BASE_HEX);
  new bx_shadow_num_c(list, "graph_flip_write", &BX_GEFORCE_THIS graph_flip_write, BASE_HEX);
  new bx_shadow_num_c(list, "graph_flip_modulo", &BX_GEFORCE_THIS graph_flip_modulo, BASE_HEX);
  new bx_shadow_num_c(list, "graph_notify", &BX_GEFORCE_THIS graph_notify, BASE_HEX);
  new bx_shadow_num_c(list, "graph_fifo", &BX_GEFORCE_THIS graph_fifo, BASE_HEX);
  new bx_shadow_num_c(list, "graph_bpixel", &BX_GEFORCE_THIS graph_bpixel, BASE_HEX);
  new bx_shadow_num_c(list, "graph_channel_ctx_table", &BX_GEFORCE_THIS graph_channel_ctx_table, BASE_HEX);
  new bx_shadow_num_c(list, "graph_offset0", &BX_GEFORCE_THIS graph_offset0, BASE_HEX);
  new bx_shadow_num_c(list, "graph_pitch0", &BX_GEFORCE_THIS graph_pitch0, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_intr", &BX_GEFORCE_THIS crtc_intr, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_intr_en", &BX_GEFORCE_THIS crtc_intr_en, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_start", &BX_GEFORCE_THIS crtc_start, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_config", &BX_GEFORCE_THIS crtc_config, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_raster_pos", &BX_GEFORCE_THIS crtc_raster_pos, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_cursor_offset", &BX_GEFORCE_THIS crtc_cursor_offset, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_cursor_config", &BX_GEFORCE_THIS crtc_cursor_config, BASE_HEX);
  new bx_shadow_num_c(list, "crtc_gpio_ext", &BX_GEFORCE_THIS crtc_gpio_ext, BASE_HEX);
  new bx_shadow_num_c(list, "ramdac_cu_start_pos", &BX_GEFORCE_THIS ramdac_cu_start_pos, BASE_HEX);
  new bx_shadow_num_c(list, "ramdac_vpll", &BX_GEFORCE_THIS ramdac_vpll, BASE_HEX);
  new bx_shadow_num_c(list, "ramdac_vpll_b", &BX_GEFORCE_THIS ramdac_vpll_b, BASE_HEX);
  new bx_shadow_num_c(list, "ramdac_pll_select", &BX_GEFORCE_THIS ramdac_pll_select, BASE_HEX);
  new bx_shadow_num_c(list, "ramdac_general_control", &BX_GEFORCE_THIS ramdac_general_control, BASE_HEX);
  new bx_shadow_data_c(list, "chs", (Bit8u*)BX_GEFORCE_THIS chs, sizeof(chs));
  register_pci_state(list);
}

void bx_geforce_c::after_restore_state(void)
{
  bx_pci_device_c::after_restore_pci_state();
  if (!(BX_GEFORCE_THIS crtc.reg[0x28] & 0x7f)) {
    BX_GEFORCE_THIS bx_vgacore_c::after_restore_state();
  } else {
    BX_GEFORCE_THIS svga_needs_update_mode = 1;
    BX_GEFORCE_THIS update();
  }
  for (int i = 0; i < GEFORCE_CHANNEL_COUNT; i++) {
    gf_channel* ch = &BX_GEFORCE_THIS chs[i];
    ch->d3d_shader_program_size = 0;
    ch->d3d_shader_program_cache = nullptr;
    d3d_rebuild_pixel_shader_cache(ch);
  }
}

void bx_geforce_c::redraw_area(unsigned x0, unsigned y0,
                               unsigned width, unsigned height)
{
  redraw_area_d((Bit32s)x0, (Bit32s)y0, width, height);
}

void bx_geforce_c::redraw_area_nd(Bit32u offset, Bit32u width, Bit32u height)
{
  if (BX_GEFORCE_THIS svga_pitch != 0) {
    Bit32u redraw_x = offset % BX_GEFORCE_THIS svga_pitch / (BX_GEFORCE_THIS svga_bpp >> 3);
    Bit32u redraw_y = offset / BX_GEFORCE_THIS svga_pitch;
    BX_GEFORCE_THIS redraw_area_nd(redraw_x, redraw_y, width, height);
  }
}

void bx_geforce_c::redraw_area_nd(Bit32s x0, Bit32s y0, Bit32u width, Bit32u height)
{
  if (s.y_doublescan) {
    y0 <<= 1;
    height <<= 1;
  }
  if (BX_GEFORCE_THIS svga_double_width) {
    x0 <<= 1;
    width <<= 1;
  }
  BX_GEFORCE_THIS redraw_area_d(x0, y0, width, height);
}

void bx_geforce_c::redraw_area_d(Bit32s x0, Bit32s y0, Bit32u width, Bit32u height)
{
  if (x0 + (Bit32s)width <= 0 || y0 + (Bit32s)height <= 0)
    return;

  // CR28 bit 7 (slave mode) is ignored like in update()
  if (!(BX_GEFORCE_THIS crtc.reg[0x28] & 0x7f)) {
    BX_GEFORCE_THIS bx_vgacore_c::redraw_area(x0, y0, width, height);
    return;
  }

  if (BX_GEFORCE_THIS svga_needs_update_mode)
    return;

  BX_GEFORCE_THIS svga_needs_update_tile = 1;

  unsigned xti, yti, xt0, xt1, yt0, yt1;
  xt0 = x0 <= 0 ? 0 : x0 / X_TILESIZE;
  yt0 = y0 <= 0 ? 0 : y0 / Y_TILESIZE;
  if (x0 < (Bit32s)BX_GEFORCE_THIS svga_xres) {
    xt1 = (x0 + width - 1) / X_TILESIZE;
  } else {
    xt1 = (BX_GEFORCE_THIS svga_xres - 1) / X_TILESIZE;
  }
  if (y0 < (Bit32s)BX_GEFORCE_THIS svga_yres) {
    yt1 = (y0 + height - 1) / Y_TILESIZE;
  } else {
    yt1 = (BX_GEFORCE_THIS svga_yres - 1) / Y_TILESIZE;
  }
  if ((x0 + width) > BX_GEFORCE_THIS svga_xres) {
    BX_GEFORCE_THIS redraw_area_d(0, y0 + 1, x0 + width - BX_GEFORCE_THIS svga_xres, height);
  }
  for (yti=yt0; yti<=yt1; yti++) {
    for (xti=xt0; xti<=xt1; xti++) {
      SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 1);
    }
  }
}

void bx_geforce_c::vertical_timer()
{
  bx_vgacore_c::vertical_timer();
  if (BX_GEFORCE_THIS vtimer_toggle) {
    BX_GEFORCE_THIS crtc_intr |= 0x00000001;
    BX_DEBUG(("vertical_timer, crtc_intr_en = %d, mc_intr_en = %d",
      BX_GEFORCE_THIS crtc_intr_en, BX_GEFORCE_THIS mc_intr_en));
    update_irq_level();
  }
  if (BX_GEFORCE_THIS fifo_wait_acquire) {
    BX_GEFORCE_THIS fifo_wait_acquire = false;
    update_fifo_wait();
    fifo_process();
  }
}

#undef LOG_THIS
#define LOG_THIS class_ptr->

bool bx_geforce_c::geforce_mem_read_handler(bx_phy_address addr, unsigned len,
                                            void *data, void *param)
{
  bx_geforce_c* class_ptr = (bx_geforce_c*)param;
  if (addr >= class_ptr->pci_bar[0].addr &&
      addr < (class_ptr->pci_bar[0].addr + GEFORCE_PNPMMIO_SIZE)) {
    Bit32u offset = addr & (GEFORCE_PNPMMIO_SIZE - 1);
    if (len == 1) {
      *(Bit8u*)data = class_ptr->register_read8(offset);
      BX_DEBUG(("MMIO read from 0x%08x, value 0x%02x", offset, *(Bit8u*)data));
    } else if (len == 2) {
      Bit16u value = (Bit16u)class_ptr->register_read32(offset);
      BX_DEBUG(("MMIO read from 0x%08x, value 0x%04x", offset, value));
      *((Bit16u*)data) = value;
    } else if (len == 4) {
      Bit32u value = class_ptr->register_read32(offset);
      BX_DEBUG(("MMIO read from 0x%08x, value 0x%08x", offset, value));
      *((Bit32u*)data) = value;
    } else {
      BX_PANIC(("MMIO read len %d", len));
    }
    return true;
  }

  if (class_ptr->bar2_size != 0 &&
      addr >= class_ptr->pci_bar[2].addr &&
      addr < (class_ptr->pci_bar[2].addr + class_ptr->bar2_size)) {
    Bit32u offset = addr & (class_ptr->bar2_size - 1);
    if (class_ptr->card_type >= 0x40) {
      if (len == 1) {
        *(Bit8u*)data = class_ptr->ramin_read8(offset);
        BX_DEBUG(("RAMIN read from 0x%08x, value 0x%02x", offset, *(Bit8u*)data));
      } else if (len == 4) {
        Bit32u value = class_ptr->ramin_read32(offset);
        BX_DEBUG(("RAMIN read from 0x%08x, value 0x%08x", offset, value));
        *((Bit32u*)data) = value;
      } else {
        BX_PANIC(("RAMIN read len %d", len));
      }
      return true;
    } else {
      BX_ERROR(("BAR2 read from 0x%08x", offset));
    }
  }

  Bit8u *data_ptr;
#ifdef BX_LITTLE_ENDIAN
  data_ptr = (Bit8u *) data;
#else // BX_BIG_ENDIAN
  data_ptr = (Bit8u *) data + (len - 1);
#endif
  for (unsigned i = 0; i < len; i++) {
    *data_ptr = class_ptr->mem_read(addr);
    addr++;
#ifdef BX_LITTLE_ENDIAN
    data_ptr++;
#else // BX_BIG_ENDIAN
    data_ptr--;
#endif
  }
  return true;
}

bool bx_geforce_c::geforce_mem_write_handler(bx_phy_address addr, unsigned len,
                                             void *data, void *param)
{
  bx_geforce_c* class_ptr = (bx_geforce_c*)param;
  if (addr >= class_ptr->pci_bar[0].addr &&
      addr < (class_ptr->pci_bar[0].addr + GEFORCE_PNPMMIO_SIZE)) {
    Bit32u offset = addr & (GEFORCE_PNPMMIO_SIZE - 1);
    if (len == 1) {
      BX_DEBUG(("MMIO write to 0x%08x, value 0x%02x", offset, *(Bit8u*)data));
      class_ptr->register_write8(offset, *(Bit8u*)data);
    } else if (len == 2) {
      Bit16u value = *((Bit16u*)data);
      BX_DEBUG(("MMIO write to 0x%08x, value 0x%04x", offset, value));
      class_ptr->register_write16(offset, value);
    } else if (len == 4) {
      Bit32u value = *((Bit32u*)data);
      BX_DEBUG(("MMIO write to 0x%08x, value 0x%08x", offset, value));
      class_ptr->register_write32(offset, value);
    } else if (len == 8) {
      Bit64u value = *((Bit64u*)data);
      BX_DEBUG(("MMIO write to 0x%08x, value 0x%016" FMT_64 "x", offset, value));
      class_ptr->register_write32(offset, (Bit32u)value);
      class_ptr->register_write32(offset + 4, value >> 32);
    } else {
      BX_PANIC(("MMIO write len %d", len));
    }
    return true;
  }

  if (class_ptr->bar2_size != 0 &&
      addr >= class_ptr->pci_bar[2].addr &&
      addr < (class_ptr->pci_bar[2].addr + class_ptr->bar2_size)) {
    Bit32u offset = addr & (class_ptr->bar2_size - 1);
    if (class_ptr->card_type >= 0x40) {
      if (len == 1) {
        BX_DEBUG(("RAMIN write to 0x%08x, value 0x%02x", offset, *(Bit8u*)data));
        class_ptr->ramin_write8(offset, *(Bit8u*)data);
      } else if (len == 4) {
        Bit32u value = *((Bit32u*)data);
        BX_DEBUG(("RAMIN write to 0x%08x, value 0x%08x", offset, value));
        class_ptr->ramin_write32(offset, value);
      } else if (len == 8) {
        Bit64u value = *((Bit64u*)data);
        BX_DEBUG(("RAMIN write to 0x%08x, value 0x%016" FMT_64 "x", offset, value));
        class_ptr->ramin_write32(offset, (Bit32u)value);
        class_ptr->ramin_write32(offset + 4, value >> 32);
      } else {
        BX_PANIC(("RAMIN write len %d", len));
      }
      return true;
    } else {
      BX_PANIC(("BAR2 write to 0x%08x", offset));
    }
  }

  Bit8u *data_ptr;
#ifdef BX_LITTLE_ENDIAN
  data_ptr = (Bit8u *) data;
#else // BX_BIG_ENDIAN
  data_ptr = (Bit8u *) data + (len - 1);
#endif
  for (unsigned i = 0; i < len; i++) {
    class_ptr->mem_write(addr, *data_ptr);
    addr++;
#ifdef BX_LITTLE_ENDIAN
    data_ptr++;
#else // BX_BIG_ENDIAN
    data_ptr--;
#endif
  }
  return true;
}

#undef LOG_THIS
#define LOG_THIS BX_GEFORCE_THIS

Bit8u bx_geforce_c::mem_read(bx_phy_address addr)
{
  if (BX_GEFORCE_THIS pci_bar[PCI_ROM_BAR].size > 0) {
    Bit32u mask = (BX_GEFORCE_THIS pci_bar[PCI_ROM_BAR].size - 1);
    if (((Bit32u)addr & ~mask) == BX_GEFORCE_THIS pci_bar[PCI_ROM_BAR].addr) {
      if (BX_GEFORCE_THIS pci_conf[0x30] & 0x01) {
        if (BX_GEFORCE_THIS pci_conf[0x50] == 0x00)
          return BX_GEFORCE_THIS pci_rom[addr & mask];
        else
          return BX_GEFORCE_THIS s.memory[(addr & mask) ^ BX_GEFORCE_THIS ramin_flip];
      } else {
        return 0xff;
      }
    }
  }

  if ((addr >= BX_GEFORCE_THIS pci_bar[1].addr) &&
      (addr < (BX_GEFORCE_THIS pci_bar[1].addr + BX_GEFORCE_THIS s.memsize))) {
    Bit32u offset = addr & BX_GEFORCE_THIS memsize_mask;
    return BX_GEFORCE_THIS s.memory[offset];
  }

  if (!(BX_GEFORCE_THIS crtc.reg[0x28] & 0x7f))
    return BX_GEFORCE_THIS bx_vgacore_c::mem_read(addr);

  if (addr >= 0xA0000 && addr <= 0xAFFFF) {
    Bit32u offset = addr & 0xffff;
    offset += BX_GEFORCE_THIS bank_base[0];
    offset &= BX_GEFORCE_THIS memsize_mask;
    return BX_GEFORCE_THIS s.memory[offset];
  }

  return 0xff;
}

void bx_geforce_c::mem_write(bx_phy_address addr, Bit8u value)
{
  if ((addr >= BX_GEFORCE_THIS pci_bar[1].addr) &&
      (addr < (BX_GEFORCE_THIS pci_bar[1].addr + BX_GEFORCE_THIS s.memsize))) {
    Bit32u offset = addr & BX_GEFORCE_THIS memsize_mask;
    BX_GEFORCE_THIS s.memory[offset] = value;
    if (offset < BX_GEFORCE_THIS disp_end_offset &&
        offset >= BX_GEFORCE_THIS disp_offset) {
      BX_GEFORCE_THIS svga_needs_update_tile = 1;
      offset -= BX_GEFORCE_THIS disp_offset;
      Bit32u x = (offset % BX_GEFORCE_THIS svga_pitch) / (BX_GEFORCE_THIS svga_bpp / 8);
      Bit32u y = offset / BX_GEFORCE_THIS svga_pitch;
      if (BX_GEFORCE_THIS s.y_doublescan)
        y <<= 1;
      if (BX_GEFORCE_THIS svga_double_width)
        x <<= 1;
      SET_TILE_UPDATED(BX_GEFORCE_THIS, x / X_TILESIZE, y / Y_TILESIZE, 1);
    }
    return;
  }

  if (!(BX_GEFORCE_THIS crtc.reg[0x28] & 0x7f)) {
    BX_GEFORCE_THIS bx_vgacore_c::mem_write(addr, value);
    return;
  }

  if (addr >= 0xA0000 && addr <= 0xAFFFF) {
    Bit32u offset = addr & 0xffff;
    if (BX_GEFORCE_THIS crtc.reg[0x1c] & 0x80) {
      BX_GEFORCE_THIS s.memory[offset ^ BX_GEFORCE_THIS ramin_flip] = value;
      return;
    }
    offset += BX_GEFORCE_THIS bank_base[0];
    offset &= BX_GEFORCE_THIS memsize_mask;
    BX_GEFORCE_THIS s.memory[offset] = value;
    if (BX_GEFORCE_THIS svga_pitch != 0) {
      BX_GEFORCE_THIS svga_needs_update_tile = 1;
      Bit32u x = (offset % BX_GEFORCE_THIS svga_pitch) / (BX_GEFORCE_THIS svga_bpp / 8);
      Bit32u y = offset / BX_GEFORCE_THIS svga_pitch;
      if (BX_GEFORCE_THIS s.y_doublescan)
        y <<= 1;
      if (BX_GEFORCE_THIS svga_double_width)
        x <<= 1;
      SET_TILE_UPDATED(BX_GEFORCE_THIS, x / X_TILESIZE, y / Y_TILESIZE, 1);
    }
  }
}

void bx_geforce_c::get_text_snapshot(Bit8u **text_snapshot,
                                    unsigned *txHeight, unsigned *txWidth)
{
  BX_GEFORCE_THIS bx_vgacore_c::get_text_snapshot(text_snapshot,txHeight,txWidth);
}

Bit32u bx_geforce_c::svga_read_handler(void *this_ptr, Bit32u address, unsigned io_len)
{
#if !BX_USE_GEFORCE_SMF
  bx_geforce_c *class_ptr = (bx_geforce_c *) this_ptr;

  return class_ptr->svga_read(address, io_len);
}

Bit32u bx_geforce_c::svga_read(Bit32u address, unsigned io_len)
{
#else
  UNUSED(this_ptr);
#endif // !BX_USE_GEFORCE_SMF

  if (address == 0x03C3 && io_len == 2)
    return VGA_READ(address, 1) | VGA_READ(address + 1, 1) << 8;

  if (address == 0x03d0 || address == 0x03d2) // RMA_ACCESS
  {
      if (io_len == 1) {
        BX_ERROR(("port 0x3d0 access with io_len = 1"));
        return 0;
      }
      Bit8u crtc38 = BX_GEFORCE_THIS crtc.reg[0x38];
      bool rma_enable = crtc38 & 1;
      if (!rma_enable) {
        BX_ERROR(("port 0x3d0 access is disabled"));
        return 0;
      }
      int rma_index = crtc38 >> 1;
      if (rma_index == 1) {
        if (address == 0x03d0) {
          //if (io_len == 2)
          //  BX_DEBUG(("rma: read address 0x%08x (lo)", BX_GEFORCE_THIS rma_addr));
          //else
          //  BX_DEBUG(("rma: read address 0x%08x", BX_GEFORCE_THIS rma_addr));
          return BX_GEFORCE_THIS rma_addr;
        } else {
          //BX_DEBUG(("rma: read address 0x%08x (hi)", BX_GEFORCE_THIS rma_addr));
          return BX_GEFORCE_THIS rma_addr >> 16;
        }
      }
      else if (rma_index == 2) {
        bool vram = false;
        Bit32u offset = BX_GEFORCE_THIS rma_addr;
        if (BX_GEFORCE_THIS rma_addr & 0x80000000) {
          vram = true;
          offset &= ~0x80000000;
        } 
        if ((!vram && offset < GEFORCE_PNPMMIO_SIZE) ||
             (vram && offset < BX_GEFORCE_THIS s.memsize)) {
          Bit32u value = vram ? vram_read32(offset) : register_read32(offset);
          if (address == 0x03d0) {
            if (io_len == 2)
              BX_DEBUG(("rma: read from 0x%08x value 0x????%04x", BX_GEFORCE_THIS rma_addr, value & 0xFFFF));
            else
              BX_DEBUG(("rma: read from 0x%08x value 0x%08x", BX_GEFORCE_THIS rma_addr, value));
            return value;
          } else {
            BX_DEBUG(("rma: read from 0x%08x value 0x%04x????", BX_GEFORCE_THIS rma_addr, value >> 16));
            return value >> 16;
          }
        } else {
          BX_ERROR(("rma: oob read from 0x%08x ignored", BX_GEFORCE_THIS rma_addr));
          return 0xFFFFFFFF;
        }
      }
      else if (rma_index == 3)
        BX_ERROR(("rma: read index 3"));
      else
        BX_PANIC(("rma: read unknown index %d", rma_index));
      return 0;
  }

  if ((io_len == 2) && ((address & 1) == 0)) {
    Bit32u value  = (Bit32u)SVGA_READ(address,1);
           value |= (Bit32u)SVGA_READ(address+1,1) << 8;
    return value;
  }

  if (io_len != 1) {
    BX_PANIC(("SVGA read: io_len != 1"));
  }

  switch (address) {
    case 0x03b4: /* VGA: CRTC Index Register (monochrome emulation modes) */
    case 0x03d4: /* VGA: CRTC Index Register (color emulation modes) */
      return BX_GEFORCE_THIS crtc.index;
    case 0x03b5: /* VGA: CRTC Registers (monochrome emulation modes) */
    case 0x03d5: /* VGA: CRTC Registers (color emulation modes) */
      if (BX_GEFORCE_THIS crtc.index > VGA_CRTC_MAX)
        return BX_GEFORCE_THIS svga_read_crtc(address,BX_GEFORCE_THIS crtc.index);
      else
        break;
    case 0x03c2: /* Input Status 0 */
      BX_DEBUG(("Input Status 0 read"));
      return 0x10; // Monitor presence detection (DAC Sensing)
    default:
      break;
  }

  return VGA_READ(address,io_len);
}

void bx_geforce_c::svga_write_handler(void *this_ptr, Bit32u address, Bit32u value, unsigned io_len)
{
#if !BX_USE_GEFORCE_SMF
  bx_geforce_c *class_ptr = (bx_geforce_c *) this_ptr;
  class_ptr->svga_write(address, value, io_len);
}

void bx_geforce_c::svga_write(Bit32u address, Bit32u value, unsigned io_len)
{
#else
  UNUSED(this_ptr);
#endif // !BX_USE_GEFORCE_SMF

  if (address == 0x03d0 || address == 0x03d2) // RMA_ACCESS
  {
      if (io_len == 1) {
        BX_DEBUG(("port 0x3d0 access with io_len = 1"));
        return;
      }
      Bit8u crtc38 = BX_GEFORCE_THIS crtc.reg[0x38];
      bool rma_enable = crtc38 & 1;
      if (!rma_enable) {
        BX_ERROR(("port 0x3d0 access is disabled"));
        return;
      }
      int rma_index = crtc38 >> 1;
      if (rma_index == 1) {
        if (address == 0x03d0) {
          if (io_len == 2) {
            BX_GEFORCE_THIS rma_addr &= 0xFFFF0000;
            BX_GEFORCE_THIS rma_addr |= value;
            //BX_DEBUG(("rma: address set to 0x%08x (lo)", BX_GEFORCE_THIS rma_addr));
          } else {
            BX_GEFORCE_THIS rma_addr = value;
            //BX_DEBUG(("rma: address set to 0x%08x", BX_GEFORCE_THIS rma_addr));
          }
        } else {
          BX_GEFORCE_THIS rma_addr &= 0x0000FFFF;
          BX_GEFORCE_THIS rma_addr |= value << 16;
          //BX_DEBUG(("rma: address set to 0x%08x (hi)", BX_GEFORCE_THIS rma_addr));
        }
      } else if (rma_index == 2) {
        BX_ERROR(("rma: write index 2"));
      } else if (rma_index == 3) {
        bool vram = false;
        Bit32u offset = BX_GEFORCE_THIS rma_addr & ~3; // Fix for 6800 GT BIOS
        if (BX_GEFORCE_THIS rma_addr & 0x80000000) {
          vram = true;
          offset &= ~0x80000000;
        }
        if ((!vram && offset < GEFORCE_PNPMMIO_SIZE) || 
             (vram && offset < BX_GEFORCE_THIS s.memsize)) {
          if (address == 0x03d0) {
            if (io_len == 2) {
              Bit32u value32 = vram ? vram_read32(offset) : register_read32(offset);
              value32 &= 0xFFFF0000;
              value32 |= value;
              if (vram)
                vram_write32(offset, value32);
              else
                register_write32(offset, value32);
              BX_DEBUG(("rma: write to 0x%08x value 0x????%04x", BX_GEFORCE_THIS rma_addr, value));
            } else {
              if (vram)
                vram_write32(offset, value);
              else
                register_write32(offset, value);
              BX_DEBUG(("rma: write to 0x%08x value 0x%08x", BX_GEFORCE_THIS rma_addr, value));
            }
          } else {
            Bit32u value32 = vram ? vram_read32(offset) : register_read32(offset);
            value32 &= 0x0000FFFF;
            value32 |= value << 16;
            if (vram)
              vram_write32(offset, value32);
            else
              register_write32(offset, value32);
            BX_DEBUG(("rma: write to 0x%08x value 0x%04x????", BX_GEFORCE_THIS rma_addr, value));
          }
        } else {
          BX_ERROR(("rma: oob write to 0x%08x ignored", BX_GEFORCE_THIS rma_addr));
        }
      } else {
        BX_PANIC(("rma: write unknown index %d", rma_index));
      }
      return;
  }

  if ((io_len == 2) && ((address & 1) == 0)) {
    SVGA_WRITE(address,value & 0xff,1);
    SVGA_WRITE(address+1,value >> 8,1);
    return;
  }

  if (io_len != 1) {
    BX_PANIC(("SVGA write: io_len != 1"));
  }

  switch (address) {
    case 0x03b4: /* VGA: CRTC Index Register (monochrome emulation modes) */
    case 0x03d4: /* VGA: CRTC Index Register (color emulation modes) */
      BX_GEFORCE_THIS crtc.index = value;
      break;
    case 0x03b5: /* VGA: CRTC Registers (monochrome emulation modes) */
    case 0x03d5: /* VGA: CRTC Registers (color emulation modes) */
      if (BX_GEFORCE_THIS crtc.index == 0x01 ||
          BX_GEFORCE_THIS crtc.index == 0x07 ||
          BX_GEFORCE_THIS crtc.index == 0x09 ||
          BX_GEFORCE_THIS crtc.index == 0x0c ||
          BX_GEFORCE_THIS crtc.index == 0x0d ||
          BX_GEFORCE_THIS crtc.index == 0x12 ||
          BX_GEFORCE_THIS crtc.index == 0x13 ||
          BX_GEFORCE_THIS crtc.index == 0x15 ||
          BX_GEFORCE_THIS crtc.index == 0x19 ||
          BX_GEFORCE_THIS crtc.index == 0x25 ||
          BX_GEFORCE_THIS crtc.index == 0x28 ||
          BX_GEFORCE_THIS crtc.index == 0x2D ||
          BX_GEFORCE_THIS crtc.index == 0x41 ||
          BX_GEFORCE_THIS crtc.index == 0x42) {
        BX_GEFORCE_THIS svga_needs_update_mode = 1;
      }
      if (BX_GEFORCE_THIS crtc.index <= VGA_CRTC_MAX) {
        VGA_WRITE(address,value,io_len);
        // CR00-CR07 keep their value while write protected (CR11 bit 7)
        BX_GEFORCE_THIS crtc.reg[BX_GEFORCE_THIS crtc.index] =
          BX_GEFORCE_THIS s.CRTC.reg[BX_GEFORCE_THIS crtc.index];
        return;
      } else {
        BX_GEFORCE_THIS svga_write_crtc(address, BX_GEFORCE_THIS crtc.index, value);
        if (BX_GEFORCE_THIS crtc.index == 0x25 ||
            BX_GEFORCE_THIS crtc.index == 0x2D ||
            BX_GEFORCE_THIS crtc.index == 0x41) {
          BX_GEFORCE_THIS calculate_retrace_timing();
        }
        return;
      }
      break;
    default:
      break;
  }

  VGA_WRITE(address,value,io_len);
}

Bit8u alpha_wrap(int value)
{
  return -(value >> 8) ^ value;
}

Bit16u bx_geforce_c::cursor_read16(Bit32u address)
{
  if (BX_GEFORCE_THIS hw_cursor.vram)
    return vram_read16(address);
  else
    return ramin_read16(address);
}

Bit32u bx_geforce_c::cursor_read32(Bit32u address)
{
  if (BX_GEFORCE_THIS hw_cursor.vram)
    return vram_read32(address);
  else
    return ramin_read32(address);
}

void bx_geforce_c::draw_hardware_cursor(unsigned xc, unsigned yc, bx_svga_tileinfo_t *info)
{
  Bit16s hwcx = BX_GEFORCE_THIS hw_cursor.x;
  Bit16s hwcy = BX_GEFORCE_THIS hw_cursor.y;
  Bit8u size = BX_GEFORCE_THIS hw_cursor.size;

  if (BX_GEFORCE_THIS svga_double_width) {
    hwcx <<= 1;
    hwcy <<= 1;
    size <<= 1;
  }

  unsigned w, h;
  Bit8u* tile_ptr;
  if (info->snapshot_mode) {
    tile_ptr = bx_gui->get_snapshot_buffer();
    w = BX_GEFORCE_THIS svga_xres;
    h = BX_GEFORCE_THIS svga_yres;
  } else {
    tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
  }
  if (BX_GEFORCE_THIS hw_cursor.enabled &&
      (int)xc < hwcx + size &&
      (int)(xc + w) > hwcx &&
      (int)yc < hwcy + size &&
      (int)(yc + h) > hwcy) {
    unsigned cx0 = hwcx > (int)xc ? hwcx : xc;
    unsigned cy0 = hwcy > (int)yc ? hwcy : yc;
    unsigned cx1 = hwcx + size < (int)(xc + w) ? hwcx + size : xc + w;
    unsigned cy1 = hwcy + size < (int)(yc + h) ? hwcy + size : yc + h;

    Bit8u display_color_bytes = BX_GEFORCE_THIS svga_bpp >> 3;
    Bit8u cursor_color_bytes = BX_GEFORCE_THIS hw_cursor.bpp32 ? 4 : 2;
    if (info->bpp == 15) info->bpp = 16;
    tile_ptr += info->pitch * (cy0 - yc) + info->bpp / 8 * (cx0 - xc);
    unsigned pitch = BX_GEFORCE_THIS hw_cursor.size * cursor_color_bytes;
    Bit32u cursor_ofs = BX_GEFORCE_THIS hw_cursor.offset +
      (pitch * (cy0 - hwcy) >> (int)BX_GEFORCE_THIS s.y_doublescan);
    Bit8u* vid_ptr = BX_GEFORCE_THIS disp_ptr + (BX_GEFORCE_THIS svga_pitch * cy0 >>
      (int)BX_GEFORCE_THIS s.y_doublescan);
    for (unsigned cy = cy0; cy < cy1; cy++) {
      Bit8u* tile_ptr2 = tile_ptr;
      Bit32u cursor_ofs2 = cursor_ofs + (cursor_color_bytes * (cx0 - hwcx) >>
        (int)BX_GEFORCE_THIS svga_double_width);
      Bit8u* vid_ptr2 = vid_ptr + (display_color_bytes * cx0 >>
        (int)BX_GEFORCE_THIS svga_double_width);
      for (unsigned cx = cx0; cx < cx1; cx++) {
        Bit8u dr, dg, db;
        if (display_color_bytes == 1) {
          if (info->is_indexed) {
            dr = dg = db = vid_ptr2[0];
          } else {
            Bit8u index = vid_ptr2[0];
            dr = (BX_GEFORCE_THIS s.pel.data[index].red << BX_GEFORCE_THIS s.dac_shift);
            dg = (BX_GEFORCE_THIS s.pel.data[index].green << BX_GEFORCE_THIS s.dac_shift);
            db = (BX_GEFORCE_THIS s.pel.data[index].blue << BX_GEFORCE_THIS s.dac_shift);
          }
        } else if (display_color_bytes == 2) {
          EXTRACT_565_TO_888(vid_ptr2[0] << 0 | vid_ptr2[1] << 8, dr, dg, db);
        } else {
          db = vid_ptr2[0];
          dg = vid_ptr2[1];
          dr = vid_ptr2[2];
        }
        Bit8u b, g, r;
        if (BX_GEFORCE_THIS hw_cursor.bpp32) {
          Bit32u cursor_color = cursor_read32(cursor_ofs2);
          if (cursor_color != 0) {
            Bit8u alpha, cr, cg, cb;
            EXTRACT_8888_TO_8888(cursor_color, alpha, cr, cg, cb);
            Bit8u ica = 0xFF - alpha;
            b = alpha_wrap(db * ica / 0xFF + cb);
            g = alpha_wrap(dg * ica / 0xFF + cg);
            r = alpha_wrap(dr * ica / 0xFF + cr);
          } else {
            b = db;
            g = dg;
            r = dr;
          }
        } else {
          Bit8u alpha, cr, cg, cb;
          EXTRACT_1555_TO_8888(cursor_read16(cursor_ofs2), alpha, cr, cg, cb);
          if (alpha) {
            b = cb;
            g = cg;
            r = cr;
          } else {
            b = db ^ cb;
            g = dg ^ cg;
            r = dr ^ cr;
          }
        }
        Bit32u color;
        if (display_color_bytes == 1) {
          color = b << 0 | g << 8 | r << 16;
        } else {
          color =
            BX_GEFORCE_THIS s.pel.data[b].blue << 0 |
            BX_GEFORCE_THIS s.pel.data[g].green << 8 |
            BX_GEFORCE_THIS s.pel.data[r].red << 16;
        }
        if (!info->is_indexed) {
          color = MAKE_COLOUR(
            color, 24, info->red_shift, info->red_mask,
            color, 16, info->green_shift, info->green_mask,
            color, 8, info->blue_shift, info->blue_mask);
          if (info->is_little_endian) {
            for (int i = 0; i < info->bpp; i += 8) {
              *(tile_ptr2++) = (Bit8u)(color >> i);
            }
          } else {
            for (int i = info->bpp - 8; i > -8; i -= 8) {
              *(tile_ptr2++) = (Bit8u)(color >> i);
            }
          }
        } else {
          *(tile_ptr2++) = (Bit8u)color;
        }
        if (!BX_GEFORCE_THIS svga_double_width || (cx & 1)) {
          cursor_ofs2 += cursor_color_bytes;
          vid_ptr2 += display_color_bytes;
        }
      }
      tile_ptr += info->pitch;
      if (!BX_GEFORCE_THIS s.y_doublescan || (cy & 1)) {
        cursor_ofs += pitch;
        vid_ptr += BX_GEFORCE_THIS svga_pitch;
      }
    }
  }
}

Bit16u bx_geforce_c::get_crtc_vtotal()
{
  return BX_GEFORCE_THIS crtc.reg[6] +
    ((BX_GEFORCE_THIS crtc.reg[7] & 0x01) << 8) +
    ((BX_GEFORCE_THIS crtc.reg[7] & 0x20) << 4) +
    ((BX_GEFORCE_THIS crtc.reg[0x25] & 1) << 10) +
    ((BX_GEFORCE_THIS crtc.reg[0x41] & 1) << 11) + 2;
}

void bx_geforce_c::get_crtc_params(bx_crtc_params_t* crtcp, Bit32u* vclock)
{
  Bit32u m = BX_GEFORCE_THIS ramdac_vpll & 0xFF;
  Bit32u n = (BX_GEFORCE_THIS ramdac_vpll >> 8) & 0xFF;
  Bit32u p = (BX_GEFORCE_THIS ramdac_vpll >> 16) & 0x07;
  Bit32u mb = 1;
  Bit32u nb = 1;
  if (BX_GEFORCE_THIS card_type == 0x35) {
    m &= 0xF;
    if (BX_GEFORCE_THIS ramdac_vpll & 0x00000080) {
      mb = (BX_GEFORCE_THIS ramdac_vpll >> 4) & 0x7;
      nb = ((BX_GEFORCE_THIS ramdac_vpll >> 21) & 0x18) |
            ((BX_GEFORCE_THIS ramdac_vpll >> 19) & 0x7);
    }
  } else if (BX_GEFORCE_THIS card_type >= 0x40 && BX_GEFORCE_THIS ramdac_vpll_b & 0x80000000) {
    mb =  BX_GEFORCE_THIS ramdac_vpll_b & 0xFF;
    nb = (BX_GEFORCE_THIS ramdac_vpll_b >> 8) & 0xFF;
  }
  if ((BX_GEFORCE_THIS ramdac_pll_select & 0x200) != 0 && m && mb) {
    Bit32u crystalFreq = 13500000;
    if (BX_GEFORCE_THIS straps0_primary & 0x00000040)
      crystalFreq = 14318000;
    if (BX_GEFORCE_THIS card_type > 0x20 && (BX_GEFORCE_THIS straps0_primary & 0x00400000) != 0)
      crystalFreq = 27000000;
    *vclock = (Bit32u)((Bit64u)crystalFreq * n * nb / m / mb >> p);
    crtcp->htotal = BX_GEFORCE_THIS crtc.reg[0] +
                    ((BX_GEFORCE_THIS crtc.reg[0x2D] & 1) << 8) + 5;
    crtcp->vtotal = get_crtc_vtotal();
    crtcp->vbstart = BX_GEFORCE_THIS crtc.reg[21] +
                     ((BX_GEFORCE_THIS crtc.reg[7] & 0x08) << 5) +
                     ((BX_GEFORCE_THIS crtc.reg[9] & 0x20) << 4) +
                     ((BX_GEFORCE_THIS crtc.reg[0x25] & 0x08) << 7) +
                     ((BX_GEFORCE_THIS crtc.reg[0x41] & 0x40) << 5);
    crtcp->vrstart = BX_GEFORCE_THIS crtc.reg[16] +
                     ((BX_GEFORCE_THIS crtc.reg[7] & 0x04) << 6) +
                     ((BX_GEFORCE_THIS crtc.reg[7] & 0x80) << 2) +
                     ((BX_GEFORCE_THIS crtc.reg[0x25] & 0x04) << 8) +
                     ((BX_GEFORCE_THIS crtc.reg[0x41] & 0x10) << 7);
  } else {
    bx_vgacore_c::get_crtc_params(crtcp, vclock);
  }
}

void bx_geforce_c::update(void)
{
  Bit8u crtc28 = BX_GEFORCE_THIS crtc.reg[0x28];

  if (crtc28 & 0x80) {
    crtc28 &= 0x7F;
    // This should not happen - emulation provides single connected display
    BX_DEBUG(("Slaved mode activated"));
  }

  if (crtc28 == 0x00) {
    BX_GEFORCE_THIS bx_vgacore_c::update();
    return;
  }

  if (BX_GEFORCE_THIS svga_needs_update_mode) {
    Bit32u iTopOffset =
       BX_GEFORCE_THIS crtc.reg[0x0d] |
      (BX_GEFORCE_THIS crtc.reg[0x0c] << 8) |
      (BX_GEFORCE_THIS crtc.reg[0x19] & 0x1F) << 16;
    iTopOffset <<= 2;
    iTopOffset += BX_GEFORCE_THIS crtc_start;

    Bit32u iPitch =
       BX_GEFORCE_THIS crtc.reg[0x13] |
      (BX_GEFORCE_THIS crtc.reg[0x19] >> 5 << 8) |
      (BX_GEFORCE_THIS crtc.reg[0x42] >> 6 & 1) << 11;
    iPitch <<= 3;

    Bit8u iBpp = 0;
    if (crtc28 == 0x01)
      iBpp = 8;
    else if (crtc28 == 0x02)
      iBpp = 16;
    else if (crtc28 == 0x03)
      iBpp = 32;
    else
      BX_PANIC(("unknown bpp"));

    Bit32u iWidth =
      (BX_GEFORCE_THIS crtc.reg[1] +
      ((BX_GEFORCE_THIS crtc.reg[0x2D] & 0x02) << 7) + 1) * 8;
    Bit32u iHeight =
      (BX_GEFORCE_THIS crtc.reg[18] |
      ((BX_GEFORCE_THIS crtc.reg[7] & 0x02) << 7) |
      ((BX_GEFORCE_THIS crtc.reg[7] & 0x40) << 3) |
      ((BX_GEFORCE_THIS crtc.reg[0x25] & 0x02) << 9) |
      ((BX_GEFORCE_THIS crtc.reg[0x41] & 0x04) << 9)) + 1;

    if (BX_GEFORCE_THIS s.y_doublescan && iHeight > iWidth) {
      iWidth <<= 1;
      BX_GEFORCE_THIS svga_double_width = true;
    } else {
      BX_GEFORCE_THIS svga_double_width = false;
    }

    if (iWidth != BX_GEFORCE_THIS svga_xres ||
        iHeight != BX_GEFORCE_THIS svga_yres ||
        iBpp != BX_GEFORCE_THIS svga_bpp) {
      BX_INFO(("switched to %u x %u x %u", iWidth, iHeight, iBpp));
    }

    BX_GEFORCE_THIS svga_xres = iWidth;
    BX_GEFORCE_THIS svga_yres = iHeight;
    BX_GEFORCE_THIS svga_bpp = iBpp;
    BX_GEFORCE_THIS svga_dispbpp = iBpp;
    BX_GEFORCE_THIS disp_ptr = BX_GEFORCE_THIS s.memory + iTopOffset;
    BX_GEFORCE_THIS disp_offset = iTopOffset;
    BX_GEFORCE_THIS disp_end_offset = iTopOffset + iPitch * iHeight;
    BX_GEFORCE_THIS svga_pitch = iPitch;
    // compatibilty settings for VGA core
    BX_GEFORCE_THIS s.last_xres = iWidth;
    BX_GEFORCE_THIS s.last_yres = iHeight;
    BX_GEFORCE_THIS s.last_bpp = iBpp;
    BX_GEFORCE_THIS s.last_fh = 0;
  }

  unsigned width, height, pitch;

  if (BX_GEFORCE_THIS svga_dispbpp != 4) {
    width  = BX_GEFORCE_THIS svga_xres;
    height = BX_GEFORCE_THIS svga_yres;
    pitch = BX_GEFORCE_THIS svga_pitch;
    if (BX_GEFORCE_THIS svga_needs_update_mode) {
      bx_gui->dimension_update_common(width, height, 0, 0, BX_GEFORCE_THIS svga_dispbpp);
      BX_GEFORCE_THIS s.last_bpp = BX_GEFORCE_THIS svga_dispbpp;
      BX_GEFORCE_THIS svga_needs_update_mode = 0;
      BX_GEFORCE_THIS svga_needs_update_dispentire = 1;
    }
  } else {
    BX_GEFORCE_THIS determine_screen_dimensions(&height, &width);
    pitch = BX_GEFORCE_THIS s.line_offset;
    if ((width != BX_GEFORCE_THIS s.last_xres) || (height != BX_GEFORCE_THIS s.last_yres) ||
        (BX_GEFORCE_THIS s.last_bpp > 8)) {
      bx_gui->dimension_update_common(width, height);
      BX_GEFORCE_THIS s.last_xres = width;
      BX_GEFORCE_THIS s.last_yres = height;
      BX_GEFORCE_THIS s.last_bpp = 8;
    }
  }
  if (bx_gui->display_out_of_range())
    return;

  if (BX_GEFORCE_THIS svga_needs_update_dispentire) {
    BX_GEFORCE_THIS redraw_area_d(0, 0, width, height);
    BX_GEFORCE_THIS svga_needs_update_dispentire = 0;
  }

  if (!BX_GEFORCE_THIS svga_needs_update_tile)
    return;

  BX_GEFORCE_THIS svga_needs_update_tile = 0;

  // the displayed area must be inside the video memory (pel panning adds
  // up to 7 bytes per row)
  if (BX_GEFORCE_THIS svga_dispbpp != 4) {
    unsigned rows = BX_GEFORCE_THIS s.y_doublescan ? ((height + 1) >> 1) : height;
    unsigned rowbytes = (BX_GEFORCE_THIS svga_double_width ? (width >> 1) : width) *
                        (BX_GEFORCE_THIS svga_bpp >> 3) + 7;
    if (((Bit64u)BX_GEFORCE_THIS disp_offset + (Bit64u)(rows - 1) * pitch + rowbytes) >
        BX_GEFORCE_THIS s.memsize) {
      BX_ERROR(("skip address wrap during update()"));
      return;
    }
  }

  unsigned xc, yc, xti, yti, hp;
  unsigned r, c, w, h, x, y;
  int i;
  Bit8u red, green, blue;
  Bit32u colour, row_addr;
  Bit8u * vid_ptr, * vid_ptr2;
  Bit8u * tile_ptr, * tile_ptr2;
  bx_svga_tileinfo_t info;
  Bit8u dac_size = (BX_GEFORCE_THIS s.dac_shift == 0) ? 8 : 6;

  if (bx_gui->graphics_tile_info_common(&info)) {
    if (info.snapshot_mode) {
      vid_ptr = BX_GEFORCE_THIS disp_ptr;
      tile_ptr = bx_gui->get_snapshot_buffer();
      if (tile_ptr != NULL) {
        for (yc = 0; yc < height; yc++) {
          vid_ptr2  = vid_ptr;
          tile_ptr2 = tile_ptr;
          if (BX_GEFORCE_THIS svga_dispbpp != 4) {
            for (xc = 0; xc < width; xc++) {
              memcpy(tile_ptr2, vid_ptr2, (BX_GEFORCE_THIS svga_bpp >> 3));
              if (!BX_GEFORCE_THIS svga_double_width || (xc & 1)) {
                vid_ptr2 += (BX_GEFORCE_THIS svga_bpp >> 3);
              }
              tile_ptr2 += ((info.bpp + 1) >> 3);
            }
            if (!BX_GEFORCE_THIS s.y_doublescan || (yc & 1)) {
              vid_ptr += pitch;
            }
          } else {
            row_addr = BX_GEFORCE_THIS s.CRTC.start_addr + (yc * pitch);
            for (xc = 0; xc < width; xc++) {
              *(tile_ptr2++) = BX_GEFORCE_THIS get_vga_pixel(xc, yc, row_addr, 0, 0xffff, 0, BX_GEFORCE_THIS s.memory);
            }
          }
          tile_ptr += info.pitch;
        }
        draw_hardware_cursor(0, 0, &info);
      }
    } else if (info.is_indexed) {
      switch (BX_GEFORCE_THIS svga_dispbpp) {
        case 4:
          for (yc=0, yti = 0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti = 0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<h; r++) {
                  y = yc + r;
                  if (BX_GEFORCE_THIS s.y_doublescan) y >>= 1;
                  row_addr = BX_GEFORCE_THIS s.CRTC.start_addr + (y * pitch);
                  tile_ptr2 = tile_ptr;
                  for (c=0; c<w; c++) {
                    x = xc + c;
                    *(tile_ptr2++) = BX_GEFORCE_THIS get_vga_pixel(x, y, row_addr, 0, 0xffff, 0, BX_GEFORCE_THIS s.memory);
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
        case 15:
        case 16:
        case 32:
          BX_ERROR(("current guest pixel format is unsupported on indexed colour host displays, svga_dispbpp=%d",
            BX_GEFORCE_THIS svga_dispbpp));
          break;
        case 8:
          hp = BX_GEFORCE_THIS s.attribute_ctrl.horiz_pel_panning & 0x07;
          for (yc=0, yti = 0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti = 0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                if (!BX_GEFORCE_THIS s.y_doublescan) {
                  vid_ptr = BX_GEFORCE_THIS disp_ptr + (yc * pitch + xc + hp);
                } else {
                  if (!BX_GEFORCE_THIS svga_double_width) {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + xc + hp);
                  } else {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + ((xc + hp) >> 1));
                  }
                }
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<h; r++) {
                  vid_ptr2  = vid_ptr;
                  tile_ptr2 = tile_ptr;
                  for (c=0; c<w; c++) {
                    colour = *(vid_ptr2);
                    if (!BX_GEFORCE_THIS svga_double_width || (c & 1)) {
                      vid_ptr2++;
                    }
                    *(tile_ptr2++) = colour;
                  }
                  if (!BX_GEFORCE_THIS s.y_doublescan || (r & 1)) {
                    vid_ptr += pitch;
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
      }
    }
    else {
      switch (BX_GEFORCE_THIS svga_dispbpp) {
        case 4:
          for (yc=0, yti=0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti=0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<Y_TILESIZE; r++) {
                  tile_ptr2 = tile_ptr;
                  y = yc + r;
                  if (BX_GEFORCE_THIS s.y_doublescan) y >>= 1;
                  row_addr = BX_GEFORCE_THIS s.CRTC.start_addr + (y * pitch);
                  for (c=0; c<X_TILESIZE; c++) {
                    x = xc + c;
                    colour = BX_GEFORCE_THIS get_vga_pixel(x, y, row_addr, 0, 0xffff, 0, BX_GEFORCE_THIS s.memory);
                    colour = MAKE_COLOUR(
                      BX_GEFORCE_THIS s.pel.data[colour].red, 6, info.red_shift, info.red_mask,
                      BX_GEFORCE_THIS s.pel.data[colour].green, 6, info.green_shift, info.green_mask,
                      BX_GEFORCE_THIS s.pel.data[colour].blue, 6, info.blue_shift, info.blue_mask);
                    if (info.is_little_endian) {
                      for (i=0; i<info.bpp; i+=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    } else {
                      for (i=info.bpp-8; i>-8; i-=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    }
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
        case 8:
          hp = BX_GEFORCE_THIS s.attribute_ctrl.horiz_pel_panning & 0x07;
          for (yc=0, yti = 0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti = 0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                if (!BX_GEFORCE_THIS s.y_doublescan) {
                  vid_ptr = BX_GEFORCE_THIS disp_ptr + (yc * pitch + xc + hp);
                } else {
                  if (!BX_GEFORCE_THIS svga_double_width) {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + xc + hp);
                  } else {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + ((xc + hp) >> 1));
                  }
                }
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<h; r++) {
                  vid_ptr2  = vid_ptr;
                  tile_ptr2 = tile_ptr;
                  for (c=0; c<w; c++) {
                    colour = *(vid_ptr2);
                    if (!BX_GEFORCE_THIS svga_double_width || (c & 1)) {
                      vid_ptr2++;
                    }
                    colour = MAKE_COLOUR(
                      BX_GEFORCE_THIS s.pel.data[colour].red, dac_size, info.red_shift, info.red_mask,
                      BX_GEFORCE_THIS s.pel.data[colour].green, dac_size, info.green_shift, info.green_mask,
                      BX_GEFORCE_THIS s.pel.data[colour].blue, dac_size, info.blue_shift, info.blue_mask);
                    if (info.is_little_endian) {
                      for (i=0; i<info.bpp; i+=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    } else {
                      for (i=info.bpp-8; i>-8; i-=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    }
                  }
                  if (!BX_GEFORCE_THIS s.y_doublescan || (r & 1)) {
                    vid_ptr += pitch;
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
        case 15:
          hp = BX_GEFORCE_THIS s.attribute_ctrl.horiz_pel_panning & 0x01;
          for (yc=0, yti = 0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti = 0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                if (!BX_GEFORCE_THIS s.y_doublescan) {
                  vid_ptr = BX_GEFORCE_THIS disp_ptr + (yc * pitch + ((xc + hp) << 1));
                } else {
                  if (!BX_GEFORCE_THIS svga_double_width) {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + ((xc + hp) << 1));
                  } else {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + xc + (hp << 1));
                  }
                }
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<h; r++) {
                  vid_ptr2  = vid_ptr;
                  tile_ptr2 = tile_ptr;
                  for (c=0; c<w; c++) {
                    colour = *(vid_ptr2);
                    colour |= *(vid_ptr2+1) << 8;
                    if (!BX_GEFORCE_THIS svga_double_width || (c & 1)) {
                      vid_ptr2 += 2;
                    }
                    EXTRACT_x555_TO_888(colour, red, green, blue);
                    colour = MAKE_COLOUR(
                      BX_GEFORCE_THIS s.pel.data[blue].blue, 8, info.blue_shift, info.blue_mask,
                      BX_GEFORCE_THIS s.pel.data[green].green, 8, info.green_shift, info.green_mask,
                      BX_GEFORCE_THIS s.pel.data[red].red, 8, info.red_shift, info.red_mask);
                    if (info.is_little_endian) {
                      for (i=0; i<info.bpp; i+=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    } else {
                      for (i=info.bpp-8; i>-8; i-=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    }
                  }
                  if (!BX_GEFORCE_THIS s.y_doublescan || (r & 1)) {
                    vid_ptr  += pitch;
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
        case 16:
          hp = BX_GEFORCE_THIS s.attribute_ctrl.horiz_pel_panning & 0x01;
          for (yc=0, yti = 0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti = 0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                if (!BX_GEFORCE_THIS s.y_doublescan) {
                  vid_ptr = BX_GEFORCE_THIS disp_ptr + (yc * pitch + ((xc + hp) << 1));
                } else {
                  if (!BX_GEFORCE_THIS svga_double_width) {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + ((xc + hp) << 1));
                  } else {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + xc + (hp << 1));
                  }
                }
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<h; r++) {
                  vid_ptr2  = vid_ptr;
                  tile_ptr2 = tile_ptr;
                  for (c=0; c<w; c++) {
                    colour = *(vid_ptr2);
                    colour |= *(vid_ptr2+1) << 8;
                    if (!BX_GEFORCE_THIS svga_double_width || (c & 1)) {
                      vid_ptr2 += 2;
                    }
                    EXTRACT_565_TO_888(colour, red, green, blue);
                    colour = MAKE_COLOUR(
                      BX_GEFORCE_THIS s.pel.data[blue].blue, 8, info.blue_shift, info.blue_mask,
                      BX_GEFORCE_THIS s.pel.data[green].green, 8, info.green_shift, info.green_mask,
                      BX_GEFORCE_THIS s.pel.data[red].red, 8, info.red_shift, info.red_mask);
                    if (info.is_little_endian) {
                      for (i=0; i<info.bpp; i+=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    } else {
                      for (i=info.bpp-8; i>-8; i-=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    }
                  }
                  if (!BX_GEFORCE_THIS s.y_doublescan || (r & 1)) {
                    vid_ptr  += pitch;
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
        case 32:
          for (yc=0, yti = 0; yc<height; yc+=Y_TILESIZE, yti++) {
            for (xc=0, xti = 0; xc<width; xc+=X_TILESIZE, xti++) {
              if (GET_TILE_UPDATED (xti, yti)) {
                if (!BX_GEFORCE_THIS s.y_doublescan) {
                  vid_ptr = BX_GEFORCE_THIS disp_ptr + (yc * pitch + (xc << 2));
                } else {
                  if (!BX_GEFORCE_THIS svga_double_width) {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + (xc << 2));
                  } else {
                    vid_ptr = BX_GEFORCE_THIS disp_ptr + ((yc >> 1) * pitch + (xc << 1));
                  }
                }
                tile_ptr = bx_gui->graphics_tile_get(xc, yc, &w, &h);
                for (r=0; r<h; r++) {
                  vid_ptr2  = vid_ptr;
                  tile_ptr2 = tile_ptr;
                  for (c=0; c<w; c++) {
                    blue = *(vid_ptr2);
                    green = *(vid_ptr2+1);
                    red = *(vid_ptr2+2);
                    if (!BX_GEFORCE_THIS svga_double_width || (c & 1)) {
                      vid_ptr2 += 4;
                    }
                    colour = MAKE_COLOUR(
                      BX_GEFORCE_THIS s.pel.data[red].red, 8, info.red_shift, info.red_mask,
                      BX_GEFORCE_THIS s.pel.data[green].green, 8, info.green_shift, info.green_mask,
                      BX_GEFORCE_THIS s.pel.data[blue].blue, 8, info.blue_shift, info.blue_mask);
                    if (info.is_little_endian) {
                      for (i=0; i<info.bpp; i+=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    } else {
                      for (i=info.bpp-8; i>-8; i-=8) {
                        *(tile_ptr2++) = colour >> i;
                      }
                    }
                  }
                  if (!BX_GEFORCE_THIS s.y_doublescan || (r & 1)) {
                    vid_ptr  += pitch;
                  }
                  tile_ptr += info.pitch;
                }
                draw_hardware_cursor(xc, yc, &info);
                bx_gui->graphics_tile_update_in_place(xc, yc, w, h);
                SET_TILE_UPDATED(BX_GEFORCE_THIS, xti, yti, 0);
              }
            }
          }
          break;
      }
    }
  }
  else {
    BX_PANIC(("cannot get svga tile info"));
  }
}

Bit8u bx_geforce_c::svga_read_crtc(Bit32u address, unsigned index)
{
  if (index <= GEFORCE_CRTC_MAX) {
    Bit8u value = BX_GEFORCE_THIS crtc.reg[index];
    BX_DEBUG(("crtc: index 0x%02x read 0x%02x", index, value));
    return value;
  }
  else
    BX_PANIC(("crtc: unknown index 0x%02x read", index));

  return 0xff;
}

void bx_geforce_c::svga_write_crtc(Bit32u address, unsigned index, Bit8u value)
{
  if (index == 0x40) {
    if (BX_GEFORCE_THIS crtc.reg[index] != value)
      BX_DEBUG(("crtc: index 0x%02x write 0x%02x [no duplicates]", index, (unsigned)value));
  } else
    BX_DEBUG(("crtc: index 0x%02x write 0x%02x", index, (unsigned)value));

  bool update_cursor_addr = false;

  if (index == 0x1c) {
    if (!(BX_GEFORCE_THIS crtc.reg[index] & 0x80) && (value & 0x80) != 0) {
      // Without clearing this register, Windows 95 hangs after reboot
      BX_GEFORCE_THIS crtc_intr_en = 0x00000000;
      update_irq_level();
    }
  } else if (index == 0x1d || index == 0x1e)
    BX_GEFORCE_THIS bank_base[index - 0x1d] = value * 0x8000;
  else if (index == 0x2f || index == 0x30 || index == 0x31)
    update_cursor_addr = true;
  else if (index == 0x37 || index == 0x3f || index == 0x51) {
    bool scl = value & 0x20;
    bool sda = value & 0x10;
    if (index == 0x3f) {
      BX_GEFORCE_THIS ddc.write(scl, sda);
      BX_GEFORCE_THIS crtc.reg[0x3e] = BX_GEFORCE_THIS ddc.read() & 0x0c;
    } else {
      BX_GEFORCE_THIS crtc.reg[index - 1] = sda << 3 | scl << 2;
    }
  } else if (index == 0x58) {
    // Combined with 0x57, this register makes pair which allows
    //   to access 16 bytes of head-specific variables.
    // Until visible side effects appear, however, it is better to
    //   just disable writes to it which makes reads to return zeroes.
    return;
  }

  if (index <= GEFORCE_CRTC_MAX) {
    BX_GEFORCE_THIS crtc.reg[index] = value;
  }
  else
    BX_PANIC(("crtc: unknown index 0x%02x write", index));

  if (update_cursor_addr) {
    bool prev_enabled = BX_GEFORCE_THIS hw_cursor.enabled;
    BX_GEFORCE_THIS hw_cursor.enabled =
      (BX_GEFORCE_THIS crtc.reg[0x31] & 0x01) ||
      (BX_GEFORCE_THIS crtc_cursor_config & 0x00000001);
    BX_GEFORCE_THIS hw_cursor.vram =
      (BX_GEFORCE_THIS crtc.reg[0x30] & 0x80) ||
      (BX_GEFORCE_THIS crtc_cursor_config & 0x00000100) ||
      (BX_GEFORCE_THIS card_type >= 0x40);
    BX_GEFORCE_THIS hw_cursor.offset =
      (BX_GEFORCE_THIS crtc.reg[0x31] >> 2 << 11) |
      (BX_GEFORCE_THIS crtc.reg[0x30] & 0x7F) << 17 |
       BX_GEFORCE_THIS crtc.reg[0x2f] << 24;
    BX_GEFORCE_THIS hw_cursor.offset += BX_GEFORCE_THIS crtc_cursor_offset;
    if (prev_enabled != BX_GEFORCE_THIS hw_cursor.enabled) {
      BX_GEFORCE_THIS redraw_area_nd(BX_GEFORCE_THIS hw_cursor.x, BX_GEFORCE_THIS hw_cursor.y,
        BX_GEFORCE_THIS hw_cursor.size, BX_GEFORCE_THIS hw_cursor.size);
    }
  }
}

Bit8u bx_geforce_c::register_read8(Bit32u address)
{
  Bit8u value;
  if (address >= 0x1800 && address < 0x1900) {
    value = BX_GEFORCE_THIS pci_conf[address - 0x1800];
  } else if (address >= 0x300000 && address < 0x310000) {
    if (BX_GEFORCE_THIS pci_conf[0x50] == 0x00)
      value = BX_GEFORCE_THIS pci_rom[address - 0x300000];
    else
      value = 0x00;
  } else if ((address >= 0xc0300 && address < 0xc0400) ||
             (address >= 0xc2300 && address < 0xc2400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset == 0x3c3 ||
        offset == 0x3c4 || offset == 0x3c5 ||
        offset == 0x3cc || offset == 0x3cf) {
      if (!head)
        value = SVGA_READ(offset, 1);
      else
        value = 0x00;
    } else {
      value = 0xFF;
      BX_PANIC(("Unknown register 0x%08x read", address));
    }
  } else if ((address >= 0x601300 && address < 0x601400) ||
             (address >= 0x603300 && address < 0x603400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset == 0x3b4 || offset == 0x3b5 ||
        offset == 0x3c0 || offset == 0x3c1 ||
        offset == 0x3c2 || offset == 0x3d4 ||
        offset == 0x3d5 || offset == 0x3d8 ||
        offset == 0x3da) {
      if (!head)
        value = SVGA_READ(offset, 1);
      else
        value = 0x00;
    } else {
      value = 0xFF;
      BX_PANIC(("Unknown register 0x%08x read", address));
    }
  } else if ((address >= 0x681300 && address < 0x681400) ||
             (address >= 0x683300 && address < 0x683400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset >= 0x3c6 && offset <= 0x3c9) {
      if (!head)
        value = SVGA_READ(offset, 1);
      else
        value = 0x00;
    } else {
      value = 0xFF;
      BX_PANIC(("Unknown register 0x%08x read", address));
    }
  } else if (address >= 0x700000 && address < 0x800000) {
    value = BX_GEFORCE_THIS s.memory[(address - 0x700000) ^ BX_GEFORCE_THIS ramin_flip];
  } else {
    value = register_read32(address);
  }
  return value;
}

void bx_geforce_c::register_write8(Bit32u address, Bit8u value)
{
  if ((address >= 0xc0300 && address < 0xc0400) ||
      (address >= 0xc2300 && address < 0xc2400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset == 0x3c2 || offset == 0x3c3 ||
        offset == 0x3c4 || offset == 0x3c5 ||
        offset == 0x3ce || offset == 0x3cf) {
      if (!head)
        SVGA_WRITE(offset, value, 1);
    } else {
      BX_PANIC(("Unknown register 0x%08x write", address));
    }
  } else if ((address >= 0x601300 && address < 0x601400) ||
             (address >= 0x603300 && address < 0x603400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset == 0x3b4 || offset == 0x3b5 ||
        offset == 0x3c0 || offset == 0x3c1 ||
        offset == 0x3c2 || offset == 0x3d4 ||
        offset == 0x3d5 || offset == 0x3da) {
      if (!head)
        SVGA_WRITE(offset, value, 1);
    } else {
      BX_PANIC(("Unknown register 0x%08x write", address));
    }
  } else if ((address >= 0x681300 && address < 0x681400) ||
             (address >= 0x683300 && address < 0x683400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset >= 0x3c6 && offset <= 0x3c9) {
      if (!head)
        SVGA_WRITE(offset, value, 1);
    } else {
      BX_PANIC(("Unknown register 0x%08x write", address));
    }
  } else if (address >= 0x700000 && address < 0x800000) {
    BX_GEFORCE_THIS s.memory[(address - 0x700000) ^ BX_GEFORCE_THIS ramin_flip] = value;
  } else {
    register_write32(address, (register_read32(address) & ~0xFF) | value);
  }
}

void bx_geforce_c::register_write16(Bit32u address, Bit16u value)
{
  if ((address >= 0x601300 && address < 0x601400) ||
      (address >= 0x603300 && address < 0x603400)) {
    Bit32u head = (address >> 13) & 1;
    Bit32u offset = address & 0x00000fff;
    if (offset == 0x3b4 || offset == 0x3d4) {
      if (!head)
        SVGA_WRITE(offset, value, 2);
    } else {
      BX_PANIC(("Unknown register 0x%08x write", address));
    }
  } else {
    register_write32(address, (register_read32(address) & ~0xFFFF) | value);
  }
}

Bit8u bx_geforce_c::vram_read8(Bit32u address)
{
  return BX_GEFORCE_THIS s.memory[address];
}

Bit16u bx_geforce_c::vram_read16(Bit32u address)
{
#ifndef BX_LITTLE_ENDIAN
  return
    BX_GEFORCE_THIS s.memory[address + 0] << 0 |
    BX_GEFORCE_THIS s.memory[address + 1] << 8;
#else
  return *(Bit16u*)(BX_GEFORCE_THIS s.memory + address);
#endif
}

Bit32u bx_geforce_c::vram_read32(Bit32u address)
{
#ifndef BX_LITTLE_ENDIAN
  return
    BX_GEFORCE_THIS s.memory[address + 0] << 0 |
    BX_GEFORCE_THIS s.memory[address + 1] << 8 |
    BX_GEFORCE_THIS s.memory[address + 2] << 16 |
    BX_GEFORCE_THIS s.memory[address + 3] << 24;
#else
  return *(Bit32u*)(BX_GEFORCE_THIS s.memory + address);
#endif
}

Bit64u bx_geforce_c::vram_read64(Bit32u address)
{
#ifndef BX_LITTLE_ENDIAN
  return
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 0] << 0 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 1] << 8 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 2] << 16 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 3] << 24 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 4] << 32 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 5] << 40 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 6] << 48 |
    (Bit64u)BX_GEFORCE_THIS s.memory[address + 7] << 56;
#else
  return *(Bit64u*)(BX_GEFORCE_THIS s.memory + address);
#endif
}

void bx_geforce_c::vram_write8(Bit32u address, Bit8u value)
{
  BX_GEFORCE_THIS s.memory[address + 0] = value;
}

void bx_geforce_c::vram_write16(Bit32u address, Bit16u value)
{
#ifndef BX_LITTLE_ENDIAN
  BX_GEFORCE_THIS s.memory[address + 0] = (value >> 0) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 1] = (value >> 8) & 0xFF;
#else
  *(Bit16u*)(BX_GEFORCE_THIS s.memory + address) = value;
#endif
}

void bx_geforce_c::vram_write32(Bit32u address, Bit32u value)
{
#ifndef BX_LITTLE_ENDIAN
  BX_GEFORCE_THIS s.memory[address + 0] = (value >> 0) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 1] = (value >> 8) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 2] = (value >> 16) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 3] = (value >> 24) & 0xFF;
#else
  *(Bit32u*)(BX_GEFORCE_THIS s.memory + address) = value;
#endif
}

void bx_geforce_c::vram_write64(Bit32u address, Bit64u value)
{
#ifndef BX_LITTLE_ENDIAN
  BX_GEFORCE_THIS s.memory[address + 0] = (value >> 0) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 1] = (value >> 8) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 2] = (value >> 16) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 3] = (value >> 24) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 4] = (value >> 32) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 5] = (value >> 40) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 6] = (value >> 48) & 0xFF;
  BX_GEFORCE_THIS s.memory[address + 7] = (value >> 56) & 0xFF;
#else
  *(Bit64u*)(BX_GEFORCE_THIS s.memory + address) = value;
#endif
}

Bit8u bx_geforce_c::ramin_read8(Bit32u address)
{
  return vram_read8(address ^ BX_GEFORCE_THIS ramin_flip);
}

Bit16u bx_geforce_c::ramin_read16(Bit32u address)
{
  return vram_read16(address ^ BX_GEFORCE_THIS ramin_flip);
}

Bit32u bx_geforce_c::ramin_read32(Bit32u address)
{
  return vram_read32(address ^ BX_GEFORCE_THIS ramin_flip);
}

void bx_geforce_c::ramin_write8(Bit32u address, Bit8u value)
{
  vram_write8(address ^ BX_GEFORCE_THIS ramin_flip, value);
}

void bx_geforce_c::ramin_write32(Bit32u address, Bit32u value)
{
  vram_write32(address ^ BX_GEFORCE_THIS ramin_flip, value);
}

Bit8u bx_geforce_c::physical_read8(Bit32u address)
{
  Bit8u data;
  DEV_MEM_READ_PHYSICAL(address, 1, &data);
  return data;
}

Bit16u bx_geforce_c::physical_read16(Bit32u address)
{
  Bit8u data[2];
  DEV_MEM_READ_PHYSICAL(address, 2, data);
#ifndef BX_LITTLE_ENDIAN
  return data[0] << 0 | data[1] << 8;
#else
  return *(Bit16u*)data;
#endif
}

Bit32u bx_geforce_c::physical_read32(Bit32u address)
{
  Bit8u data[4];
  DEV_MEM_READ_PHYSICAL(address, 4, data);
#ifndef BX_LITTLE_ENDIAN
  return data[0] << 0 | data[1] << 8 | data[2] << 16 | data[3] << 24;
#else
  return *(Bit32u*)data;
#endif
}

Bit64u bx_geforce_c::physical_read64(Bit32u address)
{
  Bit8u data[8];
  DEV_MEM_READ_PHYSICAL(address, 8, data);
#ifndef BX_LITTLE_ENDIAN
  return (Bit64u)data[0] << 0 | (Bit64u)data[1] << 8 | (Bit64u)data[2] << 16 |
    (Bit64u)data[3] << 24 | (Bit64u)data[4] << 32 | (Bit64u)data[5] << 40 |
    (Bit64u)data[6] << 48 | (Bit64u)data[7] << 56;
#else
  return *(Bit64u*)data;
#endif
}

void bx_geforce_c::physical_write8(Bit32u address, Bit8u value)
{
  DEV_MEM_WRITE_PHYSICAL(address, 1, &value);
}

void bx_geforce_c::physical_write16(Bit32u address, Bit16u value)
{
#ifndef BX_LITTLE_ENDIAN
  Bit8u data[2];
  data[0] = (value >> 0) & 0xFF;
  data[1] = (value >> 8) & 0xFF;
#else
  Bit8u *data = (Bit8u *)(&value);
#endif
  DEV_MEM_WRITE_PHYSICAL(address, 2, data);
}

void bx_geforce_c::physical_write32(Bit32u address, Bit32u value)
{
#ifndef BX_LITTLE_ENDIAN
  Bit8u data[4];
  data[0] = (value >> 0) & 0xFF;
  data[1] = (value >> 8) & 0xFF;
  data[2] = (value >> 16) & 0xFF;
  data[3] = (value >> 24) & 0xFF;
#else
  Bit8u *data = (Bit8u *)(&value);
#endif
  DEV_MEM_WRITE_PHYSICAL(address, 4, data);
}

void bx_geforce_c::physical_write64(Bit32u address, Bit64u value)
{
#ifndef BX_LITTLE_ENDIAN
  Bit8u data[8];
  data[0] = (value >> 0) & 0xFF;
  data[1] = (value >> 8) & 0xFF;
  data[2] = (value >> 16) & 0xFF;
  data[3] = (value >> 24) & 0xFF;
  data[4] = (value >> 32) & 0xFF;
  data[5] = (value >> 40) & 0xFF;
  data[6] = (value >> 48) & 0xFF;
  data[7] = (value >> 56) & 0xFF;
#else
  Bit8u *data = (Bit8u *)(&value);
#endif
  DEV_MEM_WRITE_PHYSICAL(address, 8, data);
}

Bit32u bx_geforce_c::dma_pt_lookup(Bit32u object, Bit32u address)
{
  Bit32u address_adj = address + (ramin_read32(object) >> 20);
  Bit32u page_offset = address_adj & 0xFFF;
  Bit32u page_index = address_adj >> 12;
  Bit32u page = ramin_read32(object + 8 + page_index * 4) & 0xFFFFF000;
  return page | page_offset;
}

Bit32u bx_geforce_c::dma_lin_lookup(Bit32u object, Bit32u address)
{
  Bit32u adjust = ramin_read32(object) >> 20;
  Bit32u base = ramin_read32(object + 8) & 0xFFFFF000;
  return base + adjust + address;
}

Bit8u bx_geforce_c::dma_read8(Bit32u object, Bit32u address)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    return physical_read8(addr_abs);
  else
    return vram_read8(addr_abs & BX_GEFORCE_THIS memsize_mask);
}

Bit16u bx_geforce_c::dma_read16(Bit32u object, Bit32u address)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    return physical_read16(addr_abs);
  else
    return vram_read16(addr_abs & BX_GEFORCE_THIS memsize_mask);
}

Bit32u bx_geforce_c::dma_read32(Bit32u object, Bit32u address)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    return physical_read32(addr_abs);
  else
    return vram_read32(addr_abs & BX_GEFORCE_THIS memsize_mask);
}

Bit64u bx_geforce_c::dma_read64(Bit32u object, Bit32u address)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    return physical_read64(addr_abs);
  else
    return vram_read64(addr_abs & BX_GEFORCE_THIS memsize_mask);
}

void bx_geforce_c::dma_write8(Bit32u object, Bit32u address, Bit8u value)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    physical_write8(addr_abs, value);
  else
    vram_write8(addr_abs, value);
}

void bx_geforce_c::dma_write16(Bit32u object, Bit32u address, Bit16u value)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    physical_write16(addr_abs, value);
  else
    vram_write16(addr_abs, value);
}

void bx_geforce_c::dma_write32(Bit32u object, Bit32u address, Bit32u value)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    physical_write32(addr_abs, value);
  else
    vram_write32(addr_abs, value);
}

void bx_geforce_c::dma_write64(Bit32u object, Bit32u address, Bit64u value)
{
  Bit32u flags = ramin_read32(object);
  Bit32u addr_abs;
  if (flags & 0x00002000)
    addr_abs = dma_lin_lookup(object, address);
  else
    addr_abs = dma_pt_lookup(object, address);
  if (flags & 0x00020000)
    physical_write64(addr_abs, value);
  else
    vram_write64(addr_abs, value);
}

void bx_geforce_c::dma_copy(Bit32u dst_obj, Bit32u dst_addr,
  Bit32u src_obj, Bit32u src_addr, Bit32u byte_count)
{
  Bit32u dst_flags = ramin_read32(dst_obj);
  Bit32u src_flags = ramin_read32(src_obj);
  Bit8u buffer[0x1000];
  Bit32u bytes_left = byte_count;
  while (bytes_left) {
    Bit32u dst_addr_abs;
    Bit32u src_addr_abs;
    if (dst_flags & 0x00002000)
      dst_addr_abs = dma_lin_lookup(dst_obj, dst_addr);
    else
      dst_addr_abs = dma_pt_lookup(dst_obj, dst_addr);
    if (src_flags & 0x00002000)
      src_addr_abs = dma_lin_lookup(src_obj, src_addr);
    else
      src_addr_abs = dma_pt_lookup(src_obj, src_addr);
    Bit32u chunk_bytes = BX_MIN(bytes_left, BX_MIN(
      0x1000 - (dst_addr_abs & 0xFFF),
      0x1000 - (src_addr_abs & 0xFFF)));
    if (src_flags & 0x00020000)
      DEV_MEM_READ_PHYSICAL(src_addr_abs, chunk_bytes, buffer);
    else
      memcpy(buffer, BX_GEFORCE_THIS s.memory + (src_addr_abs & BX_GEFORCE_THIS memsize_mask), chunk_bytes);
    if (dst_flags & 0x00020000)
      DEV_MEM_WRITE_PHYSICAL(dst_addr_abs, chunk_bytes, buffer);
    else
      memcpy(BX_GEFORCE_THIS s.memory + (dst_addr_abs & BX_GEFORCE_THIS memsize_mask), buffer, chunk_bytes);
    dst_addr += chunk_bytes;
    src_addr += chunk_bytes;
    bytes_left -= chunk_bytes;
  }
}

Bit32u bx_geforce_c::ramfc_address(Bit32u chid, Bit32u offset)
{
  Bit32u ramfc;
  if (BX_GEFORCE_THIS card_type < 0x40)
    ramfc = (BX_GEFORCE_THIS fifo_ramfc & 0xFFF) << 8;
  else
    ramfc = (BX_GEFORCE_THIS fifo_ramfc & 0xFFF) << 16;
  Bit32u ramfc_ch_size;
  if (BX_GEFORCE_THIS card_type < 0x20)
    ramfc_ch_size = 0x20;
  else if (BX_GEFORCE_THIS card_type < 0x40)
    ramfc_ch_size = 0x40;
  else
    ramfc_ch_size = 0x80;
  return ramfc + chid * ramfc_ch_size + offset;
}

void bx_geforce_c::ramfc_write32(Bit32u chid, Bit32u offset, Bit32u value)
{
  ramin_write32(ramfc_address(chid, offset), value);
}

Bit32u bx_geforce_c::ramfc_read32(Bit32u chid, Bit32u offset)
{
  return ramin_read32(ramfc_address(chid, offset));
}

void bx_geforce_c::ramht_lookup(Bit32u handle, Bit32u chid, Bit32u* object, Bit8u* engine)
{
  Bit32u ramht_addr = (BX_GEFORCE_THIS fifo_ramht & 0xFFF) << 8;
  // RAMHT size field: 0 = 4K, 1 = 8K, 2 = 16K, 3 = 32K
  Bit32u ramht_bits = ((BX_GEFORCE_THIS fifo_ramht >> 16) & 0x3) + 9;
  Bit32u ramht_size = 1 << ramht_bits << 3;

  Bit32u hash = 0;
  Bit32u x = handle;
  while (x) {
    hash ^= (x & ((1 << ramht_bits) - 1));
    x >>= ramht_bits;
  }
  hash ^= (chid & 0xF) << (ramht_bits - 4);
  hash = hash << 3;

  Bit32u it = hash;
  Bit32u steps = 1; // for debugging
  do {
    if (ramin_read32(ramht_addr + it) == handle) {
      Bit32u context = ramin_read32(ramht_addr + it + 4);
      Bit32u ctx_chid;
      if (BX_GEFORCE_THIS card_type < 0x40)
        ctx_chid = (context >> 24) & 0x1F;
      else
        ctx_chid = (context >> 23) & 0x1F;
      if (chid == ctx_chid) {
        BX_DEBUG(("ramht_lookup: 0x%08x -> 0x%08x, steps: %d", handle, context, steps));
        if (object) {
          if (BX_GEFORCE_THIS card_type < 0x40)
            *object = (context & 0xFFFF) << 4;
          else
            *object = (context & 0xFFFFF) << 4;
        }
        if (engine) {
          if (BX_GEFORCE_THIS card_type < 0x40)
            *engine = (context >> 16) & 0xFF;
          else
            *engine = (context >> 20) & 0x7;
        }
        return;
      }
    }
    steps++;
    it += 8;
    if (it >= ramht_size)
      it = 0;
  } while (it != hash);

  BX_PANIC(("ramht_lookup failed for 0x%08x", handle));
}

Bit32u color_565_to_888(Bit16u value)
{
  Bit8u r, g, b;
  EXTRACT_565_TO_888(value, r, g, b);
  return r << 16 | g << 8 | b;
}

Bit16u color_888_to_565(Bit32u value)
{
  return (((value >> 19) & 0x1F) << 11) | (((value >> 10) & 0x3F) << 5) | ((value >> 3) & 0x1F);
}


Bit32u bx_geforce_c::get_pixel(Bit32u obj, Bit32u ofs, Bit32u x, Bit32u cb)
{
  Bit32u result;
  if (cb == 1)
    result = dma_read8(obj, ofs + x);
  else if (cb == 2)
    result = dma_read16(obj, ofs + x * 2);
  else
    result = dma_read32(obj, ofs + x * 4);
  return result;
}

void bx_geforce_c::put_pixel(gf_channel* ch, Bit32u ofs, Bit32u x, Bit32u value)
{
  if (ch->s2d_color_bytes == 1)
    dma_write8(ch->s2d_img_dst, ofs + x, value);
  else if (ch->s2d_color_bytes == 2)
    dma_write16(ch->s2d_img_dst, ofs + x * 2, value);
  else if (ch->s2d_color_fmt == 6)
    dma_write32(ch->s2d_img_dst, ofs + x * 4, value & 0x00FFFFFF);
  else
    dma_write32(ch->s2d_img_dst, ofs + x * 4, value);
}

void bx_geforce_c::put_pixel_swzs(gf_channel* ch, Bit32u ofs, Bit32u value)
{
  if (ch->swzs_color_bytes == 1)
    dma_write8(ch->swzs_img_obj, ofs, value);
  else if (ch->swzs_color_bytes == 2)
    dma_write16(ch->swzs_img_obj, ofs, value);
  else
    dma_write32(ch->swzs_img_obj, ofs, value);
}

void bx_geforce_c::pixel_operation(gf_channel* ch, Bit32u op,
  Bit32u* dstcolor, const Bit32u* srccolor, Bit32u cb, Bit32u px, Bit32u py)
{
  if (op == 1) {
    Bit8u rop = ch->rop;
    if (BX_GEFORCE_THIS rop_flags[rop]) {
      Bit32u i;
      if (ch->patt_type_color || ch->patt_shape == 0)
        i = py % 8 * 8 + px % 8;
      else if (ch->patt_shape == 1)
        i = px % 64;
      else // patt_shape == 2
        i = py % 64;
      Bit32u patt_color;
      if (ch->patt_type_color)
        patt_color = ch->patt_data_color[i];
      else
        patt_color = ch->patt_data_mono[i] ? ch->patt_fg_color : ch->patt_bg_color;
      bx_ternary_rop(rop, (Bit8u*)dstcolor, (Bit8u*)srccolor, (Bit8u*)&patt_color, cb);
    } else {
      BX_GEFORCE_THIS rop_handler[rop]((Bit8u*)dstcolor, (Bit8u*)srccolor, 0, 0, cb, 1);
    }
  } else if (op == 5) {
    if (cb == 4) {
      if (*srccolor) {
        Bit8u sb = *srccolor;
        Bit8u sg = *srccolor >> 8;
        Bit8u sr = *srccolor >> 16;
        Bit8u sa = *srccolor >> 24;
        Bit32u beta = ch->beta;
        if (beta != 0xFFFFFFFF) {
          Bit8u bb = beta;
          Bit8u bg = beta >> 8;
          Bit8u br = beta >> 16;
          Bit8u ba = beta >> 24;
          sb = sb * bb / 0xFF;
          sg = sg * bg / 0xFF;
          sr = sr * br / 0xFF;
          sa = sa * ba / 0xFF;
        }
        Bit8u db = *dstcolor;
        Bit8u dg = *dstcolor >> 8;
        Bit8u dr = *dstcolor >> 16;
        Bit8u da = *dstcolor >> 24;
        Bit8u isa = 0xFF - sa;
        Bit8u b = alpha_wrap(db * isa / 0xFF + sb);
        Bit8u g = alpha_wrap(dg * isa / 0xFF + sg);
        Bit8u r = alpha_wrap(dr * isa / 0xFF + sr);
        Bit8u a = alpha_wrap(da * isa / 0xFF + sa);
        *dstcolor = b << 0 | g << 8 | r << 16 | a << 24;
      }
    } else {
      Bit32u beta = ch->beta;
      Bit8u bb = beta;
      Bit8u bg = beta >> 8;
      Bit8u br = beta >> 16;
      Bit8u iba = 0xFF - (beta >> 24);
      Bit8u sb = *srccolor & 0x1F;
      Bit8u sg = (*srccolor >> 5) & 0x3F;
      Bit8u sr = (*srccolor >> 11) & 0x1F;
      Bit8u db = *dstcolor & 0x1F;
      Bit8u dg = (*dstcolor >> 5) & 0x3F;
      Bit8u dr = (*dstcolor >> 11) & 0x1F;
      Bit8u b = (db * iba + sb * bb) / 0xFF;
      Bit8u g = (dg * iba + sg * bg) / 0xFF;
      Bit8u r = (dr * iba + sr * br) / 0xFF;
      *dstcolor = b << 0 | g << 5 | r << 11;
    }
  } else {
    *dstcolor = *srccolor;
  }
}

void bx_geforce_c::gdi_fillrect(gf_channel* ch, bool clipped)
{
  Bit16s x0;
  Bit16s y0;
  Bit16u width;
  Bit16u height;
  if (clipped) {
    Bit16s clip_x0 = ch->gdi_clip_yx0 & 0xFFFF;
    Bit16s clip_y0 = ch->gdi_clip_yx0 >> 16;
    Bit16s clip_x1 = ch->gdi_clip_yx1 & 0xFFFF;
    Bit16s clip_y1 = ch->gdi_clip_yx1 >> 16;
    Bit16s rect_x0 = ch->gdi_rect_yx0 & 0xFFFF;
    Bit16s rect_y0 = ch->gdi_rect_yx0 >> 16;
    Bit16s rect_x1 = ch->gdi_rect_yx1 & 0xFFFF;
    Bit16s rect_y1 = ch->gdi_rect_yx1 >> 16;
    x0 = clip_x0 > rect_x0 ? clip_x0 : rect_x0;
    y0 = clip_y0 > rect_y0 ? clip_y0 : rect_y0;
    Bit16s x1 = clip_x1 < rect_x1 ? clip_x1 : rect_x1;
    Bit16s y1 = clip_y1 < rect_y1 ? clip_y1 : rect_y1;
    if (x1 <= x0 || y1 <= y0)
      return;
    width = x1 - x0;
    height = y1 - y0;
  } else {
    x0 = ch->gdi_rect_xy >> 16;
    y0 = ch->gdi_rect_xy & 0xFFFF;
    width = ch->gdi_rect_wh >> 16;
    height = ch->gdi_rect_wh & 0xFFFF;
  }
  Bit32u pitch = ch->s2d_pitch_dst;
  Bit32u srccolor = ch->gdi_rect_color;
  Bit32u draw_offset = ch->s2d_ofs_dst + y0 * pitch + x0 * ch->s2d_color_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
    BX_GEFORCE_THIS disp_offset;
  for (Bit16u y = 0; y < height; y++) {
    for (Bit16u x = 0; x < width; x++) {
      Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
        draw_offset, x, ch->s2d_color_bytes);
      pixel_operation(ch, ch->gdi_operation,
        &dstcolor, &srccolor, ch->s2d_color_bytes, x0 + x, y0 + y);
      put_pixel(ch, draw_offset, x, dstcolor);
    }
    draw_offset += pitch;
  }
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, width, height);
}

void bx_geforce_c::gdi_blit(gf_channel* ch, Bit32u type)
{
  Bit16s dx = ch->gdi_image_xy & 0xFFFF;
  Bit16s dy = ch->gdi_image_xy >> 16;
  Bit16s clipx0 = (ch->gdi_clip_yx0 & 0xFFFF) - dx;
  Bit16s clipy0 = (ch->gdi_clip_yx0 >> 16) - dy;
  Bit16s clipx1 = (ch->gdi_clip_yx1 & 0xFFFF) - dx;
  Bit16s clipy1 = (ch->gdi_clip_yx1 >> 16) - dy;
  Bit32u swidth = ch->gdi_image_swh & 0xFFFF;
  Bit32u dwidth = type ? ch->gdi_image_dwh & 0xFFFF : swidth;
  Bit32u height = ch->gdi_image_swh >> 16;
  Bit32u pitch = ch->s2d_pitch_dst;
  Bit32u bg_color = ch->gdi_bg_color;
  Bit32u fg_color = ch->gdi_fg_color;
  if (ch->s2d_color_bytes == 4 && ch->gdi_color_fmt != 3) {
    bg_color = color_565_to_888(bg_color);
    fg_color = color_565_to_888(fg_color);
  }
  Bit32u draw_offset = ch->s2d_ofs_dst +
    dy * pitch + dx * ch->s2d_color_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
    BX_GEFORCE_THIS disp_offset;
  Bit32u bit_index = 0;
  for (Bit16u y = 0; y < height; y++) {
    for (Bit16u x = 0; x < dwidth; x++) {
      if (x >= clipx0 && x < clipx1 && y >= clipy0 && y < clipy1) {
        Bit32u word_offset = bit_index / 32;
        Bit32u bit_offset = bit_index % 32;
        if (ch->gdi_mono_fmt == 1)
          bit_offset ^= 7;
        bool pixel = (ch->gdi_words[word_offset] >> bit_offset) & 1;
        if (type || (!type && pixel)) {
          Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
            draw_offset, x, ch->s2d_color_bytes);
          Bit32u srccolor = pixel ? fg_color : bg_color;
          pixel_operation(ch, ch->gdi_operation,
            &dstcolor, &srccolor, ch->s2d_color_bytes, dx + x, dy + y);
          put_pixel(ch, draw_offset, x, dstcolor);
        }
      }
      bit_index++;
    }
    bit_index += swidth - dwidth;
    draw_offset += pitch;
  }
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, dwidth, height);
}

void bx_geforce_c::lin(gf_channel* ch)
{
  Bit32s x0 = ch->lin_x0;
  Bit32s y0 = ch->lin_y0;
  Bit32s x1 = ch->lin_x1;
  Bit32s y1 = ch->lin_y1;
  if ((x0 < -0x8000) || (x0 > 0x7fff) || (y0 < -0x8000) || (y0 > 0x7fff) ||
      (x1 < -0x8000) || (x1 > 0x7fff) || (y1 < -0x8000) || (y1 > 0x7fff)) {
    BX_GEFORCE_THIS graph_intr |= 0x00100000; // ERROR
    update_irq_level();
    BX_GEFORCE_THIS graph_nstatus |= 0x04000000;
    BX_GEFORCE_THIS graph_nsource |= 0x00000008; // RANGE_EXCEPTION
    BX_GEFORCE_THIS graph_fifo = 0;
    return;
  }
  Bit32u srccolor = ch->lin_color;
  Bit32s clipx0 = ch->clip_x;
  Bit32s clipy0 = ch->clip_y;
  Bit32s clipx1 = clipx0 + (Bit32s)ch->clip_width;
  Bit32s clipy1 = clipy0 + (Bit32s)ch->clip_height;
  Bit32s dx = abs(x1 - x0);
  Bit32s incx = x0 < x1 ? 1 : -1;
  Bit32s dy = -abs(y1 - y0);
  Bit32s incy = y0 < y1 ? 1 : -1;
  Bit32s error = dx + dy;
  Bit32s x = x0;
  Bit32s y = y0;
  for (;;) {
    if (x >= clipx0 && x < clipx1 &&
        y >= clipy0 && y < clipy1 &&
        (x != x1 || y != y1)) {
      Bit32u draw_offset = ch->s2d_ofs_dst + y * ch->s2d_pitch_dst;
      Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
        draw_offset, x, ch->s2d_color_bytes);
      pixel_operation(ch, ch->lin_operation,
        &dstcolor, &srccolor, ch->s2d_color_bytes, x, y);
      put_pixel(ch, draw_offset, x, dstcolor);
    }
    Bit32s e2 = error * 2;
    if (e2 >= dy) {
      if (x == x1)
        break;
      error += dy;
      x += incx;
    }
    if (e2 <= dx) {
      if (y == y1)
        break;
      error += dx;
      y += incy;
    }
  }
  Bit32s xmin = BX_MIN(x0, x1);
  Bit32s ymin = BX_MIN(y0, y1);
  Bit32s xmax = BX_MAX(x0, x1);
  Bit32s ymax = BX_MAX(y0, y1);
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst,
    ch->s2d_ofs_dst + ymin * ch->s2d_pitch_dst +
    xmin * ch->s2d_color_bytes) - BX_GEFORCE_THIS disp_offset;
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, xmax - xmin + 1, ymax - ymin + 1);
}

void bx_geforce_c::rect(gf_channel* ch)
{
  Bit32s x0 = (Bit16s)ch->rect_yx;
  Bit32s y0 = (Bit16s)(ch->rect_yx >> 16);
  Bit32u width = ch->rect_hw & 0xFFFF;
  Bit32u height = ch->rect_hw >> 16;
  Bit32u srccolor = ch->rect_color;
  Bit32u draw_offset = ch->s2d_ofs_dst +
    y0 * ch->s2d_pitch_dst + x0 * ch->s2d_color_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
    BX_GEFORCE_THIS disp_offset;
  for (Bit32u y = 0; y < height; y++) {
    for (Bit32u x = 0; x < width; x++) {
      Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
        draw_offset, x, ch->s2d_color_bytes);
      pixel_operation(ch, ch->rect_operation,
        &dstcolor, &srccolor, ch->s2d_color_bytes, x0 + x, y0 + y);
      put_pixel(ch, draw_offset, x, dstcolor);
    }
    draw_offset += ch->s2d_pitch_dst;
  }
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, width, height);
}

void bx_geforce_c::ifc(gf_channel* ch, Bit32u word)
{
  Bit32u chromacolor;
  bool chroma_enabled = false;
  if (ch->ifc_color_key_enable) {
    if (ch->ifc_color_bytes == 4) {
      chromacolor = ch->chroma_color & 0x00FFFFFF;
      chroma_enabled = ch->chroma_color & 0xFF000000;
    } else if (ch->ifc_color_bytes == 2) {
      chromacolor = ch->chroma_color & 0x0000FFFF;
      chroma_enabled = ch->chroma_color & 0xFFFF0000;
    } else {
      chromacolor = ch->chroma_color & 0x000000FF;
      chroma_enabled = ch->chroma_color & 0xFFFFFF00;
    }
  }
  for (Bit32u i = 0; i < ch->ifc_pixels_per_word; i++) {
    if (ch->ifc_x >= ch->ifc_clip_x0 && ch->ifc_x < ch->ifc_clip_x1 &&
        ch->ifc_y >= ch->ifc_clip_y0 && ch->ifc_y < ch->ifc_clip_y1) {
      Bit32u srccolor;
      if (ch->ifc_color_bytes == 4)
        srccolor = word;
      else if (ch->ifc_color_bytes == 2)
        srccolor = i == 0 ? word & 0xffff : word >> 16;
      else
        srccolor = (word >> (i * 8)) & 0xff;
      if (!chroma_enabled || srccolor != chromacolor) {
        Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
          ch->ifc_draw_offset, ch->ifc_x, ch->s2d_color_bytes);
        if (ch->ifc_color_bytes == 4 &&
            ch->s2d_color_bytes == 2)
          dstcolor = color_565_to_888(dstcolor);
        pixel_operation(ch, ch->ifc_operation, &dstcolor, &srccolor,
          ch->ifc_color_bytes, ch->ifc_ofs_x + ch->ifc_x, ch->ifc_ofs_y + ch->ifc_y);
        if (ch->ifc_color_bytes == 4 &&
            ch->s2d_color_bytes == 2)
          dstcolor = color_888_to_565(dstcolor);
        put_pixel(ch, ch->ifc_draw_offset, ch->ifc_x, dstcolor);
      }
    }
    ch->ifc_x++;
    if (ch->ifc_x >= ch->ifc_src_width) {
      BX_GEFORCE_THIS redraw_area_nd(ch->ifc_redraw_offset, ch->ifc_dst_width, 1);
      ch->ifc_draw_offset += ch->s2d_pitch_dst;
      ch->ifc_redraw_offset += ch->s2d_pitch_dst;
      ch->ifc_x = 0;
      ch->ifc_y++;
    }
  }
}

void bx_geforce_c::iifc(gf_channel* ch)
{
  Bit16s dx = ch->iifc_yx & 0xFFFF;
  Bit16s dy = ch->iifc_yx >> 16;
  Bit16s clipx0 = ch->clip_x - dx;
  Bit16s clipy0 = ch->clip_y - dy;
  Bit16s clipx1 = clipx0 + ch->clip_width;
  Bit16s clipy1 = clipy0 + ch->clip_height;
  Bit32u swidth = ch->iifc_shw & 0xFFFF;
  Bit32u dwidth = ch->iifc_dhw & 0xFFFF;
  Bit32u height = ch->iifc_dhw >> 16;
  Bit32u pitch = ch->s2d_pitch_dst;
  Bit32u draw_offset = ch->s2d_ofs_dst +
    dy * pitch + dx * ch->s2d_color_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
    BX_GEFORCE_THIS disp_offset;
  Bit32u symbol_index = 0;
  for (Bit16u y = 0; y < height; y++) {
    for (Bit16u x = 0; x < dwidth; x++) {
      if (x >= clipx0 && x < clipx1 && y >= clipy0 && y < clipy1) {
        Bit8u symbol;
        if (ch->iifc_bpp4) {
          Bit32u word_offset = symbol_index / 8;
          Bit32u symbol_offset = (symbol_index % 8 ^ 1) * 4;
          symbol = ch->iifc_words[word_offset] >> symbol_offset & 0xF;
        } else {
          Bit32u word_offset = symbol_index / 4;
          Bit32u symbol_offset = symbol_index % 4 * 8;
          symbol = ch->iifc_words[word_offset] >> symbol_offset & 0xFF;
        }
        Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
          draw_offset, x, ch->s2d_color_bytes);
        if (ch->iifc_color_bytes == 4) {
          Bit32u srccolor = dma_read32(ch->iifc_palette,
            ch->iifc_palette_ofs + symbol * 4);
          if (ch->s2d_color_bytes == 2)
            dstcolor = color_565_to_888(dstcolor);
          pixel_operation(ch, ch->iifc_operation,
            &dstcolor, &srccolor, 4, dx + x, dy + y);
          if (ch->s2d_color_bytes == 2)
            dstcolor = color_888_to_565(dstcolor);
        } else if (ch->iifc_color_bytes == 2) {
          Bit32u srccolor = dma_read16(ch->iifc_palette,
            ch->iifc_palette_ofs + symbol * 2);
          pixel_operation(ch, ch->iifc_operation,
            &dstcolor, &srccolor, 2, dx + x, dy + y);
        }
        put_pixel(ch, draw_offset, x, dstcolor);
      }
      symbol_index++;
    }
    symbol_index += swidth - dwidth;
    draw_offset += pitch;
  }
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, dwidth, height);
}

void bx_geforce_c::sifc(gf_channel* ch)
{
  if (ch->sifc_dxds == 0 || ch->sifc_dydt == 0) {
    BX_ERROR(("SIFC: scale factor 0, ignored"));
    return;
  }
  Bit16u dx = ch->sifc_clip_yx & 0xFFFF;
  Bit16u dy = ch->sifc_clip_yx >> 16;
  Bit32u dsdx = (Bit32u)(BX_CONST64(1099511627776) / ch->sifc_dxds);
  Bit32u dtdy = (Bit32u)(BX_CONST64(1099511627776) / ch->sifc_dydt);
  Bit32u swidth = ch->sifc_shw & 0xFFFF;
  Bit32u dwidth = ch->sifc_clip_hw & 0xFFFF;
  Bit32u height = ch->sifc_clip_hw >> 16;
  Bit32u pitch = ch->s2d_pitch_dst;
  Bit32u draw_offset = ch->s2d_ofs_dst + dy * pitch + dx * ch->s2d_color_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
    BX_GEFORCE_THIS disp_offset;
  Bit32s sx0 = ((ch->sifc_syx & 0xFFFF) << 16) - (dx << 20) - 0x80000;
  Bit32s sy = (ch->sifc_syx & 0xFFFF0000) - (dy << 20) - 0x80000;
  if (sx0 < 0)
    sx0 = 0;
  if (sy < 0)
    sy = 0;
  Bit32u symbol_offset_y = 0;
  for (Bit16u y = 0; y < height; y++) {
    Bit32u sx = sx0;
    for (Bit16u x = 0; x < dwidth; x++) {
      Bit32u dstcolor = get_pixel(ch->s2d_img_dst, draw_offset, x, ch->s2d_color_bytes);
      Bit32u srccolor;
      Bit32u symbol_offset = symbol_offset_y + (sx >> 20);
      if (ch->sifc_color_bytes == 4) {
        srccolor = ch->sifc_words[symbol_offset];
      } else if (ch->sifc_color_bytes == 2) {
        Bit16u *sifc_words16 = (Bit16u*)ch->sifc_words;
        srccolor = sifc_words16[symbol_offset];
      } else {
        Bit8u *sifc_words8 = (Bit8u*)ch->sifc_words;
        srccolor = sifc_words8[symbol_offset];
      }
      if (ch->sifc_color_bytes == 4 &&
          ch->s2d_color_bytes == 2)
        dstcolor = color_565_to_888(dstcolor);
      pixel_operation(ch, ch->sifc_operation,
        &dstcolor, &srccolor, ch->sifc_color_bytes, dx + x, dy + y);
      if (ch->sifc_color_bytes == 4 &&
          ch->s2d_color_bytes == 2)
        dstcolor = color_888_to_565(dstcolor);
      put_pixel(ch, draw_offset, x, dstcolor);
      sx += dsdx;
    }
    sy += dtdy;
    symbol_offset_y = (sy >> 20) * swidth;
    draw_offset += pitch;
  }
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, dwidth, height);
}

void bx_geforce_c::copyarea(gf_channel* ch)
{
  Bit16u sx = ch->blit_syx & 0xFFFF;
  Bit16u sy = ch->blit_syx >> 16;
  Bit16u dx = ch->blit_dyx & 0xFFFF;
  Bit16u dy = ch->blit_dyx >> 16;
  Bit16u width = ch->blit_hw & 0xFFFF;
  Bit16u height = ch->blit_hw >> 16;
  Bit32u spitch = ch->s2d_pitch_src;
  Bit32u dpitch = ch->s2d_pitch_dst;
  Bit32u src_offset = ch->s2d_ofs_src;
  Bit32u draw_offset = ch->s2d_ofs_dst;
  bool xdir = dx > sx;
  bool ydir = dy > sy;
  src_offset += (sy + ydir * (height - 1)) * spitch + sx * ch->s2d_color_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) +
    dy * dpitch + dx * ch->s2d_color_bytes - BX_GEFORCE_THIS disp_offset;
  draw_offset += (dy + ydir * (height - 1)) * dpitch + dx * ch->s2d_color_bytes;
  Bit32u chromacolor;
  bool chroma_enabled = false;
  if (ch->blit_color_key_enable) {
    if (ch->s2d_color_bytes == 4) {
      chromacolor = ch->chroma_color & 0x00FFFFFF;
      chroma_enabled = ch->chroma_color & 0xFF000000;
    } else if (ch->s2d_color_bytes == 2) {
      chromacolor = ch->chroma_color & 0x0000FFFF;
      chroma_enabled = ch->chroma_color & 0xFFFF0000;
    } else {
      chromacolor = ch->chroma_color & 0x000000FF;
      chroma_enabled = ch->chroma_color & 0xFFFFFF00;
    }
  }
  for (Bit16u y = 0; y < height; y++) {
    for (Bit16u x = 0; x < width; x++) {
      Bit16u xa = xdir ? width - x - 1 : x;
      Bit32u srccolor = get_pixel(ch->s2d_img_src,
        src_offset, xa, ch->s2d_color_bytes);
      if (!chroma_enabled || srccolor != chromacolor) {
        Bit32u dstcolor = get_pixel(ch->s2d_img_dst,
          draw_offset, xa, ch->s2d_color_bytes);
        pixel_operation(ch, ch->blit_operation,
          &dstcolor, &srccolor, ch->s2d_color_bytes, dx + x, dy + y);
        put_pixel(ch, draw_offset, xa, dstcolor);
      }
    }
    src_offset += spitch * (1 - 2 * ydir);
    draw_offset += dpitch * (1 - 2 * ydir);
  }
  BX_GEFORCE_THIS redraw_area_nd(redraw_offset, width, height);
}

void bx_geforce_c::m2mf(gf_channel* ch)
{
  Bit32u src_offset = ch->m2mf_src_offset;
  Bit32u dst_offset = ch->m2mf_dst_offset;
  for (Bit32u y = 0; y < ch->m2mf_line_count; y++) {
    dma_copy(
      ch->m2mf_dst, dst_offset,
      ch->m2mf_src, src_offset,
      ch->m2mf_line_length);
    src_offset += ch->m2mf_src_pitch;
    dst_offset += ch->m2mf_dst_pitch;
  }
  Bit32u dma_target = ramin_read32(ch->m2mf_dst) >> 12 & 0xFF;
  if (dma_target == 0x03 || dma_target == 0x0b) {
    Bit32u redraw_offset = dma_lin_lookup(ch->m2mf_dst, ch->m2mf_dst_offset) -
      BX_GEFORCE_THIS disp_offset;
    Bit32u width = ch->m2mf_line_length / (BX_GEFORCE_THIS svga_bpp >> 3);
    BX_GEFORCE_THIS redraw_area_nd(redraw_offset, width, ch->m2mf_line_count);
  }
}

Bit32u swizzle(Bit32u x, Bit32u y, Bit32u z, Bit32u width, Bit32u height, Bit32u depth)
{
  bool xleft = true;
  bool yleft = height != 1;
  bool zleft = depth != 1;
  Bit32u xbit = 1;
  Bit32u ybit = 1;
  Bit32u zbit = 1;
  Bit32u rbit = 1;
  Bit32u r = 0;
  do {
    if (xleft) {
      if ((x & xbit) != 0)
        r |= rbit;
      rbit <<= 1;
      xbit <<= 1;
      xleft = xbit < width;
    }
    if (yleft) {
      if ((y & ybit) != 0)
        r |= rbit;
      rbit <<= 1;
      ybit <<= 1;
      yleft = ybit < height;
    }
    if (zleft) {
      if ((z & zbit) != 0)
        r |= rbit;
      rbit <<= 1;
      zbit <<= 1;
      zleft = zbit < depth;
    }
  } while (xleft || yleft || zleft);
  return r;
}

void bx_geforce_c::tfc(gf_channel* ch)
{
  Bit16u dx = ch->tfc_yx & 0xFFFF;
  Bit16u dy = ch->tfc_yx >> 16;
  Bit16s clipx0 = (ch->tfc_clip_wx & 0xFFFF) - dx;
  Bit16s clipy0 = (ch->tfc_clip_hy & 0xFFFF) - dy;
  Bit16s clipx1 = clipx0 + (ch->tfc_clip_wx >> 16);
  Bit16s clipy1 = clipy0 + (ch->tfc_clip_hy >> 16);
  Bit32u width = ch->tfc_hw & 0xFFFF;
  Bit32u height = ch->tfc_hw >> 16;
  Bit32u word_offset = 0;
  if (ch->tfc_swizzled) {
    for (Bit16u y = 0; y < height; y++) {
      for (Bit16u x = 0; x < width; x++) {
        if (x >= clipx0 && x < clipx1 && y >= clipy0 && y < clipy1) {
          Bit32u srccolor;
          if (ch->tfc_color_bytes == 4) {
            srccolor = ch->tfc_words[word_offset];
          } else if (ch->tfc_color_bytes == 2) {
            Bit16u *tfc_words16 = (Bit16u*)ch->tfc_words;
            srccolor = tfc_words16[word_offset];
          } else {
            Bit8u *tfc_words8 = (Bit8u*)ch->tfc_words;
            srccolor = tfc_words8[word_offset];
          }
          put_pixel_swzs(ch, ch->swzs_ofs +
            swizzle(x + dx, y + dy, 0, ch->swzs_width, ch->swzs_height, 1) *
            ch->swzs_color_bytes, srccolor);
        }
        word_offset++;
      }
    }
  } else {
    Bit32u pitch = ch->s2d_pitch_dst;
    Bit32u draw_offset = ch->s2d_ofs_dst + dy * pitch + dx * ch->s2d_color_bytes;
    for (Bit16u y = 0; y < height; y++) {
      for (Bit16u x = 0; x < width; x++) {
        if (x >= clipx0 && x < clipx1 && y >= clipy0 && y < clipy1) {
          Bit32u srccolor;
          if (ch->tfc_color_bytes == 4) {
            srccolor = ch->tfc_words[word_offset];
          } else if (ch->tfc_color_bytes == 2) {
            Bit16u *tfc_words16 = (Bit16u*)ch->tfc_words;
            srccolor = tfc_words16[word_offset];
          } else {
            Bit8u *tfc_words8 = (Bit8u*)ch->tfc_words;
            srccolor = tfc_words8[word_offset];
          }
          put_pixel(ch, draw_offset, x, srccolor);
        }
        word_offset++;
      }
      draw_offset += pitch;
    }
  }
}

void bx_geforce_c::sifm(gf_channel* ch, bool swizzled)
{
  Bit16u dx = ch->sifm_dyx & 0xFFFF;
  Bit16u dy = ch->sifm_dyx >> 16;
//Bit16u swidth = ch->sifm_shw & 0xFFFF;
//Bit16u sheight = ch->sifm_shw >> 16;
  Bit16u dwidth = ch->sifm_dhw & 0xFFFF;
  Bit16u dheight = ch->sifm_dhw >> 16;
  Bit32u spitch = ch->sifm_sfmt & 0xFFFF;
  // SIFM without scaling is used frequently in some operating systems
  if (ch->sifm_dudx == 0x00100000 && ch->sifm_dvdy == 0x00100000) {
    Bit16u sx = (ch->sifm_syx & 0xFFFF) >> 4;
    Bit16u sy = (ch->sifm_syx >> 16) >> 4;
    Bit32u src_offset = ch->sifm_sofs + sy * spitch + sx * ch->sifm_color_bytes;
    if (swizzled) {
      for (Bit16u y = 0; y < dheight; y++) {
        for (Bit16u x = 0; x < dwidth; x++) {
          Bit32u srccolor = get_pixel(ch->sifm_src, src_offset, x, ch->sifm_color_bytes);
          if (ch->sifm_color_bytes == 2 && ch->swzs_color_bytes == 4)
            srccolor = color_565_to_888(srccolor);
          if (ch->sifm_color_fmt == 4)
            srccolor |= 0xFF000000;
          put_pixel_swzs(ch, ch->swzs_ofs +
            swizzle(x + dx, y + dy, 0, ch->swzs_width, ch->swzs_height, 1) *
            ch->swzs_color_bytes, srccolor);
        }
        src_offset += spitch;
      }
    } else {
      Bit32u dpitch = ch->s2d_pitch_dst;
      Bit32u draw_offset = ch->s2d_ofs_dst +
        dy * dpitch + dx * ch->s2d_color_bytes;
      Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
        BX_GEFORCE_THIS disp_offset;
      for (Bit16u y = 0; y < dheight; y++) {
        for (Bit16u x = 0; x < dwidth; x++) {
          Bit32u dstcolor = get_pixel(ch->s2d_img_dst, draw_offset, x, ch->s2d_color_bytes);
          Bit32u srccolor = get_pixel(ch->sifm_src, src_offset, x, ch->sifm_color_bytes);
          if (ch->sifm_color_fmt == 4)
            srccolor |= 0xFF000000;
          pixel_operation(ch, ch->sifm_operation,
            &dstcolor, &srccolor, ch->s2d_color_bytes, dx + x, dy + y);
          put_pixel(ch, draw_offset, x, dstcolor);
        }
        src_offset += spitch;
        draw_offset += dpitch;
      }
      BX_GEFORCE_THIS redraw_area_nd(redraw_offset, dwidth, dheight);
    }
  } else {
    Bit32s sx0 = ((ch->sifm_syx & 0xFFFF) << 16) - 0x80000;
    Bit32s sy = (ch->sifm_syx & 0xFFFF0000) + ((Bit32s)ch->sifm_dvdy < 0 ? 0x80000 : -0x80000);
    if (sx0 < 0)
      sx0 = 0;
    if (sy < 0)
      sy = 0;
    if (swizzled) {
      for (Bit16u y = 0; y < dheight; y++) {
        Bit32u sx = sx0;
        Bit32u src_offset = ch->sifm_sofs + (sy >> 20) * spitch;
        for (Bit16u x = 0; x < dwidth; x++) {
          Bit32u srccolor = get_pixel(ch->sifm_src, src_offset, sx >> 20, ch->sifm_color_bytes);
          if (ch->sifm_color_bytes == 2 && ch->swzs_color_bytes == 4)
            srccolor = color_565_to_888(srccolor);
          if (ch->sifm_color_fmt == 4)
            srccolor |= 0xFF000000;
          put_pixel_swzs(ch, ch->swzs_ofs +
            swizzle(x + dx, y + dy, 0, ch->swzs_width, ch->swzs_height, 1) *
            ch->swzs_color_bytes, srccolor);
          sx += ch->sifm_dudx;
        }
        sy += ch->sifm_dvdy;
      }
    } else {
      Bit32u dpitch = ch->s2d_pitch_dst;
      Bit32u draw_offset = ch->s2d_ofs_dst +
        dy * dpitch + dx * ch->s2d_color_bytes;
      Bit32u redraw_offset = dma_lin_lookup(ch->s2d_img_dst, draw_offset) -
        BX_GEFORCE_THIS disp_offset;
      for (Bit16u y = 0; y < dheight; y++) {
        Bit32u sx = sx0;
        Bit32u src_offset = ch->sifm_sofs + (sy >> 20) * spitch;
        for (Bit16u x = 0; x < dwidth; x++) {
          Bit32u dstcolor = get_pixel(ch->s2d_img_dst, draw_offset, x, ch->s2d_color_bytes);
          Bit32u srccolor = get_pixel(ch->sifm_src, src_offset, sx >> 20, ch->sifm_color_bytes);
          if (ch->sifm_color_fmt == 4)
            srccolor |= 0xFF000000;
          pixel_operation(ch, ch->sifm_operation,
            &dstcolor, &srccolor, ch->s2d_color_bytes, dx + x, dy + y);
          put_pixel(ch, draw_offset, x, dstcolor);
          sx += ch->sifm_dudx;
        }
        sy += ch->sifm_dvdy;
        draw_offset += dpitch;
      }
      BX_GEFORCE_THIS redraw_area_nd(redraw_offset, dwidth, dheight);
    }
  }
}

bool bx_geforce_c::d3d_scissor_clip(gf_channel* ch,
  Bit32u* x, Bit32u* y, Bit32u* width, Bit32u* height)
{
  if (ch->d3d_card_type >= 0x35) {
    Bit32s surf_x2 = *x + *width;
    Bit32s surf_y2 = *y + *height;
    Bit32s scissor_x1 = (Bit32s)ch->d3d_scissor_x + ch->d3d_window_offset_x;
    Bit32s scissor_y1 = (Bit32s)ch->d3d_scissor_y + ch->d3d_window_offset_y;
    Bit32s scissor_x2 = scissor_x1 + (Bit32s)ch->d3d_scissor_width;
    Bit32s scissor_y2 = scissor_y1 + (Bit32s)ch->d3d_scissor_height;
    if (scissor_x1 >= surf_x2 || scissor_x2 <= (Bit32s)*x ||
        scissor_y1 >= surf_y2 || scissor_y2 <= (Bit32s)*y)
      return false;
    *x = BX_MAX((Bit32s)*x, scissor_x1);
    *y = BX_MAX((Bit32s)*y, scissor_y1);
    *width = BX_MIN(surf_x2, scissor_x2) - *x;
    *height = BX_MIN(surf_y2, scissor_y2) - *y;
  }
  return true;
}

bool bx_geforce_c::d3d_viewport_clip(gf_channel* ch,
  Bit32u* x, Bit32u* y, Bit32u* width, Bit32u* height)
{
  if (ch->d3d_card_type >= 0x35) {
    Bit32s surf_x2 = *x + *width;
    Bit32s surf_y2 = *y + *height;
    Bit32s viewport_x1 = (Bit32s)ch->d3d_viewport_x + ch->d3d_window_offset_x;
    Bit32s viewport_y1 = (Bit32s)ch->d3d_viewport_y + ch->d3d_window_offset_y;
    Bit32s viewport_x2 = viewport_x1 + (Bit32s)ch->d3d_viewport_width;
    Bit32s viewport_y2 = viewport_y1 + (Bit32s)ch->d3d_viewport_height;
    if (viewport_x1 >= surf_x2 || viewport_x2 <= (Bit32s)*x ||
        viewport_y1 >= surf_y2 || viewport_y2 <= (Bit32s)*y)
      return false;
    *x = BX_MAX((Bit32s)*x, viewport_x1);
    *y = BX_MAX((Bit32s)*y, viewport_y1);
    *width = BX_MIN(surf_x2, viewport_x2) - *x;
    *height = BX_MIN(surf_y2, viewport_y2) - *y;
  }
  return true;
}

bool bx_geforce_c::d3d_window_clip(gf_channel* ch,
  Bit32u* x, Bit32u* y, Bit32u* width, Bit32u* height)
{
  if (ch->d3d_card_type >= 0x35) {
    Bit32s surf_x2 = *x + *width;
    Bit32s surf_y2 = *y + *height;
    Bit32s window_x1 = (Bit32s)ch->d3d_window_clip_x1[0] + ch->d3d_window_offset_x;
    Bit32s window_y1 = (Bit32s)ch->d3d_window_clip_y1[0] + ch->d3d_window_offset_y;
    Bit32s window_x2 = (Bit32s)ch->d3d_window_clip_x2[0] + ch->d3d_window_offset_x + 1;
    Bit32s window_y2 = (Bit32s)ch->d3d_window_clip_y2[0] + ch->d3d_window_offset_y + 1;
    if (window_x1 >= surf_x2 || window_x2 <= (Bit32s)*x ||
        window_y1 >= surf_y2 || window_y2 <= (Bit32s)*y)
      return false;
    *x = BX_MAX((Bit32s)*x, window_x1);
    *y = BX_MAX((Bit32s)*y, window_y1);
    *width = BX_MIN(surf_x2, window_x2) - *x;
    *height = BX_MIN(surf_y2, window_y2) - *y;
  }
  return true;
}

void bx_geforce_c::d3d_clear_surface(gf_channel* ch)
{
  Bit32u dx = ch->d3d_clip_horizontal & 0xFFFF;
  Bit32u dy = ch->d3d_clip_vertical & 0xFFFF;
  Bit32u width = ch->d3d_clip_horizontal >> 16;
  Bit32u height = ch->d3d_clip_vertical >> 16;
  if (!d3d_scissor_clip(ch, &dx, &dy, &width, &height))
    return;
  if (ch->d3d_clear_surface & 0x000000F0) {
    Bit32u pitch_color = ch->d3d_swizzled ?
      ch->d3d_swz_width * ch->d3d_color_bytes : ch->d3d_surface_pitch_color;
    Bit32u draw_offset = ch->d3d_surface_color_offset +
      dy * pitch_color + dx * ch->d3d_color_bytes;
    Bit32u redraw_offset = dma_lin_lookup(ch->d3d_color_obj, draw_offset) -
      BX_GEFORCE_THIS disp_offset;
    for (Bit32u y = 0; y < height; y++) {
      for (Bit32u x = 0; x < width; x++) {
        if (ch->d3d_color_bytes == 2)
          dma_write16(ch->d3d_color_obj, draw_offset + x * 2, ch->d3d_color_clear_value);
        else
          dma_write32(ch->d3d_color_obj, draw_offset + x * 4, ch->d3d_color_clear_value);
      }
      draw_offset += pitch_color;
    }
    BX_GEFORCE_THIS redraw_area_nd(redraw_offset, width, height);
  }
  bool depth_clear = (ch->d3d_clear_surface & 0x00000001) != 0;
  bool stencil_clear = (ch->d3d_clear_surface & 0x00000002) != 0;
  if (depth_clear || stencil_clear) {
    Bit32u pitch_zeta = ch->d3d_swizzled ?
      ch->d3d_swz_width * ch->d3d_depth_bytes : ch->d3d_surface_pitch_zeta;
    Bit32u draw_offset = ch->d3d_surface_zeta_offset +
      dy * pitch_zeta + dx * ch->d3d_depth_bytes;
    for (Bit32u y = 0; y < height; y++) {
      for (Bit32u x = 0; x < width; x++) {
        if (ch->d3d_depth_bytes == 2) {
          if (depth_clear)
            dma_write16(ch->d3d_zeta_obj, draw_offset + x * 2, ch->d3d_zstencil_clear_value);
        } else {
          if (depth_clear) {
            if (stencil_clear)
              dma_write32(ch->d3d_zeta_obj, draw_offset + x * 4, ch->d3d_zstencil_clear_value);
            else {
              dma_write8(ch->d3d_zeta_obj, draw_offset + x * 4 + 1, (Bit8u)(ch->d3d_zstencil_clear_value >> 8));
              dma_write16(ch->d3d_zeta_obj, draw_offset + x * 4 + 2, (Bit16u)(ch->d3d_zstencil_clear_value >> 16));
            }
          } else
            dma_write8(ch->d3d_zeta_obj, draw_offset + x * 4, (Bit8u)ch->d3d_zstencil_clear_value);
        }
      }
      draw_offset += pitch_zeta;
    }
  }
}

double edge_function(float v0[4], float v1[4], float v2[4])
{
  return ((double)v1[0] - v0[0]) * ((double)v2[1] - v0[1]) -
         ((double)v1[1] - v0[1]) * ((double)v2[0] - v0[0]);
}

float uint32_as_float(Bit32u val)
{
  union {
    Bit32u ui32;
    float f;
  } conv;
  conv.ui32 = val;
  return conv.f;
}

void bx_geforce_c::d3d_texture_process_format(gf_texture* tex)
{
  static bool unknown_format_reported = false;

  tex->linear = false;
  tex->unnormalized = false;
  tex->compressed = false;
  tex->dxt_alpha_data = false;
  tex->dxt_alpha_explicit = false;
  if ((tex->format & 0x80) != 0) {
    if ((tex->format & 0x20) != 0)
      tex->linear = true;
    if ((tex->format & 0x40) != 0)
      tex->unnormalized = true;
    tex->format &= 0x9f;
  } else if (tex->format == 0x11 ||
             tex->format == 0x12 ||
             tex->format == 0x1b ||
             tex->format == 0x1e) {
    tex->linear = true;
    tex->unnormalized = true;
  }
  switch (tex->format) {
    case 0x0c: // DXT1
    case 0x0e: // DXT23
    case 0x0f: // DXT45
    case 0x86: // DXT1
    case 0x87: // DXT23
    case 0x88: // DXT45
      tex->compressed = true;
      tex->dxt_alpha_data = tex->format != 0x0c && tex->format != 0x86;
      tex->dxt_alpha_explicit = tex->format == 0x0e || tex->format == 0x87;
      tex->color_bytes = tex->dxt_alpha_data ? 16 : 8;
      break;
    case 0x02: // A1R5G5B5
    case 0x03: // X1R5G5B5
    case 0x04: // A4R4G4B4
    case 0x05: // R5G6B5
    case 0x11: // R5G6B5
    case 0x27: // R6G5B5
    case 0x28: // G8B8
    case 0x82: // A1R5G5B5
    case 0x83: // A4R4G4B4
    case 0x84: // R5G6B5
    case 0x8b: // G8B8
    case 0x8f: // R6G5B5
      tex->color_bytes = 2;
      break;
    case 0x06: // A8R8G8B8
    case 0x07: // X8R8G8B8
    case 0x12: // A8R8G8B8
    case 0x1e: // X8R8G8B8
    case 0x3a: // A8B8G8R8
    case 0x85: // A8R8G8B8
    case 0x9e: // X8R8G8B8
      tex->color_bytes = 4;
      break;
    default:
      if (!unknown_format_reported) {
        BX_ERROR(("unknown texture format 0x%02x", tex->format));
        unknown_format_reported = true;
      }
      // fallthrough
    case 0x00: // Y8
    case 0x01: // AY8
    case 0x0b: // I8_A8R8G8B8
    case 0x19: // A8
    case 0x1b: // AY8
    case 0x81: // B8
      tex->color_bytes = 1;
      break;
  }
}

void texture_update_size(gf_texture* tex, Bit32u cls)
{
  Bit32u lw;
  Bit32u lh;
  Bit32u ld;
  if (tex->linear || cls >= 0x4097) {
    lw = tex->size_npot[0];
    lh = tex->dimensions > 1 ? tex->size_npot[1] : 1;
    ld = tex->dimensions > 2 ? tex->size_npot[2] : 1;
  } else {
    lw = 1 << tex->size_log[0];
    lh = 1 << tex->size_log[1];
    ld = 1 << tex->size_log[2];
  }
  tex->face_bytes = 0;
  for (Bit32u lod = 0; lod < tex->levels; lod++) {
    tex->sizes[lod][0] = lw;
    tex->sizes[lod][1] = lh;
    tex->sizes[lod][2] = ld;
    Bit32u level_bytes;
    if (tex->linear) {
      if (tex->compressed)
        level_bytes = tex->pitch * ALIGN(lh, 4) / 4 * ld;
      else
        level_bytes = tex->pitch * lh * ld;
    } else {
      if (tex->compressed)
        level_bytes = tex->color_bytes * ALIGN(lw, 4) * ALIGN(lh, 4) / 16 * ld;
      else
        level_bytes = tex->color_bytes * lw * lh * ld;
    }
    tex->level_offset[lod] = tex->face_bytes;
    tex->face_bytes += level_bytes;
    lw /= 2;
    lh /= 2;
    ld /= 2;
    if (lw == 0)
      lw = 1;
    if (lh == 0)
      lh = 1;
    if (ld == 0)
      ld = 1;
  }
  tex->face_bytes = ALIGN(tex->face_bytes, 128);
}

void bx_geforce_c::d3d_sample_texture(gf_channel* ch,
  gf_texture* tex, float coords_in[3], float lodf, float color[4])
{
  float* coords;
  float coords_cubemap[3];
  Bit32u face;
  if (tex->cubemap) {
    float coords_abs[3];
    for (Bit32u i = 0; i < 3; i++)
      coords_abs[i] = fabs(coords_in[i]);
    if (coords_abs[0] > coords_abs[1] && coords_abs[0] > coords_abs[2]) {
      coords_cubemap[0] = coords_cubemap[1] = 1.0f / coords_abs[0];
      coords_cubemap[1] *= -coords_in[1];
      if (coords_in[0] > 0.0f) {
        face = 0;
        coords_cubemap[0] *= -coords_in[2];
      } else {
        face = 1;
        coords_cubemap[0] *= coords_in[2];
      }
    } else if (coords_abs[1] > coords_abs[0] && coords_abs[1] > coords_abs[2]) {
      coords_cubemap[0] = coords_cubemap[1] = 1.0f / coords_abs[1];
      coords_cubemap[0] *= coords_in[0];
      if (coords_in[1] > 0.0f) {
        face = 2;
        coords_cubemap[1] *= coords_in[2];
      } else {
        face = 3;
        coords_cubemap[1] *= -coords_in[2];
      }
    } else {
      coords_cubemap[0] = coords_cubemap[1] = 1.0f / coords_abs[2];
      coords_cubemap[1] *= -coords_in[1];
      if (coords_in[2] > 0.0f) {
        face = 4;
        coords_cubemap[0] *= coords_in[0];
      } else {
        face = 5;
        coords_cubemap[0] *= -coords_in[0];
      }
    }
    coords_cubemap[0] = 0.5f * coords_cubemap[0] + 0.5f;
    coords_cubemap[1] = 0.5f * coords_cubemap[1] + 0.5f;
    coords_cubemap[2] = 0.0f;
    coords = coords_cubemap;
  } else {
    face = 0;
    coords = coords_in;
  }
  Bit32u filter = lodf < 0.0f ? tex->filter_mag : tex->filter_min;
  bool linear_coord = filter == 2 || filter == 4 || filter == 6;
  Bit32u lod_samples = 1;
  Bit32s lodi[2] = { 0 };
  float lodf_frac = 0.0f;
  if (filter > 2) {
    if (filter == 3 || filter == 4) {
      lodi[0] = (Bit32s)(lodf + 0.5f);
    } else if (filter == 5 || filter == 6) {
      lod_samples = 2;
      lodi[0] = (Bit32s)lodf;
      lodi[1] = (Bit32s)(lodf + 1.0f);
      lodf_frac = lodf - lodi[0];
    }
    for (Bit32u li = 0; li < lod_samples; li++) {
      if (lodi[li] < 0)
        lodi[li] = 0;
      if (lodi[li] >= (Bit32s)tex->levels)
        lodi[li] = tex->levels - 1;
    }
    if (lod_samples == 2 && lodi[0] == lodi[1])
      lod_samples = 1;
  }
  float colors[2][4] = { { 0.0f } };
  for (Bit32u li = 0; li < lod_samples; li++) {
    Bit32u* lodSize = tex->sizes[lodi[li]];
    float coords_w[3] = { 0.0f };
    for (Bit32u d = 0; d < tex->dimensions; d++) {
      float c = coords[d];
      if (!tex->unnormalized)
        c *= lodSize[d];
      if (c < 0.5f || c > lodSize[d] - 0.5f) {
        switch (tex->wrap[d]) {
          case 1:  // WRAP
            c = fmod(c, lodSize[d]);
            if (c < 0.0f)
              c += lodSize[d];
            break;
          case 4:  // CLAMP_TO_BORDER
            if (c < -0.5f)
              c = -0.5f;
            if (c > lodSize[d] + 0.5f)
              c = lodSize[d] + 0.5f;
            break;
          case 5:  // CLAMP
            if (c < 0.0f)
              c = 0.0f;
            if (c >= lodSize[d])
              c = nextafterf(lodSize[d], -INFINITY);
            break;
          case 2:  // MIRROR
            c = fmod(c, 2.0f * lodSize[d]);
            if (c < 0.0f)
              c += 2.0f * lodSize[d];
            if (c > lodSize[d])
              c = 2.0f * lodSize[d] - c;
            // fallthrough
          case 3:  // CLAMP_TO_EDGE
          default:
            if (c < 0.5f)
              c = 0.5f;
            if (c > lodSize[d] - 0.5f)
              c = lodSize[d] - 0.5f;
            break;
        }
      }
      coords_w[d] = c;
    }
    if (linear_coord) {
      float coords_sf[3];
      float coeffs[3][2];
      for (Bit32u d = 0; d < tex->dimensions; d++) {
        float coord_s = coords_w[d] - 0.5f;
        coords_sf[d] = floor(coord_s);
        coeffs[d][1] = coord_s - coords_sf[d];
        coeffs[d][0] = 1.0f - coeffs[d][1];
      }
      float corner[4];
      Bit32s coords_i[3];
      switch (tex->dimensions) {
        case 1:
        default: // should not happen
          for (Bit32u cx = 0; cx < 2; cx++) {
            coords_i[0] = (Bit32s)coords_sf[0] + cx;
            d3d_sample_texture(ch, tex, coords_i, face, lodi[li], corner);
            float k0 = coeffs[0][cx];
            for (Bit32u ci = 0; ci < 4; ci++)
              colors[li][ci] += k0 * corner[ci];
          }
          break;
        case 2:
          for (Bit32u cy = 0; cy < 2; cy++) {
            coords_i[1] = (Bit32s)coords_sf[1] + cy;
            float k1 = coeffs[1][cy];
            for (Bit32u cx = 0; cx < 2; cx++) {
              coords_i[0] = (Bit32s)coords_sf[0] + cx;
              d3d_sample_texture(ch, tex, coords_i, face, lodi[li], corner);
              float k0 = k1 * coeffs[0][cx];
              for (Bit32u ci = 0; ci < 4; ci++)
                colors[li][ci] += k0 * corner[ci];
            }
          }
          break;
        case 3:
          for (Bit32u cz = 0; cz < 2; cz++) {
            coords_i[2] = (Bit32s)coords_sf[2] + cz;
            float k2 = coeffs[2][cz];
            for (Bit32u cy = 0; cy < 2; cy++) {
              coords_i[1] = (Bit32s)coords_sf[1] + cy;
              float k1 = k2 * coeffs[1][cy];
              for (Bit32u cx = 0; cx < 2; cx++) {
                coords_i[0] = (Bit32s)coords_sf[0] + cx;
                d3d_sample_texture(ch, tex, coords_i, face, lodi[li], corner);
                float k0 = k1 * coeffs[0][cx];
                for (Bit32u ci = 0; ci < 4; ci++)
                  colors[li][ci] += k0 * corner[ci];
              }
            }
          }
          break;
      }
    } else {
      Bit32s coords_i[3] = { 0 };
      for (Bit32u d = 0; d < tex->dimensions; d++)
        coords_i[d] = floor(coords_w[d]);
      d3d_sample_texture(ch, tex, coords_i, face, lodi[li], colors[li]);
    }
  }
  if (lod_samples == 1) {
    for (Bit32u ci = 0; ci < 4; ci++)
      color[ci] = colors[0][ci];
  } else {
    float omlf = 1.0f - lodf_frac;
    for (Bit32u ci = 0; ci < 4; ci++)
      color[ci] = colors[0][ci] * omlf + colors[1][ci] * lodf_frac;
  }
}

void bx_geforce_c::d3d_sample_texture(gf_channel* ch,
  gf_texture* tex, Bit32s coords_in[3], Bit32u face, Bit32u lod, float color[4])
{
  Bit32u coords[3] = { 0 };
  Bit32u* lodSize = tex->sizes[lod];
  for (Bit32u d = 0; d < tex->dimensions; d++) {
    Bit32s c = coords[d] = coords_in[d];
    if (c < 0 || (Bit32u) c >= lodSize[d]) {
      switch (tex->wrap[d]) {
        case 1:   // WRAP
          if (c < 0)
            coords[d] = lodSize[d] - 1;
          else
            coords[d] = 0;
          break;
        case 4:   // CLAMP_TO_BORDER
        case 5:   // CLAMP
          for (Bit32u ci = 0; ci < 4; ci++)
            color[ci] = tex->border_color[ci];
          return;
        default:  // should not happen
          color[0] = 1.0f;
          color[1] = 0.0f;
          color[2] = 0.0f;
          color[3] = 1.0f;
          return;
      }
    }
  }
  Bit32u tex_ofs = tex->offset + tex->level_offset[lod] + face * tex->face_bytes;
  if (tex->compressed) {
    Bit32u pitch = tex->linear ? tex->pitch : lodSize[0] * (tex->dxt_alpha_data ? 4 : 2);
    Bit32u bx = coords[0] >> 2;
    Bit32u by = coords[1] >> 2;
    tex_ofs += by * pitch + bx * tex->color_bytes;
  } else if (tex->linear) {
    tex_ofs += coords[1] * tex->pitch + coords[0] * tex->color_bytes;
  } else
    tex_ofs += swizzle(coords[0], coords[1], coords[2], lodSize[0], lodSize[1], lodSize[2]) * tex->color_bytes;
  Bit32s color_int[4];
  float color_scale[4];
  switch (tex->format) {
    case 0x0c:   // DXT1
    case 0x0e:   // DXT23
    case 0x0f:   // DXT45
    case 0x86:   // DXT1
    case 0x87:   // DXT23
    case 0x88: { // DXT45
      Bit32u ox = coords[0] & 3;
      Bit32u oy = coords[1] & 3;
      if (tex->dxt_alpha_data) {
        Bit64u alpha_word = dma_read64(tex->dma_obj, tex_ofs);
        if (tex->dxt_alpha_explicit) {
          color_int[0] = (alpha_word >> (oy * 16 + ox * 4)) & 0xf;
          color_scale[0] = 1.0f / 15.0f;
        } else {
          Bit32u alpha_index = (alpha_word >> (16 + oy * 12 + ox * 3)) & 7;
          switch (alpha_index) {
            case 0: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              color_int[0] = alpha0;
              color_scale[0] = 1.0f / 255.0f;
              break;
            }
            case 1: {
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              color_int[0] = alpha1;
              color_scale[0] = 1.0f / 255.0f;
              break;
            }
            case 2: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              if (alpha0 > alpha1) {
                color_int[0] = 6 * alpha0 + alpha1;
                color_scale[0] = 1.0f / 1785.0f;
              } else {
                color_int[0] = 4 * alpha0 + alpha1;
                color_scale[0] = 1.0f / 1275.0f;
              }
              break;
            }
            case 3: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              if (alpha0 > alpha1) {
                color_int[0] = 5 * alpha0 + 2 * alpha1;
                color_scale[0] = 1.0f / 1785.0f;
              } else {
                color_int[0] = 3 * alpha0 + 2 * alpha1;
                color_scale[0] = 1.0f / 1275.0f;
              }
              break;
            }
            case 4: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              if (alpha0 > alpha1) {
                color_int[0] = 4 * alpha0 + 3 * alpha1;
                color_scale[0] = 1.0f / 1785.0f;
              } else {
                color_int[0] = 2 * alpha0 + 3 * alpha1;
                color_scale[0] = 1.0f / 1275.0f;
              }
              break;
            }
            case 5: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              if (alpha0 > alpha1) {
                color_int[0] = 3 * alpha0 + 4 * alpha1;
                color_scale[0] = 1.0f / 1785.0f;
              } else {
                color_int[0] = alpha0 + 4 * alpha1;
                color_scale[0] = 1.0f / 1275.0f;
              }
              break;
            }
            case 6: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              if (alpha0 > alpha1) {
                color_int[0] = 2 * alpha0 + 5 * alpha1;
                color_scale[0] = 1.0f / 1785.0f;
              } else {
                color_int[0] = 0;
                color_scale[0] = 1.0f;
              }
              break;
            }
            case 7: {
              Bit8u alpha0 = (Bit8u)alpha_word;
              Bit8u alpha1 = (Bit8u)(alpha_word >> 8);
              if (alpha0 > alpha1) {
                color_int[0] = alpha0 + 6 * alpha1;
                color_scale[0] = 1.0f / 1785.0f;
              } else {
                color_int[0] = 1;
                color_scale[0] = 1.0f;
              }
              break;
            }
          }
        }
      } else {
        color_int[0] = 1;
        color_scale[0] = 1.0f;
      }
      Bit64u color_word = dma_read64(tex->dma_obj, tex_ofs + (tex->dxt_alpha_data ? 8 : 0));
      Bit32u color_index = (color_word >> (32 + oy * 8 + ox * 2)) & 3;
      switch (color_index) {
        case 0: {
          Bit16u color0 = (Bit16u)color_word;
          color_int[1] = (color0 >> 11) & 0x1f;
          color_scale[1] = 1.0f / 31.0f;
          color_int[2] = (color0 >> 5) & 0x3f;
          color_scale[2] = 1.0f / 63.0f;
          color_int[3] = (color0 >> 0) & 0x1f;
          color_scale[3] = 1.0f / 31.0f;
          break;
        }
        case 1: {
          Bit16u color1 = (Bit16u)(color_word >> 16);
          color_int[1] = (color1 >> 11) & 0x1f;
          color_scale[1] = 1.0f / 31.0f;
          color_int[2] = (color1 >> 5) & 0x3f;
          color_scale[2] = 1.0f / 63.0f;
          color_int[3] = (color1 >> 0) & 0x1f;
          color_scale[3] = 1.0f / 31.0f;
          break;
        }
        case 2: {
          Bit16u color0 = (Bit16u)color_word;
          Bit16u color1 = (Bit16u)(color_word >> 16);
          if (color0 > color1) {
            color_int[1] = 2 * ((color0 >> 11) & 0x1f) + ((color1 >> 11) & 0x1f);
            color_scale[1] = 1.0f / 93.0f;
            color_int[2] = 2 * ((color0 >> 5) & 0x3f) + ((color1 >> 5) & 0x3f);
            color_scale[2] = 1.0f / 189.0f;
            color_int[3] = 2 * ((color0 >> 0) & 0x1f) + ((color1 >> 0) & 0x1f);
            color_scale[3] = 1.0f / 93.0f;
          } else {
            color_int[1] = ((color0 >> 11) & 0x1f) + ((color1 >> 11) & 0x1f);
            color_scale[1] = 1.0f / 62.0f;
            color_int[2] = ((color0 >> 5) & 0x3f) + ((color1 >> 5) & 0x3f);
            color_scale[2] = 1.0f / 126.0f;
            color_int[3] = ((color0 >> 0) & 0x1f) + ((color1 >> 0) & 0x1f);
            color_scale[3] = 1.0f / 62.0f;
          }
          break;
        }
        case 3: {
          Bit16u color0 = (Bit16u)color_word;
          Bit16u color1 = (Bit16u)(color_word >> 16);
          if (color0 > color1) {
            color_int[1] = 2 * ((color1 >> 11) & 0x1f) + ((color0 >> 11) & 0x1f);
            color_scale[1] = 1.0f / 93.0f;
            color_int[2] = 2 * ((color1 >> 5) & 0x3f) + ((color0 >> 5) & 0x3f);
            color_scale[2] = 1.0f / 189.0f;
            color_int[3] = 2 * ((color1 >> 0) & 0x1f) + ((color0 >> 0) & 0x1f);
            color_scale[3] = 1.0f / 93.0f;
          } else {
            color_int[0] = 0;
            color_scale[0] = 1.0f;
            color_int[1] = 0;
            color_scale[1] = 1.0f;
            color_int[2] = 0;
            color_scale[2] = 1.0f;
            color_int[3] = 0;
            color_scale[3] = 1.0f;
          }
          break;
        }
      }
      break;
    }
    case 0x04:
    case 0x83: { // A4R4G4B4
      Bit16u value = dma_read16(tex->dma_obj, tex_ofs);
      color_int[0] = (value >> 12) & 0xf;
      color_scale[0] = 1.0f / 15.0f;
      color_int[1] = (value >> 8) & 0xf;
      color_scale[1] = 1.0f / 15.0f;
      color_int[2] = (value >> 4) & 0xf;
      color_scale[2] = 1.0f / 15.0f;
      color_int[3] = (value >> 0) & 0xf;
      color_scale[3] = 1.0f / 15.0f;
      break;
    }
    case 0x05:
    case 0x11:
    case 0x84: { // R5G6B5
      Bit16u value = dma_read16(tex->dma_obj, tex_ofs);
      color_int[0] = 1;
      color_scale[0] = 1.0f;
      color_int[1] = (value >> 11) & 0x1f;
      color_scale[1] = 1.0f / 31.0f;
      color_int[2] = (value >> 5) & 0x3f;
      color_scale[2] = 1.0f / 63.0f;
      color_int[3] = (value >> 0) & 0x1f;
      color_scale[3] = 1.0f / 31.0f;
      break;
    }
    case 0x02:
    case 0x82: { // A1R5G5B5
      Bit16u value = dma_read16(tex->dma_obj, tex_ofs);
      if ((tex->control0 & 3) != 0 && value == tex->key_color) {
        color_int[0] = 0;
      } else {
        color_int[0] = (value >> 15) & 1;
      }
      color_scale[0] = 1.0f;
      color_int[1] = (value >> 10) & 0x1f;
      color_scale[1] = 1.0f / 31.0f;
      color_int[2] = (value >> 5) & 0x1f;
      color_scale[2] = 1.0f / 31.0f;
      color_int[3] = (value >> 0) & 0x1f;
      color_scale[3] = 1.0f / 31.0f;
      break;
    }
    case 0x03: { // X1R5G5B5
      Bit16u value = dma_read16(tex->dma_obj, tex_ofs);
      color_int[0] = 1;
      color_scale[0] = 1.0f;
      color_int[1] = (value >> 10) & 0x1f;
      color_scale[1] = 1.0f / 31.0f;
      color_int[2] = (value >> 5) & 0x1f;
      color_scale[2] = 1.0f / 31.0f;
      color_int[3] = (value >> 0) & 0x1f;
      color_scale[3] = 1.0f / 31.0f;
      break;
    }
    case 0x27:
    case 0x8f: { // R6G5B5
      Bit16u value = dma_read16(tex->dma_obj, tex_ofs);
      color_int[0] = 1;
      color_scale[0] = 1.0f;
      color_int[1] = (value >> 10) & 0x3f;
      color_scale[1] = 1.0f / 63.0f;
      color_int[2] = (value >> 5) & 0x1f;
      color_scale[2] = 1.0f / 31.0f;
      color_int[3] = (value >> 0) & 0x1f;
      color_scale[3] = 1.0f / 31.0f;
      break;
    }
    case 0x28:
    case 0x8b: { // G8B8
      Bit16u value = dma_read16(tex->dma_obj, tex_ofs);
      color_int[0] = 1;
      color_scale[0] = 1.0f;
      color_int[1] = 1;
      color_scale[1] = 1.0f;
      color_int[2] = (value >> 8) & 0xff;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = (value >> 0) & 0xff;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    case 0x06:
    case 0x12:
    case 0x85: { // A8R8G8B8
      Bit32u value = dma_read32(tex->dma_obj, tex_ofs);
      color_int[0] = (value >> 24) & 0xff;
      color_scale[0] = 1.0f / 255.0f;
      color_int[1] = (value >> 16) & 0xff;
      color_scale[1] = 1.0f / 255.0f;
      color_int[2] = (value >> 8) & 0xff;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = (value >> 0) & 0xff;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    case 0x3a: { // A8B8G8R8
      Bit32u value = dma_read32(tex->dma_obj, tex_ofs);
      color_int[0] = (value >> 24) & 0xff;
      color_scale[0] = 1.0f / 255.0f;
      color_int[1] = (value >> 0) & 0xff;
      color_scale[1] = 1.0f / 255.0f;
      color_int[2] = (value >> 8) & 0xff;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = (value >> 16) & 0xff;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    case 0x07:
    case 0x1e:
    case 0x9e: { // X8R8G8B8
      Bit32u value = dma_read32(tex->dma_obj, tex_ofs);
      color_int[0] = 1;
      color_scale[0] = 1.0f;
      color_int[1] = (value >> 16) & 0xff;
      color_scale[1] = 1.0f / 255.0f;
      color_int[2] = (value >> 8) & 0xff;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = (value >> 0) & 0xff;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    case 0x0b: { // I8_A8R8G8B8
      Bit32u pal_index = dma_read8(tex->dma_obj, tex_ofs);
      Bit32u value = dma_read32(tex->pal_dma_obj, tex->pal_ofs + pal_index * 4);
      color_int[0] = (value >> 24) & 0xff;
      color_scale[0] = 1.0f / 255.0f;
      color_int[1] = (value >> 16) & 0xff;
      color_scale[1] = 1.0f / 255.0f;
      color_int[2] = (value >> 8) & 0xff;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = (value >> 0) & 0xff;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    case 0x00:   // Y8
    case 0x81: { // B8
      Bit8u value = dma_read8(tex->dma_obj, tex_ofs);
      color_int[0] = 1;
      color_scale[0] = 1.0f;
      color_int[1] = value;
      color_scale[1] = 1.0f / 255.0f;
      color_int[2] = value;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = value;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    case 0x19: { // A8
      Bit8u value = dma_read8(tex->dma_obj, tex_ofs);
      color_int[0] = value;
      color_scale[0] = 1.0f / 255.0f;
      color_int[1] = 1;
      color_scale[1] = 1.0f;
      color_int[2] = 1;
      color_scale[2] = 1.0f;
      color_int[3] = 1;
      color_scale[3] = 1.0f;
      break;
    }
    case 0x01:
    case 0x1b: { // AY8
      Bit8u value = dma_read8(tex->dma_obj, tex_ofs);
      color_int[0] = value;
      color_scale[0] = 1.0f / 255.0f;
      color_int[1] = value;
      color_scale[1] = 1.0f / 255.0f;
      color_int[2] = value;
      color_scale[2] = 1.0f / 255.0f;
      color_int[3] = value;
      color_scale[3] = 1.0f / 255.0f;
      break;
    }
    default:     // not implemented
      color_int[0] = 1;
      color_scale[0] = 0.8f;
      color_int[1] = 1;
      color_scale[1] = 0.8f + 0.2f * coords[0] / lodSize[0];
      color_int[2] = 1;
      color_scale[2] = 0.6f + 0.2f * coords[1] / lodSize[1];
      color_int[3] = 1;
      color_scale[3] = 0.6f + 0.2f * coords[2] / lodSize[2];
      break;
  }
  if (tex->signed_any) {
    for (Bit32u i = 0; i < 4; i++)
      if (tex->signed_comp[i]) {
        if (color_scale[i] == 1.0f / 31.0f) {
          color_int[i] = color_int[i] == 0x10 ? -120 : (Bit8s)(color_int[i] << 3);
          color_scale[i] = 1.0f / 120.0f;
        } else { // 1.0f / 255.0f
          color_int[i] = color_int[i] == 0x80 ? -127 : (Bit8s)color_int[i];
          color_scale[i] = 1.0f / 127.0f;
        }
      }
  }
  if (ch->d3d_card_type <= 0x20) {
    for (Bit32u i = 0; i < 4; i++) {
      Bit32u j = (i + 3) & 3;
      color[j] = color_int[i] * color_scale[i];
    }
  } else {
    for (Bit32u i = 0; i < 4; i++) {
      Bit32u j = (i + 3) & 3;
      switch (tex->s0[i]) {
        case 0:
          color[j] = 0.0f;
          break;
        case 1:
          color[j] = 1.0f;
          break;
        default: {
          Bit32u swz = tex->s1[i];
          color[j] = color_int[swz] * color_scale[swz];
          break;
        }
      }
    }
  }
}

float clamp(float x, float min_val, float max_val)
{
  if (x < min_val)
    return min_val;
  else if (x > max_val)
    return max_val;
  else
    return x;
}

float dot3(float x[3], float y[3])
{
  return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
}

float dot4(float x[4], float y[4])
{
  return x[0] * y[0] + x[1] * y[1] + x[2] * y[2] + x[3] * y[3];
}

void lit(float params[4], float coeffs[4])
{
  float tmpx = params[0];
  float tmpy = params[1];
  float tmpw = params[3];
  if (tmpx < 0.0f)
    tmpx = 0.0f;
  if (tmpy < 0.0f)
    tmpy = 0.0f;
  float epsilon = 1.0e-6f;
  if (tmpw < -(128.0f - epsilon))
    tmpw = -(128.0f - epsilon);
  else if (tmpw > 128.0f - epsilon)
    tmpw = 128.0f - epsilon;
  coeffs[0] = 1.0f;
  coeffs[1] = tmpx;
  coeffs[2] = (tmpx > 0.0f) ? pow(tmpy, tmpw) : 0.0f;
  coeffs[3] = 1.0f;
}

void reflection(float axis[3], float direction[3], float refl_dir[3])
{
  float k = 2.0f * dot3(axis, direction) / dot3(axis, axis);
  refl_dir[0] = k * axis[0] - direction[0];
  refl_dir[1] = k * axis[1] - direction[1];
  refl_dir[2] = k * axis[2] - direction[2];
}

void dot_map(Bit32u func, float src[4], float dst[3])
{
  switch (func) {
    default:
    case 0:
      for (int ci = 0; ci < 3; ci++)
        dst[ci] = src[ci];
      break;
    case 1:
      for (int ci = 0; ci < 3; ci++)
        dst[ci] = (src[ci] * 255.0f - 128.0f) / 127.0f;
      break;
  }
}

float dot3(float x[3], float y[4], Bit32u map_func)
{
  float ym[3];
  dot_map(map_func, y, ym);
  return dot3(x, ym);
}

void bx_geforce_c::d3d_vertex_shader(gf_channel* ch, float in[16][4], float out[16][4])
{
  static bool unknown_opcode_reported = false;
  for (int a = 0; a < 16; a++) {
    out[a][0] = 0.0f;
    out[a][1] = 0.0f;
    out[a][2] = 0.0f;
    out[a][3] = 1.0f;
  }
  Bit32s addr_regs[2][4] = { { 0 } };
  float tmp_regs[34][4];
  for (Bit32u r = 0; r < ch->d3d_vs_temp_regs_count + 2; r++)
    for (Bit32u ci = 0; ci < 4; ci++)
      tmp_regs[r][ci] = 0.0f;
  for (Bit32u op_index = ch->d3d_transform_program_start;
       op_index < GEFORCE_VS_PROGRAM_SIZE; op_index++) {
    gf_vs_insn* insn = &ch->d3d_transform_program[op_index];
    float params[3][4];
    for (int p = 0; p < 3; p++) {
      gf_vs_src* src = &insn->src[p];
      for (int comp_index = 0; comp_index < 4; comp_index++) {
        int comp_index_swizzle = src->swizzle[comp_index];
        if (src->reg_type == 1) {
          if (ch->d3d_card_type == 0x20 && src->tmp_index == 12)
            params[p][comp_index] = out[0][comp_index_swizzle];
          else
            params[p][comp_index] = tmp_regs[src->tmp_index][comp_index_swizzle];
        } else if (src->reg_type == 2) {
          params[p][comp_index] = in[insn->in_index][comp_index_swizzle];
        } else if (src->reg_type == 3) {
          Bit32u const_index = insn->const_index;
          if (insn->const_relative)
            const_index = (const_index + addr_regs[insn->addr_reg_sel][insn->addr_swz]) & 0x1ff;
          params[p][comp_index] = ch->d3d_transform_constant[const_index][comp_index_swizzle];
        }
        if (src->absolute)
          params[p][comp_index] = fabs(params[p][comp_index]);
        if (src->negate)
          params[p][comp_index] = -params[p][comp_index];
      }
    }
    bool addr_write = false;
    float vec_result[4];
    switch (insn->vec_op) {
      case 0: // NOP
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = 0.0f;
        break;
      case 1: // MOV
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index];
        break;
      case 2: // MUL
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] * params[1][comp_index];
        break;
      case 3: // ADD
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] + params[2][comp_index];
        break;
      case 4: // MAD
        for (int comp_index = 0; comp_index < 4; comp_index++) {
          vec_result[comp_index] = params[0][comp_index] * params[1][comp_index] +
            params[2][comp_index];
        }
        break;
      case 5: { // DP3
        float dp3 = dot3(params[0], params[1]);
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = dp3;
        break;
      }
      case 6: { // DPH
        float dph = dot3(params[0], params[1]) + params[1][3];
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = dph;
        break;
      }
      case 7: { // DP4
        float dp4 = dot4(params[0], params[1]);
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = dp4;
        break;
      }
      case 8: // DST
        vec_result[0] = 1.0f;
        vec_result[1] = params[0][1] * params[1][1];
        vec_result[2] = params[0][2];
        vec_result[3] = params[1][3];
        break;
      case 9: // MIN
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = BX_MIN(params[0][comp_index], params[1][comp_index]);
        break;
      case 0xa: // MAX
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = BX_MAX(params[0][comp_index], params[1][comp_index]);
        break;
      case 0xb: // SLT
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] < params[1][comp_index] ? 1.0f : 0.0f;
        break;
      case 0xc: // SGE
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] >= params[1][comp_index] ? 1.0f : 0.0f;
        break;
      case 0xd: // ARL
        addr_write = true;
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = floor(params[0][comp_index]);
        break;
      case 0xe: // FRC
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] - floor(params[0][comp_index]);
        break;
      case 0xf: // FLR
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = floor(params[0][comp_index]);
        break;
      case 0x10: // SEQ
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] == params[1][comp_index] ? 1.0f : 0.0f;
        break;
      case 0x11: // SFL
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = 0.0f;
        break;
      case 0x12: // SGT
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] > params[1][comp_index] ? 1.0f : 0.0f;
        break;
      case 0x13: // SLE
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] <= params[1][comp_index] ? 1.0f : 0.0f;
        break;
      case 0x14: // SNE
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = params[0][comp_index] != params[1][comp_index] ? 1.0f : 0.0f;
        break;
      case 0x15: // STR
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = 1.0f;
        break;
      case 0x16: // SSG
        for (int comp_index = 0; comp_index < 4; comp_index++) {
          vec_result[comp_index] = params[0][comp_index] == 0.0f ? 0.0f :
            params[0][comp_index] < 0.0f ? -1.0f : 1.0f;
        }
        break;
      default:
        for (int comp_index = 0; comp_index < 4; comp_index++)
          vec_result[comp_index] = 0.5f;
        if (!unknown_opcode_reported) {
          BX_ERROR(("Vertex shader: unknown VEC opcode 0x%02x", insn->vec_op));
          unknown_opcode_reported = true;
        }
        break;
    }
    bool paired_ops = insn->vec_op != 0 && insn->sca_op != 0;
    float sca_result[4];
    switch (insn->sca_op) {
      case 0: // NOP
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = 0.0f;
        break;
      case 1: // MOV
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = params[2][comp_index];
        break;
      case 2: // RCP
      case 3: { // RCC
        float rcp = 1.0f / params[2][0];
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = rcp;
        break;
      }
      case 4: { // RSQ
        float rsq = 1.0f / sqrt(fabs(params[2][0]));
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = rsq;
        break;
      }
      case 5: { // EXP
        float fl = floor(params[2][0]);
        sca_result[0] = exp2(fl);
        sca_result[1] = params[2][0] - fl;
        sca_result[2] = exp2(params[2][0]);
        sca_result[3] = 1.0f;
        break;
      }
      case 6: { // LOG
        float fa = fabs(params[2][0]);
        if (fa != 0.0f) {
          if (isinf(fa)) {
            sca_result[0] = INFINITY;
            sca_result[1] = 1.0f;
            sca_result[2] = INFINITY;
          } else {
            sca_result[0] = floor(log2(fa));
            sca_result[1] = fa / exp2(floor(log2(fa)));
            sca_result[2] = log2(fa);
          }
        } else {
          sca_result[0] = -INFINITY;
          sca_result[1] = 1.0f;
          sca_result[2] = -INFINITY;
        }
        sca_result[3] = 1.0f;
        break;
      }
      case 7: { // LIT
        lit(params[2], sca_result);
        break;
      }
      case 0xd: { // LG2
        float lg2 = log2(params[2][0]);
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = lg2;
        break;
      }
      case 0xe: { // EX2
        float ex2 = exp2(params[2][0]);
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = ex2;
        break;
      }
      default:
        for (int comp_index = 0; comp_index < 4; comp_index++)
          sca_result[comp_index] = 0.5f;
        if (!unknown_opcode_reported) {
          BX_ERROR(("Vertex shader: unknown SCA opcode 0x%02x", insn->sca_op));
          unknown_opcode_reported = true;
        }
        break;
    }
    if (ch->d3d_card_type == 0x20) {
      for (int comp_index = 0; comp_index < 4; comp_index++) {
        if (addr_write) {
          if (comp_index == 0)
            addr_regs[0][0] = (Bit32s)vec_result[0];
        } else if ((insn->dst_vec_mask & (8 >> comp_index)) != 0)
          tmp_regs[insn->dst_tmp_reg][comp_index] = vec_result[comp_index];
        if ((insn->dst_sca_mask & (8 >> comp_index)) != 0)
          tmp_regs[paired_ops ? 1 : insn->dst_tmp_reg][comp_index] = sca_result[comp_index];
        if ((insn->dst_out_mask & (8 >> comp_index)) != 0) {
          out[insn->dst_out_reg][comp_index] = insn->dst_out_sca ?
            sca_result[comp_index] : vec_result[comp_index];
        }
      }
    } else if (ch->d3d_card_type == 0x35) {
      for (int comp_index = 0; comp_index < 4; comp_index++) {
        // 0x1f: no output, there are 16 output registers
        if (insn->dst_out_reg < 16) {
          bool sca_out = (insn->dst_sca_out_mask & (8 >> comp_index)) != 0;
          bool vec_out = (insn->dst_vec_out_mask & (8 >> comp_index)) != 0;
          if (sca_out)
            out[insn->dst_out_reg][comp_index] = sca_result[comp_index];
          if (vec_out)
            out[sca_out ? 0 : insn->dst_out_reg][comp_index] = vec_result[comp_index];
        }
        if (insn->dst_tmp_reg < 16) {
          if ((insn->dst_vec_tmp_mask & (8 >> comp_index)) != 0) {
            if (addr_write)
              addr_regs[insn->dst_tmp_reg & 1][comp_index] = (Bit32s)vec_result[comp_index];
            else
              tmp_regs[insn->dst_tmp_reg][comp_index] = vec_result[comp_index];
          }
        }
        if ((insn->dst_sca_tmp_mask & (8 >> comp_index)) != 0) {
          if (paired_ops)
            tmp_regs[1][comp_index] = sca_result[comp_index];
          else if (insn->dst_tmp_reg < 16)
            tmp_regs[insn->dst_tmp_reg][comp_index] = sca_result[comp_index];
        }
      }
    } else { // d3d_card_type == 0x40
      for (int comp_index = 0; comp_index < 4; comp_index++) {
        if ((insn->dst_vec_mask & (8 >> comp_index)) != 0) {
          if (insn->dst_out_vec && (insn->dst_out_reg < 16))
            out[insn->dst_out_reg][comp_index] = vec_result[comp_index];
          if (insn->dst_tmp_vec < 32) {
            if (addr_write)
              addr_regs[insn->dst_tmp_vec & 1][comp_index] = (Bit32s)vec_result[comp_index];
            else
              tmp_regs[insn->dst_tmp_vec][comp_index] = vec_result[comp_index];
          }
        }
        if ((insn->dst_sca_mask & (8 >> comp_index)) != 0) {
          if (!insn->dst_out_vec && (insn->dst_out_reg < 16))
            out[insn->dst_out_reg][comp_index] = sca_result[comp_index];
          if (insn->dst_tmp_sca < 32)
            tmp_regs[insn->dst_tmp_sca][comp_index] = sca_result[comp_index];
        }
      }
    }
    if (insn->end)
      break;
  }
}

float rc_get_var(Bit32u cw, Bit32u shift, float regs[16][4], Bit32u civ)
{
  Bit32u x = cw >> shift;
  Bit32u reg = x & 0xf;
  Bit32u pir = (x >> 4) & 1;
  Bit32u map = (x >> 5) & 7;
  Bit32u cir = (bool)pir ? 3 : civ;
  float value = regs[reg][cir];
  switch (map) {
    case 0: // UNSIGNED_IDENTITY
      return BX_MAX(0.0f, value);
    case 1: // UNSIGNED_INVERT
      return 1.0f - BX_MIN(BX_MAX(value, 0.0f), 1.0f);
    case 2: // EXPAND_NORMAL
      return 2.0f * BX_MAX(0.0f, value) - 1.0f;
    case 3: // EXPAND_NEGATE
      return -2.0f * BX_MAX(0.0f, value) + 1.0f;
    case 4: // HALF_BIAS_NORMAL
      return BX_MAX(0.0f, value) - 0.5f;
    case 5: // HALF_BIAS_NEGATE
      return -BX_MAX(0.0f, value) + 0.5f;
    default:
    case 6: // SIGNED_IDENTITY
      return value;
    case 7: // SIGNED_NEGATE
      return -value;
  }
}

void bx_geforce_c::d3d_register_combiners(gf_channel* ch, float regs[16][4], float out[4])
{
  for (Bit32u si = 0; si < ch->d3d_combiner_num_stages; si++) {
    gf_combiner_stage* s = &ch->d3d_combiner_stages[si];
    if (s->icw[0] == 0 && s->icw[1] == 0)
      continue;
    if (si == 0 || ch->d3d_combiner_unique_c0)
      for (Bit32u ci = 0; ci < 4; ci++)
        regs[1][ci] = s->const_color[0][ci];
    if (si == 0 || ch->d3d_combiner_unique_c1)
      for (Bit32u ci = 0; ci < 4; ci++)
        regs[2][ci] = s->const_color[1][ci];
    float vars[4][4];
    for (Bit32u civ = 0; civ < 4; civ++) {
      Bit32u icw = s->icw[(Bit32u)(civ == 3)];
      vars[0][civ] = rc_get_var(icw, 24, regs, civ);
      vars[1][civ] = rc_get_var(icw, 16, regs, civ);
      vars[2][civ] = rc_get_var(icw, 8, regs, civ);
      vars[3][civ] = rc_get_var(icw, 0, regs, civ);
    }
    static const float biases[] = { 0.0f, -0.5f };
    static const float scales[] = { 1.0f, 2.0f, 4.0f, 0.5f };
    Bit32u color_ocw = s->color_ocw;
    Bit32u color_cd = color_ocw & 0xf;
    Bit32u color_ab = (color_ocw >> 4) & 0xf;
    Bit32u color_muxsum = (color_ocw >> 8) & 0xf;
    bool color_cd_dot = (color_ocw & 0x00001000) != 0;
    bool color_ab_dot = (color_ocw & 0x00002000) != 0;
    Bit32u color_bias_index = (color_ocw >> 15) & 1;
    Bit32u color_scale_index = (color_ocw >> 16) & 3;
    float color_bias = biases[color_bias_index];
    float color_scale = scales[color_scale_index];
    if (color_ab != 0) {
      if (color_ab_dot) {
        float ab_dot = (vars[0][0] * vars[1][0] +
          vars[0][1] * vars[1][1] + vars[0][2] * vars[1][2] + color_bias) * color_scale;
        for (Bit32u ci = 0; ci < 3; ci++)
          regs[color_ab][ci] = ab_dot;
      } else {
        for (Bit32u ci = 0; ci < 3; ci++)
          regs[color_ab][ci] = (vars[0][ci] * vars[1][ci] + color_bias) * color_scale;
      }
    }
    if (color_cd != 0) {
      if (color_cd_dot) {
        float cd_dot = (vars[2][0] * vars[3][0] +
          vars[2][1] * vars[3][1] + vars[2][2] * vars[3][2] + color_bias) * color_scale;
        for (Bit32u ci = 0; ci < 3; ci++)
          regs[color_cd][ci] = cd_dot;
      } else {
        for (Bit32u ci = 0; ci < 3; ci++)
          regs[color_cd][ci] = (vars[2][ci] * vars[3][ci] + color_bias) * color_scale;
      }
    }
    if (color_muxsum != 0) {
      for (Bit32u ci = 0; ci < 3; ci++) {
        regs[color_muxsum][ci] = (vars[0][ci] * vars[1][ci] +
          vars[2][ci] * vars[3][ci] + color_bias) * color_scale;
      }
    }
    Bit32u alpha_ocw = s->alpha_ocw;
    Bit32u alpha_cd = alpha_ocw & 0xf;
    Bit32u alpha_ab = (alpha_ocw >> 4) & 0xf;
    Bit32u alpha_muxsum = (alpha_ocw >> 8) & 0xf;
    Bit32u alpha_bias_index = (alpha_ocw >> 15) & 1;
    Bit32u alpha_scale_index = (alpha_ocw >> 16) & 3;
    float alpha_bias = biases[alpha_bias_index];
    float alpha_scale = scales[alpha_scale_index];
    if (alpha_ab != 0)
      regs[alpha_ab][3] = (vars[0][3] * vars[1][3] + alpha_bias) * alpha_scale;
    if (alpha_cd != 0)
      regs[alpha_cd][3] = (vars[2][3] * vars[3][3] + alpha_bias) * alpha_scale;
    if (alpha_muxsum != 0) {
      regs[alpha_muxsum][3] = (vars[0][3] * vars[1][3] +
        vars[2][3] * vars[3][3] + alpha_bias) * alpha_scale;
    }
  }
  float vars[6][3];
  for (Bit32u civ = 0; civ < 3; civ++) {
    vars[4][civ] = rc_get_var(ch->d3d_combiner_final[1], 24, regs, civ);
    vars[5][civ] = rc_get_var(ch->d3d_combiner_final[1], 16, regs, civ);
  }
  for (Bit32u ci = 0; ci < 3; ci++) {
    regs[0xe][ci] = regs[5][ci] + regs[0xc][ci];
    regs[0xf][ci] = vars[4][ci] * vars[5][ci];
  }
  for (Bit32u civ = 0; civ < 3; civ++) {
    vars[0][civ] = rc_get_var(ch->d3d_combiner_final[0], 24, regs, civ);
    vars[1][civ] = rc_get_var(ch->d3d_combiner_final[0], 16, regs, civ);
    vars[2][civ] = rc_get_var(ch->d3d_combiner_final[0], 8, regs, civ);
    vars[3][civ] = rc_get_var(ch->d3d_combiner_final[0], 0, regs, civ);
  }
  out[3] = rc_get_var(ch->d3d_combiner_final[1], 8, regs, 2);
  for (Bit32u civ = 0; civ < 3; civ++) {
    out[civ] = vars[0][civ] * vars[1][civ] +
      (1.0f - vars[0][civ]) * vars[2][civ] + vars[3][civ];
  }
}

float length2(float v[2])
{
  return sqrt(v[0] * v[0] + v[1] * v[1]);
}

float length3(float v[3])
{
  return sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

float normalize(float v[3])
{
  float l = length3(v);
  float scale = 1.0f / l;
  v[0] *= scale;
  v[1] *= scale;
  v[2] *= scale;
  return l;
}

void normalize(float in[3], float out[3])
{
  float scale = 1.0f / length3(in);
  out[0] = in[0] * scale;
  out[1] = in[1] * scale;
  out[2] = in[2] * scale;
}

void compute_partials_x(float v0[4], float v1[4], float ddx[4])
{
  for (Bit32u ci = 0; ci < 4; ci++)
    ddx[ci] = v1[ci] - v0[ci];
}

void compute_partials_y(float v0[4], float v2[4], float ddy[4])
{
  for (Bit32u ci = 0; ci < 4; ci++)
    ddy[ci] = v2[ci] - v0[ci];
}

void compute_partials(float v0[3], float v1[3], float v2[3], float ddx[3], float ddy[3])
{
  for (Bit32u ci = 0; ci < 3; ci++) {
    ddx[ci] = v1[ci] - v0[ci];
    ddy[ci] = v2[ci] - v0[ci];
  }
}

float compute_lod(gf_texture* tex, float coords[3], float ddx[3], float ddy[3])
{
  float rho_x;
  float rho_y;
  if (tex->cubemap) {
    float ddx_sel[3];
    float ddy_sel[3];
    float coords_sel[3];
    float coords_abs[3];
    for (Bit32u ci = 0; ci < 3; ci++)
      coords_abs[ci] = fabs(coords[ci]);
    if (coords_abs[0] > coords_abs[1] && coords_abs[0] > coords_abs[2]) {
      coords_sel[2] = coords_abs[0];
      coords_sel[1] = -coords[1];
      ddx_sel[1] = -ddx[1];
      ddy_sel[1] = -ddy[1];
      if (coords[0] > 0.0f) {
        coords_sel[0] = -coords[2];
        ddx_sel[0] = -ddx[2];
        ddy_sel[0] = -ddy[2];
        ddx_sel[2] = ddx[0];
        ddy_sel[2] = ddy[0];
      } else {
        coords_sel[0] = coords[2];
        ddx_sel[0] = ddx[2];
        ddy_sel[0] = ddy[2];
        ddx_sel[2] = -ddx[0];
        ddy_sel[2] = -ddy[0];
      }
    } else if (coords_abs[1] > coords_abs[0] && coords_abs[1] > coords_abs[2]) {
      coords_sel[2] = coords_abs[1];
      coords_sel[0] = coords[0];
      ddx_sel[0] = ddx[0];
      ddy_sel[0] = ddy[0];
      if (coords[1] > 0.0f) {
        coords_sel[1] = coords[2];
        ddx_sel[1] = ddx[2];
        ddy_sel[1] = ddy[2];
        ddx_sel[2] = ddx[1];
        ddy_sel[2] = ddy[1];
      } else {
        coords_sel[1] = -coords[2];
        ddx_sel[1] = -ddx[2];
        ddy_sel[1] = -ddy[2];
        ddx_sel[2] = -ddx[1];
        ddy_sel[2] = -ddy[1];
      }
    } else {
      coords_sel[2] = coords_abs[2];
      coords_sel[1] = -coords[1];
      ddx_sel[1] = -ddx[1];
      ddy_sel[1] = -ddy[1];
      if (coords[2] > 0.0f) {
        coords_sel[0] = coords[0];
        ddx_sel[0] = ddx[0];
        ddy_sel[0] = ddy[0];
        ddx_sel[2] = ddx[2];
        ddy_sel[2] = ddy[2];
      } else {
        coords_sel[0] = -coords[0];
        ddx_sel[0] = -ddx[0];
        ddy_sel[0] = -ddy[0];
        ddx_sel[2] = -ddx[2];
        ddy_sel[2] = -ddy[2];
      }
    }
    float ddx_face[2];
    float ddy_face[2];
    float k = 0.5f * tex->sizes[0][0] / (coords_sel[2] * coords_sel[2]);
    ddx_face[0] = k * (coords_sel[2] * ddx_sel[0] - coords_sel[0] * ddx_sel[2]);
    ddy_face[0] = k * (coords_sel[2] * ddy_sel[0] - coords_sel[0] * ddy_sel[2]);
    ddx_face[1] = k * (coords_sel[2] * ddx_sel[1] - coords_sel[1] * ddx_sel[2]);
    ddy_face[1] = k * (coords_sel[2] * ddy_sel[1] - coords_sel[1] * ddy_sel[2]);
    rho_x = length2(ddx_face);
    rho_y = length2(ddy_face);
  } else {
    float ddx_scale[3];
    float ddy_scale[3];
    Bit32u* tex_sizes = tex->sizes[0];
    for (Bit32u ci = 0; ci < 3; ci++) {
      ddx_scale[ci] = ddx[ci] * tex_sizes[ci];
      ddy_scale[ci] = ddy[ci] * tex_sizes[ci];
    }
    rho_x = length3(ddx_scale);
    rho_y = length3(ddy_scale);
  }
  return log2(BX_MAX(rho_x, rho_y));
}

static const Bit8u pixel_shader_param_count[] = {
  0, // 0x00, NOP
  1, // 0x01, MOV
  2, // 0x02, MUL
  2, // 0x03, ADD
  3, // 0x04, MAD
  2, // 0x05, DP3
  2, // 0x06, DP4
  0, // 0x07
  2, // 0x08, MIN
  2, // 0x09, MAX
  2, // 0x0a, SLT
  2, // 0x0b, SGE
  2, // 0x0c, SLE
  2, // 0x0d, SGT
  2, // 0x0e, SNE
  2, // 0x0f, SEQ
  1, // 0x10, FRC
  1, // 0x11, FLR
  0, // 0x12, KIL
  0, // 0x13
  0, // 0x14
  1, // 0x15, DDX
  1, // 0x16, DDY
  1, // 0x17, TEX
  1, // 0x18, TXP
  3, // 0x19, TXD
  1, // 0x1a, RCP
  0, // 0x1b
  1, // 0x1c, EX2
  1, // 0x1d, LG2
  1, // 0x1e, LIT
  3, // 0x1f, LRP
  0, // 0x20
  0, // 0x21
  1, // 0x22, COS
  1, // 0x23, SIN
  0, // 0x24
  0, // 0x25
  2, // 0x26, POW
  0, // 0x27
  0, // 0x28
  0, // 0x29
  0, // 0x2a
  0, // 0x2b
  0, // 0x2c
  0, // 0x2d
  3, // 0x2e, DP2A
  2, // 0x2f, TXL
  0, // 0x30
  2, // 0x31, TXB
  0, // 0x32
  3, // 0x33, TEXBEM
  3, // 0x34, TXPBEM
  3, // 0x35, BEMLUM
  2, // 0x36, RFL
  1, // 0x37, TIMESWTEX
  2, // 0x38, DP2
  1, // 0x39, NRM
  2, // 0x3a, DIV
  0, // 0x3b
  1, // 0x3c, LIF
  0, // 0x3d
  0, // 0x3e
  0, // 0x3f
};

void bx_geforce_c::d3d_pixel_quad_shader(gf_channel* ch, float in[4][16][4],
  bool discard[4], float tmp_regs16[4][64][4], float tmp_regs32[4][64][4])
{
  static bool unknown_opcode_reported = false;
  Bit32u cc[4][4] = { { 0 } };
  for (Bit32u ii = 0; ii < ch->d3d_shader_program_size; ii++) {
    float paramsq[4][3][4];
    gf_ps_insn* insn = &ch->d3d_shader_program_cache[ii];
    Bit8u param_count = insn->op < sizeof(pixel_shader_param_count) ?
      pixel_shader_param_count[insn->op] : 0;
    for (Bit8u pi = 0; pi < param_count; pi++) {
      gf_ps_src* src = &insn->src[pi];
      if (src->reg_type == 0) {
        if (src->fp16) {
          for (Bit32u fi = 0; fi < 4; fi++)
            for (Bit32u ci = 0; ci < 4; ci++)
              paramsq[fi][pi][ci] = tmp_regs16[fi][src->tmp_index][src->swizzle[ci]];
        } else {
          for (Bit32u fi = 0; fi < 4; fi++)
            for (Bit32u ci = 0; ci < 4; ci++)
              paramsq[fi][pi][ci] = tmp_regs32[fi][src->tmp_index][src->swizzle[ci]];
        }
      } else if (src->reg_type == 1) {
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            paramsq[fi][pi][ci] = in[fi][insn->in_index][src->swizzle[ci]];
      } else if (src->reg_type == 2) {
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            paramsq[fi][pi][ci] = insn->cnst[src->swizzle[ci]];
      } else { // reg_type == 3
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            paramsq[fi][pi][ci] = 0.0f; // default case to avoid non-initialized variable warning
      }
      if (src->src_abs)
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            paramsq[fi][pi][ci] = fabs(paramsq[fi][pi][ci]);
      if (src->negate)
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            paramsq[fi][pi][ci] = -paramsq[fi][pi][ci];
    }
    bool active_mask[4];
    if (insn->cond == 7) {
      for (Bit32u fi = 0; fi < 4; fi++)
        active_mask[fi] = true;
    } else {
      for (Bit32u fi = 0; fi < 4; fi++) {
        active_mask[fi] = false;
        for (Bit32u si = 0; si < 4; si++) {
          if ((cc[fi][insn->cond_swizzle[si]] & insn->cond) != 0) {
            active_mask[fi] = true;
            break;
          }
        }
      }
    }
    float op_results[4][4];
    switch (insn->op) {
      case 0: // NOP
        break;
      case 1: // MOV
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci];
        break;
      case 2: // MUL
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] * paramsq[fi][1][ci];
        break;
      case 3: // ADD
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] + paramsq[fi][1][ci];
        break;
      case 4: // MAD
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] * paramsq[fi][1][ci] + paramsq[fi][2][ci];
        break;
      case 5: // DP3
        for (Bit32u fi = 0; fi < 4; fi++) {
          float dp3 = dot3(paramsq[fi][0], paramsq[fi][1]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = dp3;
        }
        break;
      case 6: // DP4
        for (Bit32u fi = 0; fi < 4; fi++) {
          float dp4 = dot4(paramsq[fi][0], paramsq[fi][1]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = dp4;
        }
        break;
      case 8:   // MIN
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = BX_MIN(paramsq[fi][0][ci], paramsq[fi][1][ci]);
        break;
      case 9:   // MAX
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = BX_MAX(paramsq[fi][0][ci], paramsq[fi][1][ci]);
        break;
      case 0xa: // SLT
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] < paramsq[fi][1][ci] ? 1.0f : 0.0f;
        break;
      case 0xb: // SGE
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] >= paramsq[fi][1][ci] ? 1.0f : 0.0f;
        break;
      case 0xc: // SLE
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] <= paramsq[fi][1][ci] ? 1.0f : 0.0f;
        break;
      case 0xd: // SGT
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] > paramsq[fi][1][ci] ? 1.0f : 0.0f;
        break;
      case 0xe: // SNE
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] != paramsq[fi][1][ci] ? 1.0f : 0.0f;
        break;
      case 0xf: // SEQ
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] == paramsq[fi][1][ci] ? 1.0f : 0.0f;
        break;
      case 0x10: // FRC
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] - floor(paramsq[fi][0][ci]);
        break;
      case 0x11: // FLR
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = floor(paramsq[fi][0][ci]);
        break;
      case 0x12: // KIL
        for (Bit32u fi = 0; fi < 4; fi++)
          if (active_mask[fi])
            discard[fi] = true;
        break;
      case 0x15: { // DDX
        float ddx[4];
        compute_partials_x(paramsq[0][0], paramsq[1][0], ddx);
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = ddx[ci];
        break;
      }
      case 0x16: { // DDY
        float ddy[4];
        compute_partials_y(paramsq[0][0], paramsq[2][0], ddy);
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = ddy[ci];
        break;
      }
      case 0x37: // TIMESWTEX
        for (Bit32u fi = 0; fi < 4; fi++) {
          float winv = 1.0f / in[fi][0][3];
          paramsq[fi][0][0] *= winv;
          paramsq[fi][0][1] *= winv;
          paramsq[fi][0][2] *= winv;
        }
        // fallthrough
      case 0x18: // TXP
      case 0x19: // TXD
      case 0x2f: // TXL
      case 0x31: // TXB
      case 0x17: { // TEX
        gf_texture* tex = &ch->d3d_texture[insn->tex_unit];
        if (insn->op == 0x18 /* TXP */ && !tex->cubemap) {
          for (Bit32u fi = 0; fi < 4; fi++) {
            float winv = 1.0f / paramsq[fi][0][3];
            paramsq[fi][0][0] *= winv;
            paramsq[fi][0][1] *= winv;
            paramsq[fi][0][2] *= winv;
          }
        }
        float lodq[4];
        if (insn->op == 0x2f) { // TXL
          for (Bit32u fi = 0; fi < 4; fi++)
            lodq[fi] = paramsq[fi][1][0];
        } else if (insn->op == 0x19) { // TXD
          for (Bit32u fi = 0; fi < 4; fi++)
            lodq[fi] = compute_lod(tex, paramsq[fi][0], paramsq[fi][1], paramsq[fi][2]);
        } else {
          float ddx[3];
          float ddy[3];
          compute_partials(paramsq[0][0], paramsq[1][0], paramsq[2][0], ddx, ddy);
          float lambda_base = compute_lod(tex, paramsq[0][0], ddx, ddy);
          if (insn->op == 0x31) { // TXB
            for (Bit32u fi = 0; fi < 4; fi++)
              lodq[fi] = lambda_base + paramsq[fi][1][0];
          } else {
            for (Bit32u fi = 0; fi < 4; fi++)
              lodq[fi] = lambda_base;
          }
        }
        for (Bit32u fi = 0; fi < 4; fi++) {
          if (active_mask[fi]) {
            d3d_sample_texture(ch, tex, paramsq[fi][0], lodq[fi], op_results[fi]);
            if (insn->exp_tex)
              for (Bit32u ci = 0; ci < 4; ci++)
                op_results[fi][ci] = op_results[fi][ci] * 2.0f - 1.0f;
          }
        }
        break;
      }
      case 0x34: // TXPBEM
        for (Bit32u fi = 0; fi < 4; fi++) {
          paramsq[fi][0][0] /= paramsq[fi][0][3];
          paramsq[fi][0][1] /= paramsq[fi][0][3];
        }
        // fallthrough
      case 0x33: { // TEXBEM
        float coords[4][3];
        for (Bit32u fi = 0; fi < 4; fi++) {
          coords[fi][0] = paramsq[fi][0][0] +
            paramsq[fi][1][0] * paramsq[fi][2][0] +
            paramsq[fi][1][1] * paramsq[fi][2][1];
          coords[fi][1] = paramsq[fi][0][1] +
            paramsq[fi][1][0] * paramsq[fi][2][2] +
            paramsq[fi][1][1] * paramsq[fi][2][3];
          coords[fi][2] = 0.0f;
        }
        gf_texture* tex = &ch->d3d_texture[insn->tex_unit];
        float ddx[3];
        float ddy[3];
        compute_partials(coords[0], coords[1], coords[2], ddx, ddy);
        float lod = compute_lod(tex, coords[0], ddx, ddy);
        for (Bit32u fi = 0; fi < 4; fi++) {
          if (active_mask[fi]) {
            d3d_sample_texture(ch, tex, coords[fi], lod, op_results[fi]);
            if (insn->exp_tex)
              for (Bit32u ci = 0; ci < 4; ci++)
                op_results[fi][ci] = op_results[fi][ci] * 2.0f - 1.0f;
          }
        }
        break;
      }
      case 0x1a: // RCP
        for (Bit32u fi = 0; fi < 4; fi++) {
          float rcp = 1.0f / paramsq[fi][0][0];
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = rcp;
        }
        break;
      case 0x1c: // EX2
        for (Bit32u fi = 0; fi < 4; fi++) {
          float ex2 = exp2(paramsq[fi][0][0]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = ex2;
        }
        break;
      case 0x1d: // LG2
        for (Bit32u fi = 0; fi < 4; fi++) {
          float lg2 = log2(paramsq[fi][0][0]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = lg2;
        }
        break;
      case 0x1e: // LIT
        for (Bit32u fi = 0; fi < 4; fi++)
          lit(paramsq[fi][0], op_results[fi]);
        break;
      case 0x1f: // LRP
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] * paramsq[fi][1][ci] +
              (1.0f - paramsq[fi][0][ci]) * paramsq[fi][2][ci];
        break;
      case 0x22: // COS
        for (Bit32u fi = 0; fi < 4; fi++) {
          float cosv = cos(paramsq[fi][0][0]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = cosv;
        }
        break;
      case 0x23: // SIN
        for (Bit32u fi = 0; fi < 4; fi++) {
          float sinv = sin(paramsq[fi][0][0]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = sinv;
        }
        break;
      case 0x26: // POW
        for (Bit32u fi = 0; fi < 4; fi++) {
          float powv = pow(paramsq[fi][0][0], paramsq[fi][1][0]);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = powv;
        }
        break;
      case 0x2e: // DP2A
        for (Bit32u fi = 0; fi < 4; fi++) {
          float dp2a = 0.0f;
          for (Bit32u ci = 0; ci < 2; ci++)
            dp2a += paramsq[fi][0][ci] * paramsq[fi][1][ci];
          dp2a += paramsq[fi][2][0];
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = dp2a;
        }
        break;
      case 0x35: // BEMLUM
        for (Bit32u fi = 0; fi < 4; fi++) {
          float lum_adj = clamp(paramsq[fi][1][2] * paramsq[fi][2][2] + paramsq[fi][2][3], 0.0f, 1.0f);
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] * lum_adj;
        }
        break;
      case 0x36: // RFL
        for (Bit32u fi = 0; fi < 4; fi++) {
          reflection(paramsq[fi][0], paramsq[fi][1], op_results[fi]);
          op_results[fi][3] = 0.0f; // ignored
        }
        break;
      case 0x38: // DP2
        for (Bit32u fi = 0; fi < 4; fi++) {
          float dp2 = 0.0f;
          for (Bit32u ci = 0; ci < 2; ci++)
            dp2 += paramsq[fi][0][ci] * paramsq[fi][1][ci];
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = dp2;
        }
        break;
      case 0x39: // NRM
        for (Bit32u fi = 0; fi < 4; fi++) {
          normalize(paramsq[fi][0], op_results[fi]);
          op_results[fi][3] = 0.0f;
        }
        break;
      case 0x3a: // DIV
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = paramsq[fi][0][ci] / paramsq[fi][1][0];
        break;
      case 0x3c: // LIF
        for (Bit32u fi = 0; fi < 4; fi++) {
          op_results[fi][0] = 1.0f;
          op_results[fi][1] = paramsq[fi][0][1];
          op_results[fi][2] = paramsq[fi][0][1] > 0.0f ? exp2(paramsq[fi][0][3]) : 0.0f;
          op_results[fi][3] = 1.0f;
        }
        break;
      default:
        for (Bit32u fi = 0; fi < 4; fi++)
          for (Bit32u ci = 0; ci < 4; ci++)
            op_results[fi][ci] = 0.5f;
        if (!unknown_opcode_reported) {
          BX_ERROR(("Pixel shader: unknown opcode 0x%02x", insn->op));
          unknown_opcode_reported = true;
        }
        break;
    }
    for (Bit32u fi = 0; fi < 4; fi++) {
      if (active_mask[fi]) {
        if (insn->set_cc) {
          for (Bit32u ci = 0; ci < 4; ci++) {
            if (op_results[fi][ci] < 0.0f)
              cc[fi][ci] = 1;
            else if (op_results[fi][ci] == 0.0f)
              cc[fi][ci] = 2;
            else
              cc[fi][ci] = 4;
          }
        }
        if (insn->op != 0 && !insn->no_dst) {
          for (Bit32u ci = 0; ci < 4; ci++) {
            if ((insn->mask & (1 << ci)) != 0) {
              float value = op_results[fi][ci] * insn->dst_scale;
              if (insn->saturate) {
                if (value < 0.0f)
                  value = 0.0f;
                else if (value > 1.0f)
                  value = 1.0f;
              }
              if (insn->dst_fp16)
                tmp_regs16[fi][insn->dst_tmp_reg][ci] = value;
              else
                tmp_regs32[fi][insn->dst_tmp_reg][ci] = value;
            }
          }
        }
      }
    }
  }
}

float blend_equation(Bit16u equation, float src, float src_factor, float dst, float dst_factor)
{
  switch (equation) {
    case 0x0001: // ADD
    case 0x8006: // FUNC_ADD
    default:
      return src * src_factor + dst * dst_factor;
    case 0x0002: // SUBTRACT
    case 0x800a: // FUNC_SUBTRACT
      return src * src_factor - dst * dst_factor;
    case 0x0003: // REV_SUBTRACT
    case 0x800b: // FUNC_REVERSE_SUBTRACT
      return dst * dst_factor - src * src_factor;
    case 0x0004: // MIN
    case 0x8007: // MIN
      return BX_MIN(src, dst);
    case 0x0005: // MAX
    case 0x8008: // MAX
      return BX_MAX(src, dst);
  }
}

float blend_factor(Bit16u factor, float src_rgb, float src_a,
                   float dst_rgb, float dst_a, float const_rgb, float const_a)
{
  switch (factor) {
    case 0x0000: // ZERO
    case 0x1001: // ZERO
      return 0.0f;
    case 0x0001: // ONE
    case 0x1002: // ONE
      return 1.0f;
    case 0x0300: // SRC_COLOR
    case 0x1003: // SRC_COLOR
      return src_rgb;
    case 0x0301: // ONE_MINUS_SRC_COLOR
    case 0x1004: // INV_SRC_COLOR
      return 1.0f - src_rgb;
    case 0x0302: // SRC_ALPHA
    case 0x1005: // SRC_ALPHA
      return src_a;
    case 0x0303: // ONE_MINUS_SRC_ALPHA
    case 0x1006: // INV_SRC_ALPHA
      return 1.0f - src_a;
    case 0x0304: // DST_ALPHA
    case 0x1007: // DEST_ALPHA
      return dst_a;
    case 0x0305: // ONE_MINUS_DST_ALPHA
    case 0x1008: // INV_DEST_ALPHA
      return 1.0f - dst_a;
    case 0x0306: // DST_COLOR
    case 0x1009: // DEST_COLOR
      return dst_rgb;
    case 0x0307: // ONE_MINUS_DST_COLOR
    case 0x100a: // INV_DEST_COLOR
      return 1.0f - dst_rgb;
    case 0x0308: // SRC_ALPHA_SATURATE
    case 0x100b: // SRC_ALPHA_SAT
      return BX_MIN(src_a, 1.0f - dst_a);
    case 0x8001: // CONSTANT_COLOR
    case 0x100e: // BLEND_FACTOR
      return const_rgb;
    case 0x8002: // ONE_MINUS_CONSTANT_COLOR
    case 0x100f: // INV_BLEND_FACTOR
      return 1.0f - const_rgb;
    case 0x8003: // CONSTANT_ALPHA
      return const_a;
    case 0x8004: // ONE_MINUS_CONSTANT_ALPHA
      return 1.0f - const_a;
    default:
      return 0.5f;
  }
}

bool compare(Bit32u func, Bit32u val1, Bit32u val2)
{
  switch (func) {
    case 1:
    case 0x200: // NEVER
      return false;
    case 2:
    case 0x201: // LESS
    default:
      return val1 < val2;
    case 3:
    case 0x202: // EQUAL
      return val1 == val2;
    case 4:
    case 0x203: // LEQUAL
      return val1 <= val2;
    case 5:
    case 0x204: // GREATER
      return val1 > val2;
    case 6:
    case 0x205: // NOTEQUAL
      return val1 != val2;
    case 7:
    case 0x206: // GEQUAL
      return val1 >= val2;
    case 8:
    case 0x207: // ALWAYS
      return true;
  }
}

void position_to_view3(gf_channel* ch, float p[3], float pt[3])
{
  float* m = ch->d3d_model_view_matrix[0];
  pt[0] = p[0] * m[0]  + p[1] * m[1]  + p[2] * m[2]  + p[3] * m[3];
  pt[1] = p[0] * m[4]  + p[1] * m[5]  + p[2] * m[6]  + p[3] * m[7];
  pt[2] = p[0] * m[8]  + p[1] * m[9]  + p[2] * m[10] + p[3] * m[11];
}

void position_to_view4(gf_channel* ch, float p[4], float pt[4])
{
  float* m = ch->d3d_model_view_matrix[0];
  pt[0] = p[0] * m[0]  + p[1] * m[1]  + p[2] * m[2]  + p[3] * m[3];
  pt[1] = p[0] * m[4]  + p[1] * m[5]  + p[2] * m[6]  + p[3] * m[7];
  pt[2] = p[0] * m[8]  + p[1] * m[9]  + p[2] * m[10] + p[3] * m[11];
  pt[3] = p[0] * m[12] + p[1] * m[13] + p[2] * m[14] + p[3] * m[15];
}

void normal_to_view(gf_channel* ch, float n[3], float nt[3])
{
  float* m = ch->d3d_inverse_model_view_matrix;
  nt[0] = n[0] * m[0] + n[1] * m[1] + n[2] * m[2];
  nt[1] = n[0] * m[4] + n[1] * m[5] + n[2] * m[6];
  nt[2] = n[0] * m[8] + n[1] * m[9] + n[2] * m[10];
  if (ch->d3d_normalize_enable)
    normalize(nt);
}

void bx_geforce_c::d3d_triangle(gf_channel* ch, Bit32u base)
{
  if (ch->d3d_shade_mode == 0x00001d00) { // FLAT
    float (*v_pr)[4] = ch->d3d_vertex_data[ch->d3d_vertex_index - 1];
    for (Bit32u vi = 0; vi < 3; vi++) {
      float (*v_in)[4] = ch->d3d_vertex_data[(vi + base) & 3];
      for (Bit32u ci = 0; ci < 4; ci++) {
        v_in[ch->d3d_attrib_in_color[0]][ci] = v_pr[ch->d3d_attrib_in_color[0]][ci];
        v_in[ch->d3d_attrib_in_normal][ci] = v_pr[ch->d3d_attrib_in_normal][ci];
      }
    }
  }
  float vs_out[3][16][4];
  for (Bit32u vi = 0; vi < 3; vi++) {
    float (*v_out)[4] = vs_out[vi];
    float (*v_in)[4] = ch->d3d_vertex_data[(vi + base) & 3];
    if ((ch->d3d_transform_execution_mode & 3) != 0) {
      d3d_vertex_shader(ch, v_in, v_out);
    } else {
      float* p = v_out[0];
      for (Bit32u ci = 0; ci < 4; ci++)
        p[ci] = v_in[0][ci];
      float* color_out[2] = {
        v_out[ch->d3d_attrib_out_color[0]],
        v_out[ch->d3d_attrib_out_color[1]]
      };
      float* color_in[2] = {
        v_in[ch->d3d_attrib_in_color[0]],
        v_in[ch->d3d_attrib_in_color[1]]
      };
      if (ch->d3d_lighting_enable) {
        color_out[0][3] = ch->d3d_material_factor[3];
        for (Bit32u ci = 0; ci < 3; ci++) {
          switch (ch->d3d_color_material_ambient) {
            case 0:
            default:
              color_out[0][ci] = ch->d3d_scene_ambient_color[ci];
              break;
            case 1:
              color_out[0][ci] = color_in[0][ci] * ch->d3d_material_factor[ci];
              break;
            case 2:
              color_out[0][ci] = color_in[1][ci] * ch->d3d_material_factor[ci];
              break;
          }
          color_out[1][ci] = 0.0f;
        }
        float nt[3];
        float* n = v_in[ch->d3d_attrib_in_normal];
        normal_to_view(ch, n, nt);
        float pt[3];
        position_to_view3(ch, p, pt);
        for (Bit32u light_index = 0; light_index < 8; light_index++) {
          Bit32u light_type = (ch->d3d_light_enable_mask >> (light_index * 2)) & 3;
          if (light_type == 0)
            continue;
          float n_dot_ld;
          float n_dot_hv;
          float att;
          gf_light* light = &ch->d3d_light[light_index];
          if (light_type == 1) {
            n_dot_ld = dot3(nt, light->inf_direction);
            if (ch->d3d_local_viewer) {
              float ed[3];
              for (Bit32u ci = 0; ci < 3; ci++)
                ed[ci] = ch->d3d_eye_position[ci] - pt[ci];
              normalize(ed);
              float hv[3];
              hv[0] = light->inf_direction[0] + ed[0];
              hv[1] = light->inf_direction[1] + ed[1];
              hv[2] = light->inf_direction[2] + ed[2];
              normalize(hv);
              n_dot_hv = dot3(nt, hv);
            } else {
              n_dot_hv = dot3(nt, light->inf_half_vector);
            }
            att = 1.0f;
          } else {
            float ld[3];
            for (Bit32u ci = 0; ci < 3; ci++)
              ld[ci] = light->local_position[ci] - pt[ci];
            float d = normalize(ld);
            n_dot_ld = dot3(nt, ld);
            float hv[3];
            if (ch->d3d_local_viewer) {
              float ed[3];
              for (Bit32u ci = 0; ci < 3; ci++)
                ed[ci] = ch->d3d_eye_position[ci] - pt[ci];
              normalize(ed);
              hv[0] = ld[0] + ed[0];
              hv[1] = ld[1] + ed[1];
              hv[2] = ld[2] + ed[2];
            } else {
              hv[0] = ld[0];
              hv[1] = ld[1];
              hv[2] = ld[2] + 1.0f;
            }
            normalize(hv);
            n_dot_hv = dot3(nt, hv);
            att = 1.0f / (
              light->local_attenuation[0] +
              light->local_attenuation[1] * d +
              light->local_attenuation[2] * d * d);
            if (light_type == 3) {
              float rho = -dot3(light->spot_direction, ld);
              if (rho > light->spot_direction[3])
                continue;
            }
          }
          if (n_dot_ld < 0.0f)
            n_dot_ld = 0.0f;
          for (Bit32u ci = 0; ci < 3; ci++) {
            float ambient = light->ambient_color[ci];
            float diffuse = att * light->diffuse_color[ci] * n_dot_ld;
            if (ch->d3d_color_material_ambient == 1)
              ambient *= color_in[0][ci];
            else if (ch->d3d_color_material_ambient == 2)
              ambient *= color_in[1][ci];
            if (ch->d3d_color_material_diffuse == 1)
              diffuse *= color_in[0][ci];
            else if (ch->d3d_color_material_diffuse == 2)
              diffuse *= color_in[1][ci];
            color_out[0][ci] += ambient + diffuse;
          }
          if (n_dot_hv < 0.0f)
            n_dot_hv = 0.0f;
          if (n_dot_hv != 0.0f) {
            float pf = pow(n_dot_hv, ch->d3d_specular_power);
            for (Bit32u ci = 0; ci < 3; ci++) {
              color_out[ch->d3d_separate_specular][ci] +=
                att * light->specular_color[ci] * pf;
            }
          }
        }
      } else {
        for (Bit32u ci = 0; ci < 4; ci++) {
          color_out[0][ci] = color_in[0][ci];
          color_out[1][ci] = 0.0f;
        }
      }
      for (Bit32u i = 0; i < ch->d3d_tex_coord_count; i++) {
        float* tc = v_out[ch->d3d_attrib_out_tex_coord[i]];
        for (int comp_index = 0; comp_index < 4; comp_index++) {
          Bit32u texgen = ch->d3d_texgen[i][comp_index];
          switch (texgen) {
            case 0x0000:   // disabled
              tc[comp_index] = v_in[
                ch->d3d_attrib_in_tex_coord[i]][comp_index];
              break;
            case 0x2400: { // EYE_LINEAR
              float pt[4];
              position_to_view4(ch, p, pt);
              tc[comp_index] = dot4(ch->d3d_texgen_plane[i][comp_index], pt);
              break;
            }
            case 0x2401:   // OBJECT_LINEAR
              tc[comp_index] = dot4(ch->d3d_texgen_plane[i][comp_index], p);
              break;
            case 0x2402:   // SPHERE_MAP
            case 0x8512: { // REFLECTION_MAP
              float nt[3];
              float* n = v_in[ch->d3d_attrib_in_normal];
              normal_to_view(ch, n, nt);
              float pt[3];
              position_to_view3(ch, p, pt);
              float u[3];
              normalize(pt, u);
              float r[3];
              float ntu = dot3(nt, u);
              r[0] = u[0] - 2 * nt[0] * ntu;
              r[1] = u[1] - 2 * nt[1] * ntu;
              r[2] = u[2] - 2 * nt[2] * ntu;
              if (texgen == 0x2402) { // SPHERE_MAP
                float m = 2 * sqrt(r[0] * r[0] + r[1] * r[1] + (r[2] + 1.0f) * (r[2] + 1.0f));
                if (comp_index < 2)
                  tc[comp_index] = r[comp_index] / m + 0.5f;
                else
                  tc[comp_index] = 0.0f;
              } else {
                if (comp_index < 3)
                  tc[comp_index] = r[comp_index];
                else
                  tc[comp_index] = 0.0f;
              }
              break;
            }
            case 0x8511: { // NORMAL_MAP
              if (comp_index < 3) {
                float* n = v_in[ch->d3d_attrib_in_normal];
                float* r = &ch->d3d_inverse_model_view_matrix[comp_index * 4];
                tc[comp_index] = dot3(n, r);
              } else
                tc[comp_index] = 0.0f;
              break;
            }
            default:       // not implemented
              tc[comp_index] = 0.5f;
              break;
          }
        }
        if (ch->d3d_texture_matrix_enable[i]) {
          float ttc[4];
          float* m = ch->d3d_texture_matrix[i];
          ttc[0] = tc[0] * m[0]  + tc[1] * m[1]  + tc[2] * m[2]  + tc[3] * m[3];
          ttc[1] = tc[0] * m[4]  + tc[1] * m[5]  + tc[2] * m[6]  + tc[3] * m[7];
          ttc[2] = tc[0] * m[8]  + tc[1] * m[9]  + tc[2] * m[10] + tc[3] * m[11];
          ttc[3] = tc[0] * m[12] + tc[1] * m[13] + tc[2] * m[14] + tc[3] * m[15];
          for (int comp_index = 0; comp_index < 4; comp_index++)
            tc[comp_index] = ttc[comp_index];
        }
      }
      if (ch->d3d_fog_enable) {
        float fog_dist;
        switch (ch->d3d_fog_gen_mode) {
          case 0:   // SPEC_ALPHA
            fog_dist = v_in[ch->d3d_attrib_in_color[1]][3];
            break;
          case 1: { // RADIAL
            float pt[3];
            position_to_view3(ch, p, pt);
            fog_dist = length3(pt);
            break;
          }
          case 2:   // PLANAR
          case 3: { // ABS_PLANAR
            float* m = ch->d3d_model_view_matrix[0];
            fog_dist = p[0] * m[8] + p[1] * m[9] + p[2] * m[10] + p[3] * m[11];
            if (ch->d3d_fog_gen_mode == 3) // ABS_PLANAR
              fog_dist = fabs(fog_dist);
            break;
          }
          default:  // not implemented
            fog_dist = 3.0f;
            break;
        }
        v_out[ch->d3d_attrib_out_fogc][0] = fog_dist;
      }
      if (ch->d3d_view_matrix_enable == 0 ||
          ch->d3d_view_matrix_enable == 2 ||
          ch->d3d_view_matrix_enable == 6) {
        float tp[4];
        float* m = ch->d3d_composite_matrix;
        tp[0] = p[0] * m[0]  + p[1] * m[1]  + p[2] * m[2]  + p[3] * m[3];
        tp[1] = p[0] * m[4]  + p[1] * m[5]  + p[2] * m[6]  + p[3] * m[7];
        tp[2] = p[0] * m[8]  + p[1] * m[9]  + p[2] * m[10] + p[3] * m[11];
        tp[3] = p[0] * m[12] + p[1] * m[13] + p[2] * m[14] + p[3] * m[15];
        for (int comp_index = 0; comp_index < 4; comp_index++)
          p[comp_index] = tp[comp_index];
      }
    }
    for (Bit32u i = 0; i < 2; i++) {
      if (ch->d3d_attrib_out_enable[i]) {
        float* color = v_out[ch->d3d_attrib_out_color[i]];
        for (Bit32u ci = 0; ci < 4; ci++)
          color[ci] = BX_MIN(BX_MAX(color[ci], 0.0f), 1.0f);
      }
    }
  }

  // back-transform
  if ((ch->d3d_transform_execution_mode & 3) != 0 &&
      (ch->d3d_transform_execution_mode & 4) == 0 &&
      ch->d3d_card_type == 0x20) {
    for (Bit32u vi = 0; vi < 3; vi++) {
      for (Bit32u ci = 0; ci < 3; ci++)
        vs_out[vi][0][ci] = (vs_out[vi][0][ci] - ch->d3d_viewport_offset[ci]) * vs_out[vi][0][3];
    }
  }

  bool clipped[3];
  Bit32u clip_count = 0;
  float clip_thresh = ch->d3d_card_type <= 0x20 ?
    ch->d3d_viewport_offset[2] - ch->d3d_clip_min : 1.0f;
  for (int v = 0; v < 3; v++) {
    clipped[v] = vs_out[v][0][2] < -vs_out[v][0][3] * clip_thresh;
    if (clipped[v])
      clip_count++;
  }
  if (clip_count == 0)
    d3d_triangle_clipped(ch, vs_out[0], vs_out[1], vs_out[2]);
  else if (clip_count == 3)
    return;
  else {
    Bit32u intersection_index = 0;
    float intersections[2][16][4];
    for (int v0 = 0; v0 < 3; v0++) {
      Bit32u v1 = (v0 + 1) % 3;
      if (clipped[v0] != clipped[v1]) {
        float k = vs_out[v1][0][2] + vs_out[v1][0][3] * clip_thresh;
        float t = k / (k - vs_out[v0][0][2] - vs_out[v0][0][3] * clip_thresh);
        float omt = 1.0f - t;
        for (int a = 0; a < 16; a++) {
          for (int comp_index = 0; comp_index < 4; comp_index++) {
            intersections[intersection_index][a][comp_index] =
              t * vs_out[v0][a][comp_index] + omt * vs_out[v1][a][comp_index];
          }
        }
        intersection_index++;
      }
    }
    if (clip_count == 2) {
      if (!clipped[0])
        d3d_triangle_clipped(ch, vs_out[0], intersections[0], intersections[1]);
      else if (!clipped[1])
        d3d_triangle_clipped(ch, intersections[0], vs_out[1], intersections[1]);
      else
        d3d_triangle_clipped(ch, intersections[1], intersections[0], vs_out[2]);
    } else {
      if (clipped[0]) {
        d3d_triangle_clipped(ch, intersections[0], vs_out[1], vs_out[2]);
        d3d_triangle_clipped(ch, intersections[1], intersections[0], vs_out[2]);
      } else if (clipped[1]) {
        d3d_triangle_clipped(ch, vs_out[0], intersections[0], vs_out[2]);
        d3d_triangle_clipped(ch, intersections[0], intersections[1], vs_out[2]);
      } else {
        d3d_triangle_clipped(ch, vs_out[0], vs_out[1], intersections[0]);
        d3d_triangle_clipped(ch, vs_out[0], intersections[0], intersections[1]);
      }
    }
  }
}

void bx_geforce_c::d3d_clip_to_screen(gf_channel* ch, float pos_clip[4], float pos_screen[4])
{
  pos_screen[3] = 1.0f / pos_clip[3];
  if (((ch->d3d_transform_execution_mode & 3) != 0 &&
       (ch->d3d_transform_execution_mode & 0x100) == 0 &&
       ch->d3d_card_type >= 0x35) ||
      ((ch->d3d_transform_execution_mode & 3) != 0 &&
       (ch->d3d_transform_execution_mode & 4) == 0 && // back-transform
       ch->d3d_card_type == 0x20) ||
      (ch->d3d_transform_execution_mode & 3) == 0) {
    for (int i = 0; i < 3; i++) {
      pos_screen[i] = pos_clip[i] * pos_screen[3];
      if ((ch->d3d_view_matrix_enable & 1) != 0) {
        pos_screen[i] *= ch->d3d_model_view_matrix[1][i];
        pos_screen[i] += ch->d3d_model_view_matrix[1][i + 4];
      } else {
        if (ch->d3d_card_type >= 0x35)
          pos_screen[i] *= ch->d3d_viewport_scale[i];
        pos_screen[i] += ch->d3d_viewport_offset[i];
      }
    }
    pos_screen[0] += ch->d3d_window_offset_x;
    pos_screen[1] += ch->d3d_window_offset_y;
  } else {
    for (int i = 0; i < 3; i++)
      pos_screen[i] = pos_clip[i];
  }
}

void bx_geforce_c::d3d_triangle_clipped(gf_channel* ch, float v0[16][4], float v1[16][4], float v2[16][4])
{
  float sp0[4], sp1[4], sp2[4];
  d3d_clip_to_screen(ch, v0[0], sp0);
  d3d_clip_to_screen(ch, v1[0], sp1);
  d3d_clip_to_screen(ch, v2[0], sp2);
  double b012 = edge_function(sp0, sp1, sp2);
  bool front_face_cw = ch->d3d_front_face == 0x00000900;
  bool clockwise = b012 > 0.0;
  bool front_face = (clockwise != ch->d3d_triangle_flip) == front_face_cw;
  if (ch->d3d_cull_face_enable) {
    if ((ch->d3d_cull_face == 0x00000405 && !front_face) ||
        (ch->d3d_cull_face == 0x00000404 && front_face) ||
        (ch->d3d_cull_face == 0x00000408))
      return;
  }
  Bit32u surf_x1 = ch->d3d_clip_horizontal & 0xFFFF;
  Bit32u surf_y1 = ch->d3d_clip_vertical & 0xFFFF;
  Bit32u surf_x2 = surf_x1 + (ch->d3d_clip_horizontal >> 16);
  Bit32u surf_y2 = surf_y1 + (ch->d3d_clip_vertical >> 16);
  Bit32s tri_x1 = BX_MIN(BX_MIN(sp0[0], sp1[0]), sp2[0]);
  Bit32s tri_y1 = BX_MIN(BX_MIN(sp0[1], sp1[1]), sp2[1]);
  Bit32s tri_x2 = BX_MAX(BX_MAX(sp0[0], sp1[0]), sp2[0]);
  Bit32s tri_y2 = BX_MAX(BX_MAX(sp0[1], sp1[1]), sp2[1]);
  Bit32u draw_x1 = BX_MIN(BX_MAX(tri_x1, (Bit32s)surf_x1), (Bit32s)surf_x2);
  Bit32u draw_y1 = BX_MIN(BX_MAX(tri_y1, (Bit32s)surf_y1), (Bit32s)surf_y2);
  Bit32u draw_x2 = BX_MIN(BX_MAX(tri_x2 + 1, (Bit32s)surf_x1), (Bit32s)surf_x2);
  Bit32u draw_y2 = BX_MIN(BX_MAX(tri_y2 + 1, (Bit32s)surf_y1), (Bit32s)surf_y2);
  if (draw_x2 < draw_x1 || draw_y2 < draw_y1)
    return; // overflow
  Bit32u draw_width = draw_x2 - draw_x1;
  Bit32u draw_height = draw_y2 - draw_y1;
  if (!d3d_window_clip(ch, &draw_x1, &draw_y1, &draw_width, &draw_height))
    return;
  if (!d3d_viewport_clip(ch, &draw_x1, &draw_y1, &draw_width, &draw_height))
    return;
  if (!d3d_scissor_clip(ch, &draw_x1, &draw_y1, &draw_width, &draw_height))
    return;
  Bit32u draw_offset_color_base = ch->d3d_surface_color_offset +
    draw_y1 * ch->d3d_surface_pitch_color + draw_x1 * ch->d3d_color_bytes;
  Bit32u draw_offset_zeta_base = ch->d3d_surface_zeta_offset +
    draw_y1 * ch->d3d_surface_pitch_zeta + draw_x1 * ch->d3d_depth_bytes;
  Bit32u redraw_offset = dma_lin_lookup(ch->d3d_color_obj, draw_offset_color_base) -
    BX_GEFORCE_THIS disp_offset;
  bool interpolate[16];
  for (int a = 0; a < 16; a++) {
    bool result = false;
    for (int comp_index = 0; comp_index < 4; comp_index++) {
      result |= v0[a][comp_index] != v1[a][comp_index];
      result |= v1[a][comp_index] != v2[a][comp_index];
    }
    interpolate[a] = result;
  }
  float ps_in[4][16][4];
  float rc_regs[4][16][4];
  float fog_factor = 1.0f;
  for (Bit32u fi = 0; fi < 4; fi++) {
    ps_in[fi][3][1] = fog_factor;
    rc_regs[fi][3][3] = fog_factor;
    for (Bit32u ci = 0; ci < 3; ci++)
      rc_regs[fi][3][ci] = ch->d3d_fog_color[ci];
  }
  for (Bit32u i = 0; i < 2; i++)
    if (!interpolate[ch->d3d_attrib_out_color[i]])
      for (Bit32u fi = 0; fi < 4; fi++)
        for (Bit32u ci = 0; ci < 4; ci++)
          ps_in[fi][i + 1][ci] = v0[ch->d3d_attrib_out_color[i]][ci];
  for (Bit32u i = 0; i < ch->d3d_tex_coord_count; i++)
    if (!interpolate[ch->d3d_attrib_out_tex_coord[i]])
      for (Bit32u fi = 0; fi < 4; fi++)
        for (Bit32u ci = 0; ci < 4; ci++)
          ps_in[fi][i + 4][ci] = v0[ch->d3d_attrib_out_tex_coord[i]][ci];
  double b012inv = 1.0 / b012;
  bool stencil_test_enable = ch->d3d_stencil_test_enable && ch->d3d_depth_bytes != 2;
  bool zstencil_enable = ch->d3d_depth_test_enable || stencil_test_enable;
  bool ps_enable = ch->d3d_shader_program_size != 0;
  bool rc_enable = ch->d3d_combiner_num_stages != 0;
  float ps_tmp_regs16[4][64][4];
  float ps_tmp_regs32[4][64][4];
  float (*ps_tmp_regs_exp)[64][4] = ps_tmp_regs16;
  if (ps_enable && ((ch->d3d_shader_control & 0x00000040) != 0))
    ps_tmp_regs_exp = ps_tmp_regs32;
  double b0[4];
  double b1[4];
  double b2[4];
  float z[4];
  bool discard[4];
  for (Bit32u qy = 0; qy < draw_height; qy += 2) {
    for (Bit32u qx = 0; qx < draw_width; qx += 2) {
      float xy[4][2];
      for (Bit32u fi = 0; fi < 4; fi++) {
        discard[fi] = false;
        Bit32u x = qx + (fi & 1);
        Bit32u y = qy + (fi >> 1);
        xy[fi][0] = draw_x1 + x + 0.5f;
        xy[fi][1] = draw_y1 + y + 0.5f;
        if (x >= draw_width || y >= draw_height)
          discard[fi] = true;
        b0[fi] = edge_function(sp1, sp2, xy[fi]);
        b1[fi] = edge_function(sp2, sp0, xy[fi]);
        b2[fi] = edge_function(sp0, sp1, xy[fi]);
        if (clockwise) {
          if (b0[fi] < 0.0 || b1[fi] < 0.0 || b2[fi] < 0.0)
            discard[fi] = true;
        } else {
          if (b0[fi] > 0.0 || b1[fi] > 0.0 || b2[fi] > 0.0)
            discard[fi] = true;
        }
        b0[fi] *= b012inv;
        b1[fi] *= b012inv;
        b2[fi] *= b012inv;
        z[fi] = sp0[2] * b0[fi] + sp1[2] * b1[fi] + sp2[2] * b2[fi];
        if (z[fi] > ch->d3d_clip_max)
          discard[fi] = true;
      }
      if (discard[0] && discard[1] && discard[2] && discard[3])
        continue;
      Bit32u z_new[4];
      Bit8u stencils[4];
      Bit32u draw_offset_zeta[4];
      for (Bit32u fi = 0; fi < 4; fi++) {
        Bit8u stencil = 0x00;
        if (zstencil_enable && !discard[fi]) {
          Bit32u z_prev;
          Bit32u x = qx + (fi & 1);
          Bit32u y = qy + (fi >> 1);
          draw_offset_zeta[fi] = ch->d3d_swizzled ? ch->d3d_surface_zeta_offset +
            swizzle(x + draw_x1, y + draw_y1, 0, ch->d3d_swz_width, ch->d3d_swz_height, 1) * ch->d3d_depth_bytes :
            draw_offset_zeta_base + y * ch->d3d_surface_pitch_zeta + x * ch->d3d_depth_bytes;
          if (ch->d3d_depth_bytes == 2)
            z_prev = dma_read16(ch->d3d_zeta_obj, draw_offset_zeta[fi]);
          else {
            Bit32u zstencil = dma_read32(ch->d3d_zeta_obj, draw_offset_zeta[fi]);
            z_prev = zstencil >> 8;
            stencil = (Bit8u)zstencil;
          }
          bool depth_test_pass;
          if (ch->d3d_depth_test_enable) {
            if (ch->d3d_card_type <= 0x20)
              z_new[fi] = z[fi];
            else if (ch->d3d_depth_bytes == 2)
              z_new[fi] = z[fi] * 65535.0f;
            else
              z_new[fi] = z[fi] * 16777215.0f;
            depth_test_pass = compare(ch->d3d_depth_func, z_new[fi], z_prev);
          } else
            depth_test_pass = true;
          if (stencil_test_enable) {
            bool stencil_test_pass = compare(ch->d3d_stencil_func,
              ch->d3d_stencil_func_ref & ch->d3d_stencil_func_mask,
              stencil & ch->d3d_stencil_func_mask);
            Bit32u stencil_op;
            if (stencil_test_pass) {
              if (depth_test_pass)
                stencil_op = ch->d3d_stencil_op_dppass;
              else
                stencil_op = ch->d3d_stencil_op_dpfail;
            } else {
              stencil_op = ch->d3d_stencil_op_sfail;
            }
            switch (stencil_op) {
              case 1:      // KEEP
              case 0x1e00: // KEEP
              default:
                break;
              case 2:      // ZERO
              case 0x0000: // ZERO
                stencil = 0x00;
                break;
              case 3:      // REPLACE
              case 0x1e01: // REPLACE
                stencil = ch->d3d_stencil_func_ref;
                break;
              case 4:      // INCRSAT
              case 0x1e02: // INCR
                if (stencil < 0xff)
                  stencil++;
                break;
              case 5:      // DECRSAT
              case 0x1e03: // DECR
                if (stencil > 0x00)
                  stencil--;
                break;
              case 6:      // INVERT
              case 0x150a: // INVERT
                stencil = ~stencil;
                break;
              case 7:      // INCR
              case 0x8507: // INCR_WRAP
                stencil++;
                break;
              case 8:      // DECR
              case 0x8508: // DECR_WRAP
                stencil--;
                break;
            }
            if (stencil_op != 0x1e00) {
              stencil &= ch->d3d_stencil_mask;
              dma_write8(ch->d3d_zeta_obj, draw_offset_zeta[fi], stencil);
            }
            if (!stencil_test_pass)
              discard[fi] = true;
          }
          stencils[fi] = stencil;
          if (!depth_test_pass)
            discard[fi] = true;
        }
        ps_in[fi][0][3] = sp0[3] * b0[fi] + sp1[3] * b1[fi] + sp2[3] * b2[fi];
        double winv = 1.0 / ps_in[fi][0][3];
        b0[fi] *= sp0[3] * winv;
        b1[fi] *= sp1[3] * winv;
        b2[fi] *= sp2[3] * winv;
        for (int i = 0; i < 2; i++) {
          if (interpolate[ch->d3d_attrib_out_color[i]]) {
            for (int comp_index = 0; comp_index < 4; comp_index++) {
              ps_in[fi][i + 1][comp_index] =
                v0[ch->d3d_attrib_out_color[i]][comp_index] * b0[fi] +
                v1[ch->d3d_attrib_out_color[i]][comp_index] * b1[fi] +
                v2[ch->d3d_attrib_out_color[i]][comp_index] * b2[fi];
            }
          }
        }
        for (Bit32u i = 0; i < ch->d3d_tex_coord_count; i++) {
          if (interpolate[ch->d3d_attrib_out_tex_coord[i]]) {
            for (int comp_index = 0; comp_index < 4; comp_index++) {
              ps_in[fi][i + 4][comp_index] =
                v0[ch->d3d_attrib_out_tex_coord[i]][comp_index] * b0[fi] +
                v1[ch->d3d_attrib_out_tex_coord[i]][comp_index] * b1[fi] +
                v2[ch->d3d_attrib_out_tex_coord[i]][comp_index] * b2[fi];
            }
          }
        }
        for (int comp_index = 0; comp_index < 4; comp_index++)
          ps_tmp_regs16[fi][0][comp_index] = ps_in[fi][1][comp_index];
        if (ch->d3d_fog_enable) {
          float fog_dist =
            v0[ch->d3d_attrib_out_fogc][0] * b0[fi] +
            v1[ch->d3d_attrib_out_fogc][0] * b1[fi] +
            v2[ch->d3d_attrib_out_fogc][0] * b2[fi];
          switch (ch->d3d_fog_mode) {
            case 0x2601: // LINEAR
              fog_factor = ch->d3d_fog_params[1] *
                fog_dist + ch->d3d_fog_params[0] - 1.0f;
              break;
            case 0x804:  // LINEAR_ABS
              fog_factor = ch->d3d_fog_params[1] *
                fabs(fog_dist) + ch->d3d_fog_params[0] - 1.0f;
              break;
            case 0x800:  // EXP
              fog_factor = exp2(16.0f * (ch->d3d_fog_params[1] *
                fog_dist + ch->d3d_fog_params[0] - 1.5f));
              break;
            case 0x802:  // EXP_ABS
              fog_factor = exp2(16.0f * (ch->d3d_fog_params[1] *
                fabs(fog_dist) + ch->d3d_fog_params[0] - 1.5f));
              break;
            case 0x801:  // EXP2
              fog_factor = exp(-pow(4.709f * (ch->d3d_fog_params[1] *
                fog_dist + ch->d3d_fog_params[0] - 1.5f), 2.0f));
              break;
            case 0x803:  // EXP2_ABS
              fog_factor = exp(-pow(4.709f * (ch->d3d_fog_params[1] *
                fabs(fog_dist) + ch->d3d_fog_params[0] - 1.5f), 2.0f));
              break;
            default:     // not implemented
              fog_factor = 0.5f;
              break;
          }
          if (fog_factor < 0.0f)
            fog_factor = 0.0f;
          if (fog_factor > 1.0f)
            fog_factor = 1.0f;
          if (ps_enable)
            ps_in[fi][3][1] = fog_factor;
          if (rc_enable)
            rc_regs[fi][3][3] = fog_factor;
        }
      }
      if (ps_enable) {
        for (Bit32u fi = 0; fi < 4; fi++) {
          ps_in[fi][0][0] = xy[fi][0] - ch->d3d_window_offset_x;
          ps_in[fi][0][1] = ch->d3d_viewport_height - (xy[fi][1] - ch->d3d_window_offset_y);
          ps_in[fi][0][2] = 0.0f;
          // eye-ray vector for texm3x3vspec
          ps_in[fi][15][0] = ps_in[fi][5][3];
          ps_in[fi][15][1] = ps_in[fi][6][3];
          ps_in[fi][15][2] = ps_in[fi][7][3];
          // It may be needed to clear all of them
          for (Bit32u ci = 0; ci < 4; ci++)
            ps_tmp_regs32[fi][0][ci] = 0.0f;
        }
        d3d_pixel_quad_shader(ch, ps_in, discard, ps_tmp_regs16, ps_tmp_regs32);
        if (rc_enable)
          for (Bit32u fi = 0; fi < 4; fi++)
            for (Bit32u ri = 0; ri < 8; ri++)
              for (Bit32u ci = 0; ci < 4; ci++)
                rc_regs[fi][ri + 8][ci] = ps_tmp_regs16[fi][ri][ci];
      }
      if (rc_enable) {
        for (Bit32u fi = 0; fi < 4; fi++) {
          for (Bit32u ci = 0; ci < 4; ci++) {
            rc_regs[fi][0][ci] = 0.0f;
            rc_regs[fi][4][ci] = ps_in[fi][1][ci];
            rc_regs[fi][5][ci] = ps_in[fi][2][ci];
          }
          rc_regs[fi][0xe][3] = 0.0f;
          rc_regs[fi][0xf][3] = 0.0f;
        }
        if (!ps_enable) {
          float uv[4][2] = { { 0.0f } };
          for (Bit32u t = 0; t < ch->d3d_tex_coord_count; t++) {
            float coords[4][3];
            Bit32u tex_shader_op = ch->d3d_tex_shader_op[t];
            switch (tex_shader_op) {
              case 0x00:   // NONE
                break;
              case 0x01:   // PROJECT2D
              case 0x02:   // PROJECT3D
              case 0x03: { // CUBEMAP
                gf_texture* tex = &ch->d3d_texture[t];
                for (Bit32u fi = 0; fi < 4; fi++) {
                  float* in_coords = ps_in[fi][4 + t];
                  coords[fi][0] = in_coords[0];
                  coords[fi][1] = in_coords[1];
                  coords[fi][2] = in_coords[2];
                  if (!tex->cubemap) {
                    float winv = 1.0f / in_coords[3];
                    coords[fi][0] *= winv;
                    coords[fi][1] *= winv;
                    coords[fi][2] *= winv;
                  }
                }
                float ddx[3];
                float ddy[3];
                compute_partials(coords[0], coords[1], coords[2], ddx, ddy);
                float lod = compute_lod(tex, coords[0], ddx, ddy);
                for (Bit32u fi = 0; fi < 4; fi++)
                  d3d_sample_texture(ch, tex, coords[fi], lod, rc_regs[fi][8 + t]);
                break;
              }
              case 0x06:   // BUMPENVMAP
              case 0x07: { // BUMPENVMAP_LUM
                gf_texture* tex = &ch->d3d_texture[t];
                for (Bit32u fi = 0; fi < 4; fi++) {
                  float* in_coords = ps_in[fi][4 + t];
                  float* prev_color = rc_regs[fi][8 + ch->d3d_tex_shader_previous[t]];
                  coords[fi][0] = in_coords[0] / in_coords[3] +
                    tex->bem_matrix[0] * prev_color[2] +
                    tex->bem_matrix[3] * prev_color[1];
                  coords[fi][1] = in_coords[1] / in_coords[3] +
                    tex->bem_matrix[1] * prev_color[2] +
                    tex->bem_matrix[2] * prev_color[1];
                  coords[fi][2] = 0.0f;
                }
                float ddx[3];
                float ddy[3];
                compute_partials(coords[0], coords[1], coords[2], ddx, ddy);
                float lod = compute_lod(tex, coords[0], ddx, ddy);
                for (Bit32u fi = 0; fi < 4; fi++)
                  d3d_sample_texture(ch, tex, coords[fi], lod, rc_regs[fi][8 + t]);
                if (tex_shader_op == 0x07) { // BUMPENVMAP_LUM
                  for (Bit32u fi = 0; fi < 4; fi++) {
                    float* prev_color = rc_regs[fi][8 + ch->d3d_tex_shader_previous[t]];
                    float lum_adj = clamp(prev_color[0] * tex->lum_scale + tex->lum_offset, 0.0f, 1.0f);
                    for (Bit32u ci = 0; ci < 4; ci++) {
                      rc_regs[fi][8 + t][ci] *= lum_adj;
                    }
                  }
                }
                break;
              }
              case 0x0c: { // DOT_RFLCT_SPEC
                for (Bit32u fi = 0; fi < 4; fi++) {
                  float* input_tex = rc_regs[fi][8 + ch->d3d_tex_shader_previous[t]];
                  float w = dot3(ps_in[fi][4 + t], input_tex, ch->d3d_tex_shader_dotmapping[t]);
                  float n[3] = { uv[fi][0], uv[fi][1], w };
                  float e[3] = { ps_in[fi][4 + 1][3], ps_in[fi][4 + 2][3], ps_in[fi][4 + 3][3] };
                  reflection(n, e, coords[fi]);
                }
                gf_texture* tex = &ch->d3d_texture[t];
                float ddx[3];
                float ddy[3];
                compute_partials(coords[0], coords[1], coords[2], ddx, ddy);
                float lod = compute_lod(tex, coords[0], ddx, ddy);
                for (Bit32u fi = 0; fi < 4; fi++)
                  d3d_sample_texture(ch, tex, coords[fi], lod, rc_regs[fi][8 + t]);
                break;
              }
              case 0x09:   // DOT_ST
              case 0x11: { // DOTPRODUCT
                for (Bit32u fi = 0; fi < 4; fi++) {
                  float* input_tex = rc_regs[fi][8 + ch->d3d_tex_shader_previous[t]];
                  uv[fi][t == 1 ? 0 : 1] = dot3(ps_in[fi][4 + t], input_tex, ch->d3d_tex_shader_dotmapping[t]);
                }
                if (tex_shader_op == 0x09) { // DOT_ST
                  for (Bit32u fi = 0; fi < 4; fi++) {
                    coords[fi][0] = uv[fi][0];
                    coords[fi][1] = uv[fi][1];
                    coords[fi][2] = 0.0f;
                  }
                  gf_texture* tex = &ch->d3d_texture[t];
                  float ddx[3];
                  float ddy[3];
                  compute_partials(coords[0], coords[1], coords[2], ddx, ddy);
                  float lod = compute_lod(tex, coords[0], ddx, ddy);
                  for (Bit32u fi = 0; fi < 4; fi++)
                    d3d_sample_texture(ch, tex, coords[fi], lod, rc_regs[fi][8 + t]);
                }
                break;
              }
              default: {   // not implemented
                for (Bit32u fi = 0; fi < 4; fi++) {
                  float* color = rc_regs[fi][8 + t];
                  color[0] = 0.0f;
                  color[1] = 0.5f;
                  color[2] = 0.5f;
                  color[3] = 1.0f;
                }
                break;
              }
            }
          }
        }
        for (Bit32u fi = 0; fi < 4; fi++)
          d3d_register_combiners(ch, rc_regs[fi], ps_tmp_regs_exp[fi][0]);
      }
      for (Bit32u fi = 0; fi < 4; fi++) {
        if (discard[fi])
          continue;
        float a = BX_MIN(BX_MAX(ps_tmp_regs_exp[fi][0][3], 0.0f), 1.0f);
        if (ch->d3d_alpha_test_enable) {
          if (!compare(ch->d3d_alpha_func, (Bit32u)(a * 255.0f), ch->d3d_alpha_ref))
            continue;
        }
        Bit32u x = qx + (fi & 1);
        Bit32u y = qy + (fi >> 1);
        Bit32u draw_offset_color = ch->d3d_swizzled ? ch->d3d_surface_color_offset +
          swizzle(x + draw_x1, y + draw_y1, 0, ch->d3d_swz_width, ch->d3d_swz_height, 1) * ch->d3d_color_bytes :
          draw_offset_color_base + y * ch->d3d_surface_pitch_color + x * ch->d3d_color_bytes;
        float r = BX_MIN(BX_MAX(ps_tmp_regs_exp[fi][0][0], 0.0f), 1.0f);
        float g = BX_MIN(BX_MAX(ps_tmp_regs_exp[fi][0][1], 0.0f), 1.0f);
        float b = BX_MIN(BX_MAX(ps_tmp_regs_exp[fi][0][2], 0.0f), 1.0f);
        if (ch->d3d_blend_enable) {
          float sr = r;
          float sg = g;
          float sb = b;
          float sa = a;
          float dr, dg, db, da;
          if (ch->d3d_color_bytes == 2) {
            Bit16u color = dma_read16(ch->d3d_color_obj, draw_offset_color);
            dr = ((color >> 11) & 0x1f) / 31.0f;
            dg = ((color >> 5) & 0x3f) / 63.0f;
            db = ((color >> 0) & 0x1f) / 31.0f;
            da = 1.0f;
          } else if (ch->d3d_color_bytes == 4) {
            Bit32u color = dma_read32(ch->d3d_color_obj, draw_offset_color);
            dr = ((color >> 16) & 0xff) / 255.0f;
            dg = ((color >> 8) & 0xff) / 255.0f;
            db = ((color >> 0) & 0xff) / 255.0f;
            da = ((color >> 24) & 0xff) / 255.0f;
          } else {
            Bit8u color = dma_read8(ch->d3d_color_obj, draw_offset_color);
            dr = 0.0f;
            dg = 0.0f;
            db = color / 255.0f;
            da = 1.0f;
          }
          r = blend_equation(ch->d3d_blend_equation_rgb,
                sr, blend_factor(ch->d3d_blend_sfactor_rgb, sr, sa, dr, da,
                                 ch->d3d_blend_color[0], ch->d3d_blend_color[3]),
                dr, blend_factor(ch->d3d_blend_dfactor_rgb, sr, sa, dr, da,
                                 ch->d3d_blend_color[0], ch->d3d_blend_color[3]));
          g = blend_equation(ch->d3d_blend_equation_rgb,
                sg, blend_factor(ch->d3d_blend_sfactor_rgb, sg, sa, dg, da,
                                 ch->d3d_blend_color[1], ch->d3d_blend_color[3]),
                dg, blend_factor(ch->d3d_blend_dfactor_rgb, sg, sa, dg, da,
                                 ch->d3d_blend_color[1], ch->d3d_blend_color[3]));
          b = blend_equation(ch->d3d_blend_equation_rgb,
                sb, blend_factor(ch->d3d_blend_sfactor_rgb, sb, sa, db, da,
                                 ch->d3d_blend_color[2], ch->d3d_blend_color[3]),
                db, blend_factor(ch->d3d_blend_dfactor_rgb, sb, sa, db, da,
                                 ch->d3d_blend_color[2], ch->d3d_blend_color[3]));
          a = blend_equation(ch->d3d_blend_equation_alpha,
                sa, blend_factor(ch->d3d_blend_sfactor_alpha, sa, sa, da, da,
                                 ch->d3d_blend_color[3], ch->d3d_blend_color[3]),
                da, blend_factor(ch->d3d_blend_dfactor_alpha, sa, sa, da, da,
                                 ch->d3d_blend_color[3], ch->d3d_blend_color[3]));
          r = BX_MIN(BX_MAX(r, 0.0f), 1.0f);
          g = BX_MIN(BX_MAX(g, 0.0f), 1.0f);
          b = BX_MIN(BX_MAX(b, 0.0f), 1.0f);
          a = BX_MIN(BX_MAX(a, 0.0f), 1.0f);
        }
        if (ch->d3d_color_mask != 0) {
          if (ch->d3d_color_bytes == 2) {
            Bit8u r5 = r * 31.0f + 0.5f;
            Bit8u g6 = g * 63.0f + 0.5f;
            Bit8u b5 = b * 31.0f + 0.5f;
            Bit16u color = b5 << 0 | g6 << 5 | r5 << 11;
            if (ch->d3d_color_mask == 0x01010101) {
              dma_write16(ch->d3d_color_obj, draw_offset_color, color);
            } else {
              Bit16u dstcolor = dma_read16(ch->d3d_color_obj, draw_offset_color);
              dstcolor &= ~ch->d3d_color_mask_565;
              dstcolor |= color & ch->d3d_color_mask_565;
              dma_write16(ch->d3d_color_obj, draw_offset_color, dstcolor);
            }
          } else if (ch->d3d_color_bytes == 4) {
            Bit8u r8 = r * 255.0f + 0.5f;
            Bit8u g8 = g * 255.0f + 0.5f;
            Bit8u b8 = b * 255.0f + 0.5f;
            Bit8u a8 = a * 255.0f + 0.5f;
            Bit32u color = b8 << 0 | g8 << 8 | r8 << 16 | a8 << 24;
            if (ch->d3d_color_mask == 0x01010101) {
              dma_write32(ch->d3d_color_obj, draw_offset_color, color);
            } else {
              Bit32u dstcolor = dma_read32(ch->d3d_color_obj, draw_offset_color);
              dstcolor &= ~ch->d3d_color_mask_8888;
              dstcolor |= color & ch->d3d_color_mask_8888;
              dma_write32(ch->d3d_color_obj, draw_offset_color, dstcolor);
            }
          } else {
            Bit8u color = b * 255.0f + 0.5f;
            dma_write8(ch->d3d_color_obj, draw_offset_color, color);
          }
        }
        if (ch->d3d_depth_test_enable && ch->d3d_depth_write_enable) {
          if (ch->d3d_depth_bytes == 2)
            dma_write16(ch->d3d_zeta_obj, draw_offset_zeta[fi], z_new[fi]);
          else
            dma_write32(ch->d3d_zeta_obj, draw_offset_zeta[fi], (z_new[fi] << 8) | stencils[fi]);
        }
      }
    }
  }
  if (!ch->d3d_swizzled)
    BX_GEFORCE_THIS redraw_area_nd(redraw_offset, draw_width, draw_height);
}

void bx_geforce_c::d3d_process_vertex(gf_channel* ch, bool immediate)
{
  if (immediate) {
    for (Bit32u ai = 0; ai < ch->d3d_attrib_count; ai++) {
      for (Bit32u ci = 0; ci < 4; ci++) {
        ch->d3d_vertex_data[ch->d3d_vertex_index][ai][ci] =
          ch->d3d_vertex_data_imm[ai][ci];
      }
    }
  }
  if (ch->d3d_vertex_data_array_format_homogeneous[0]) {
    float* p = ch->d3d_vertex_data[ch->d3d_vertex_index][0];
    p[3] = 1.0f / p[3];
    p[0] *= p[3];
    p[1] *= p[3];
    p[2] *= p[3];
  }
  ch->d3d_vertex_index++;
  switch (ch->d3d_begin_end) {
    case 5:      // TRIANGLES
    case 0x1012: // TRIANGLELIST
    case 0x101a:
      if (ch->d3d_vertex_index == 3) {
        d3d_triangle(ch, 0);
        ch->d3d_vertex_index = 0;
      }
      break;
    case 6:      // TRIANGLE_STRIP
      if (ch->d3d_vertex_index == 3 || ch->d3d_primitive_done) {
        d3d_triangle(ch, 0);
        ch->d3d_primitive_done = true;
        ch->d3d_triangle_flip = !ch->d3d_triangle_flip;
        if (ch->d3d_vertex_index == 3)
          ch->d3d_vertex_index = 0;
      }
      break;
    case 7:      // TRIANGLE_FAN
    case 0xa:    // POLYGON
    case 0x1015:
    case 0x1017:
      if (ch->d3d_vertex_index == 3 || ch->d3d_primitive_done) {
        d3d_triangle(ch, 0);
        ch->d3d_primitive_done = true;
        ch->d3d_triangle_flip = !ch->d3d_triangle_flip;
        if (ch->d3d_vertex_index == 3)
          ch->d3d_vertex_index = 1;
      }
      break;
    case 8:      // QUADS
      if (ch->d3d_vertex_index == 4) {
        d3d_triangle(ch, 0);
        d3d_triangle(ch, 2);
        ch->d3d_vertex_index = 0;
      }
      break;
    case 9:      // QUAD_STRIP
      if (ch->d3d_vertex_index == 4 ||
          (ch->d3d_vertex_index == 2 && ch->d3d_primitive_done)) {
        if (ch->d3d_vertex_index == 4) {
          d3d_triangle(ch, 0);
          ch->d3d_triangle_flip = true;
          d3d_triangle(ch, 1);
          ch->d3d_triangle_flip = false;
          ch->d3d_primitive_done = true;
          ch->d3d_vertex_index = 0;
        } else {
          d3d_triangle(ch, 2);
          ch->d3d_triangle_flip = true;
          d3d_triangle(ch, 3);
          ch->d3d_triangle_flip = false;
        }
      }
      break;
    default:     // not implemented
      ch->d3d_vertex_index = 0;
      break;
  }
}

void unpack_attribute(Bit32u value, bool d3d, float comp[4])
{
  if (d3d) {
    comp[0] = ((value >> (2 * 8)) & 0xff) / 255.0f;
    comp[1] = ((value >> (1 * 8)) & 0xff) / 255.0f;
    comp[2] = ((value >> (0 * 8)) & 0xff) / 255.0f;
    comp[3] = ((value >> (3 * 8)) & 0xff) / 255.0f;
  } else {
    for (Bit32u i = 0; i < 4; i++)
      comp[i] = ((value >> (i * 8)) & 0xff) / 255.0f;
  }
}

void bx_geforce_c::d3d_load_vertex(gf_channel* ch, Bit32u index)
{
  Bit32u index_adj = ch->d3d_vertex_data_base_index + index;
  for (Bit32u ai = 0; ai < ch->d3d_attrib_count; ai++) {
    Bit32u comp_count = ch->d3d_vertex_data_array_format_size[ai];
    if (comp_count != 0) {
      Bit32u array_offset = ch->d3d_vertex_data_array_offset[ai];
      Bit32u array_obj = array_offset & 0x80000000 ?
        ch->d3d_vertex_b_obj : ch->d3d_vertex_a_obj;
      array_offset &= 0x7fffffff;
      array_offset -= ramin_read32(array_obj) >> 20; // why?
      Bit32u attrib_stride = ch->d3d_vertex_data_array_format_stride[ai];
      array_offset += index_adj * attrib_stride;
      ch->d3d_vertex_data[ch->d3d_vertex_index][ai][2] = 0.0f;
      ch->d3d_vertex_data[ch->d3d_vertex_index][ai][3] = 1.0f;
      Bit32u format_type = ch->d3d_vertex_data_array_format_type[ai];
      if ((format_type == 0 || format_type == 4) && comp_count == 4) {
        Bit32u value = dma_read32(array_obj, array_offset);
        unpack_attribute(value, format_type == 0,
          ch->d3d_vertex_data[ch->d3d_vertex_index][ai]);
      } else if (format_type == 5 && comp_count == 2) {
        Bit32u value = dma_read32(array_obj, array_offset);
        ch->d3d_vertex_data[ch->d3d_vertex_index][ai][0] = (float)(Bit16s)value;
        ch->d3d_vertex_data[ch->d3d_vertex_index][ai][1] = (float)(Bit16s)(value >> 16);
      } else {
        for (Bit32u ci = 0; ci < comp_count; ci++) {
          Bit32u ui32 = dma_read32(array_obj, array_offset + ci * 4);
          ch->d3d_vertex_data[ch->d3d_vertex_index][ai][ci] = uint32_as_float(ui32);
        }
      }
    } else {
      for (Bit32u ci = 0; ci < 4; ci++) {
        ch->d3d_vertex_data[ch->d3d_vertex_index][ai][ci] =
          ch->d3d_vertex_data_imm[ai][ci];
      }
    }
  }
  d3d_process_vertex(ch, false);
}

void bx_geforce_c::update_color_bytes_s2d(gf_channel* ch)
{
  if (ch->s2d_color_fmt == 0x1)        // Y8
    ch->s2d_color_bytes = 1;
  else if (ch->s2d_color_fmt == 0x2 || // X1R5G5B5_Z1R5G5B5
           ch->s2d_color_fmt == 0x4 || // R5G6B5
           ch->s2d_color_fmt == 0x5)   // Y16
    ch->s2d_color_bytes = 2;
  else if (ch->s2d_color_fmt == 0x6 || // X8R8G8B8_Z8R8G8B8
           ch->s2d_color_fmt == 0x7 || // X8R8G8B8_O8R8G8B8
           ch->s2d_color_fmt == 0xA || // A8R8G8B8
           ch->s2d_color_fmt == 0xB)   // Y32
    ch->s2d_color_bytes = 4;
  else {
    BX_ERROR(("unknown 2d surface color format: 0x%02x",
      ch->s2d_color_fmt));
  }
}

void bx_geforce_c::update_color_bytes_ifc(gf_channel* ch)
{
  BX_GEFORCE_THIS update_color_bytes(
    ch->s2d_color_fmt, ch->ifc_color_fmt,
    &ch->ifc_color_bytes);
}

void bx_geforce_c::update_color_bytes_sifc(gf_channel* ch)
{
  BX_GEFORCE_THIS update_color_bytes(
    ch->s2d_color_fmt, ch->sifc_color_fmt,
    &ch->sifc_color_bytes);
}

void bx_geforce_c::update_color_bytes_tfc(gf_channel* ch)
{
  BX_GEFORCE_THIS update_color_bytes(
    ch->s2d_color_fmt, ch->tfc_color_fmt,
    &ch->tfc_color_bytes);
}

void bx_geforce_c::update_color_bytes_iifc(gf_channel* ch)
{
  BX_GEFORCE_THIS update_color_bytes(0,
    ch->iifc_color_fmt, &ch->iifc_color_bytes);
}

void bx_geforce_c::update_color_bytes(Bit32u s2d_color_fmt, Bit32u color_fmt, Bit32u* color_bytes)
{
  if (s2d_color_fmt == 1) // Y8
    *color_bytes = 1; // hack
  else if (color_fmt == 1 || // R5G6B5
           color_fmt == 2 || // A1R5G5B5
           color_fmt == 3)   // X1R5G5B5
    *color_bytes = 2;
  else if (color_fmt == 4 || // A8R8G8B8
           color_fmt == 5)   // X8R8G8B8
    *color_bytes = 4;
  else
    BX_ERROR(("unknown color format: 0x%02x", color_fmt));
}


void bx_geforce_c::clip_mh_yx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->clip_x = (Bit16u)param;
  ch->clip_y = param >> 16;
}

void bx_geforce_c::clip_mh_height_width(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->clip_width = (Bit16u)param;
  ch->clip_height = param >> 16;
}


void bx_geforce_c::m2mf_mh_src(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_src = param;
}

void bx_geforce_c::m2mf_mh_dst(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_dst = param;
}

void bx_geforce_c::m2mf_mh_src_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_src_offset = param;
}

void bx_geforce_c::m2mf_mh_dst_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_dst_offset = param;
}

void bx_geforce_c::m2mf_mh_src_pitch(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_src_pitch = param;
}

void bx_geforce_c::m2mf_mh_dst_pitch(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_dst_pitch = param;
}

void bx_geforce_c::m2mf_mh_line_length(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_line_length = param;
}

void bx_geforce_c::m2mf_mh_line_count(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_line_count = param;
}

void bx_geforce_c::m2mf_mh_format(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_format = param;
}

void bx_geforce_c::m2mf_mh_buffer_notify(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->m2mf_buffer_notify = param;
  m2mf(ch);
  Bit32u notifier = ch->schs[subc].notifier;
  if ((ramin_read32(notifier) & 0xFF) == 0x30) {
    BX_DEBUG(("M2MF notify skipped"));
  } else {
    BX_DEBUG(("M2MF notify 0x%08x", notifier));
    dma_write64(notifier, 0x10 + 0x0, get_current_time());
    dma_write32(notifier, 0x10 + 0x8, 0);
    dma_write32(notifier, 0x10 + 0xC, 0);
  }
}


void bx_geforce_c::rop_mh_rop(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->rop = param;
}


void bx_geforce_c::patt_mh_format(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->patt_format = param;
}

void bx_geforce_c::patt_mh_shape(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->patt_shape = param;
}

void bx_geforce_c::patt_mh_type_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->patt_type_color = param == 2;
}

void bx_geforce_c::patt_mh_bg_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->patt_bg_color = param;
}

void bx_geforce_c::patt_mh_fg_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->patt_fg_color = param;
}

void bx_geforce_c::patt_mh_data_mono(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (ch->patt_format == 1) {
    for (Bit32u i = 0; i < 32; i++)
      ch->patt_data_mono[i + (method & 1) * 32] = 1 << (i ^ 7) & param;
  } else { // patt_format == 2
    for (Bit32u i = 0; i < 32; i++)
      ch->patt_data_mono[i + (method & 1) * 32] = 1 << i & param;
  }
}

void bx_geforce_c::patt_mh_data_color8(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = (method - 0x100) * 4;
  ch->patt_data_color[i] = param & 0xFF;
  ch->patt_data_color[i + 1] = (param >> 8) & 0xFF;
  ch->patt_data_color[i + 2] = (param >> 16) & 0xFF;
  ch->patt_data_color[i + 3] = param >> 24;
}

void bx_geforce_c::patt_mh_data_color16(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = (method - 0x140) * 2;
  ch->patt_data_color[i] = param & 0xFFFF;
  ch->patt_data_color[i + 1] = param >> 16;
}

void bx_geforce_c::patt_mh_data_color32(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->patt_data_color[method - 0x1c0] = param;
}


void bx_geforce_c::gdi_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_operation = param;
}

void bx_geforce_c::gdi_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_color_fmt = param;
}

void bx_geforce_c::gdi_mh_mono_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_mono_fmt = param;
}

void bx_geforce_c::gdi_mh_rect_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_rect_color = param;
}

void bx_geforce_c::gdi_mh_rect_xy(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_rect_xy = param;
}

void bx_geforce_c::gdi_mh_rect_wh(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_rect_wh = param;
  gdi_fillrect(ch, false);
}

void bx_geforce_c::gdi_mh_clip_yx0(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_clip_yx0 = param;
}

void bx_geforce_c::gdi_mh_clip_yx1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_clip_yx1 = param;
}

void bx_geforce_c::gdi_mh_rect_yx0(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_rect_yx0 = param;
}

void bx_geforce_c::gdi_mh_rect_yx1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_rect_yx1 = param;
  gdi_fillrect(ch, true);
}

void bx_geforce_c::gdi_mh_fg_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_fg_color = param;
}

void bx_geforce_c::gdi_mh_image_swh(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_image_swh = param;
}

void bx_geforce_c::gdi_mh_image_xy(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_image_xy = param;
  Bit32u width = ch->gdi_image_swh & 0xFFFF;
  Bit32u height = ch->gdi_image_swh >> 16;
  Bit32u wordCount = ALIGN(width * height, 32) >> 5;
  if (ch->gdi_words != nullptr)
    delete[] ch->gdi_words;
  ch->gdi_words_ptr = 0;
  ch->gdi_words_left = wordCount;
  ch->gdi_words = new Bit32u[wordCount];
}

void bx_geforce_c::gdi_mh_blit0(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_words[ch->gdi_words_ptr++] = param;
  ch->gdi_words_left--;
  if (!ch->gdi_words_left) {
    gdi_blit(ch, 0);
    delete[] ch->gdi_words;
    ch->gdi_words = nullptr;
  }
}

void bx_geforce_c::gdi_mh_bg_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_bg_color = param;
}

void bx_geforce_c::gdi_mh_image_dwh(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_image_dwh = param;
}

void bx_geforce_c::gdi_mh_blit1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->gdi_words[ch->gdi_words_ptr++] = param;
  ch->gdi_words_left--;
  if (!ch->gdi_words_left) {
    gdi_blit(ch, 1);
    delete[] ch->gdi_words;
    ch->gdi_words = nullptr;
  }
}


void bx_geforce_c::swzs_mh_img_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->swzs_img_obj = param;
}

void bx_geforce_c::swzs_mh_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->swzs_fmt = param;
  ch->swzs_width = 1 << ((param >> 16) & 0xff);
  ch->swzs_height = 1 << (param >> 24);
  Bit32u color_fmt = param & 0xffff;
  if (color_fmt == 1)          // Y8
    ch->swzs_color_bytes = 1;
  else if (color_fmt == 2 ||   // X1R5G5B5_Z1R5G5B5
            color_fmt == 4)     // R5G6B5
    ch->swzs_color_bytes = 2;
  else if (color_fmt == 0x6 || // X8R8G8B8_Z8R8G8B8
            color_fmt == 0xA || // A8R8G8B8
            color_fmt == 0xB)   // Y32
    ch->swzs_color_bytes = 4;
  else {
    BX_ERROR(("unknown swizzled surface color format: 0x%02x", color_fmt));
  }
}

void bx_geforce_c::swzs_mh_ofs(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->swzs_ofs = param;
}


void bx_geforce_c::chroma_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->chroma_color_fmt = param;
}

void bx_geforce_c::chroma_mh_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->chroma_color = param;
}


void bx_geforce_c::lin_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_operation = param;
}

void bx_geforce_c::lin_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_color_fmt = param;
}

void bx_geforce_c::lin_mh_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_color = param;
}

void bx_geforce_c::lin_mh_yx0(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_x0 = (Bit16s)param;
  ch->lin_y0 = (Bit16s)(param >> 16);
}

void bx_geforce_c::lin_mh_yx1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_x1 = (Bit16s)param;
  ch->lin_y1 = (Bit16s)(param >> 16);
  lin(ch);
}

void bx_geforce_c::lin_mh_x0(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_x0 = (Bit32s)param;
}

void bx_geforce_c::lin_mh_y0(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_y0 = (Bit32s)param;
}

void bx_geforce_c::lin_mh_x1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_x1 = (Bit32s)param;
}

void bx_geforce_c::lin_mh_y1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_y1 = (Bit32s)param;
  lin(ch);
}

void bx_geforce_c::lin_mh_yx1_poly(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_x0 = ch->lin_x1;
  ch->lin_y0 = ch->lin_y1;
  ch->lin_x1 = (Bit16s)param;
  ch->lin_y1 = (Bit16s)(param >> 16);
  lin(ch);
}

void bx_geforce_c::lin_mh_x1_poly(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_x0 = ch->lin_x1;
  ch->lin_x1 = (Bit32s)param;
}

void bx_geforce_c::lin_mh_y1_poly(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->lin_y0 = ch->lin_y1;
  ch->lin_y1 = (Bit32s)param;
  lin(ch);
}


void bx_geforce_c::rect_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->rect_operation = param;
}

void bx_geforce_c::rect_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->rect_color_fmt = param;
}

void bx_geforce_c::rect_mh_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->rect_color = param;
}

void bx_geforce_c::rect_mh_yx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->rect_yx = param;
}

void bx_geforce_c::rect_mh_hw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->rect_hw = param;
  rect(ch);
}


void bx_geforce_c::blit_mh_color_key_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->blit_color_key_enable = (ramin_read32(param) & 0xFF) != 0x30;
}

void bx_geforce_c::blit_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->blit_operation = param;
}

void bx_geforce_c::blit_mh_syx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->blit_syx = param;
}

void bx_geforce_c::blit_mh_dyx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->blit_dyx = param;
}

void bx_geforce_c::blit_mh_hw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->blit_hw = param;
  copyarea(ch);
}


void bx_geforce_c::ifc_mh_color_key_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_color_key_enable = (ramin_read32(param) & 0xFF) != 0x30;
}

void bx_geforce_c::ifc_mh_clip_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_clip_enable = (ramin_read32(param) & 0xFF) != 0x30;
}

void bx_geforce_c::ifc_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_operation = param;
}

void bx_geforce_c::ifc_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_color_fmt = param;
  update_color_bytes_ifc(ch);
  ch->ifc_pixels_per_word = (ch->ifc_color_bytes != 0) ? (4 / ch->ifc_color_bytes) : 0;
}

void bx_geforce_c::ifc_mh_ofs_yx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_x = 0;
  ch->ifc_y = 0;
  ch->ifc_ofs_x = param & 0xFFFF;
  ch->ifc_ofs_y = param >> 16;
  ch->ifc_draw_offset = ch->s2d_ofs_dst +
    ch->ifc_ofs_y * ch->s2d_pitch_dst + ch->ifc_ofs_x * ch->s2d_color_bytes;
  ch->ifc_redraw_offset = dma_lin_lookup(ch->s2d_img_dst,
    ch->ifc_draw_offset) - BX_GEFORCE_THIS disp_offset;
}

void bx_geforce_c::ifc_mh_dst_height_width(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_dst_width = param & 0xFFFF;
  ch->ifc_dst_height = param >> 16;
  ch->ifc_clip_x0 = 0;
  ch->ifc_clip_y0 = 0;
  ch->ifc_clip_x1 = ch->ifc_dst_width;
  ch->ifc_clip_y1 = ch->ifc_dst_height;
  if (ch->ifc_clip_enable) {
    Bit32s clipx0 = ch->clip_x - ch->ifc_ofs_x;
    Bit32s clipy0 = ch->clip_y - ch->ifc_ofs_y;
    Bit32s clipx1 = clipx0 + ch->clip_width;
    Bit32s clipy1 = clipy0 + ch->clip_height;
    ch->ifc_clip_x0 = BX_MAX((Bit32s)ch->ifc_clip_x0, clipx0);
    ch->ifc_clip_y0 = BX_MAX((Bit32s)ch->ifc_clip_y0, clipy0);
    ch->ifc_clip_x1 = BX_MIN((Bit32s)ch->ifc_clip_x1, clipx1);
    ch->ifc_clip_y1 = BX_MIN((Bit32s)ch->ifc_clip_y1, clipy1);
  }
}

void bx_geforce_c::ifc_mh_src_height_width(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->ifc_src_width = param & 0xFFFF;
  ch->ifc_src_height = param >> 16;
}

void bx_geforce_c::ifc_mh_ifc(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ifc(ch, param);
}


void bx_geforce_c::s2d_mh_img_src(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->s2d_locked = true;
  ch->s2d_img_src = param;
}

void bx_geforce_c::s2d_mh_img_dst(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->s2d_locked = true;
  ch->s2d_img_dst = param;
}

void bx_geforce_c::s2d_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->s2d_locked = true;
  ch->s2d_color_fmt = param;
  Bit32u s2d_color_bytes_prev = ch->s2d_color_bytes;
  update_color_bytes_s2d(ch);
  if (ch->s2d_color_bytes != s2d_color_bytes_prev &&
    (ch->s2d_color_bytes == 1 || s2d_color_bytes_prev == 1)) {
    update_color_bytes_ifc(ch);
    update_color_bytes_sifc(ch);
    update_color_bytes_tfc(ch);
  }
}

void bx_geforce_c::s2d_mh_pitch(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->s2d_locked = true;
  ch->s2d_pitch_src = param & 0xFFFF;
  ch->s2d_pitch_dst = param >> 16;
}

void bx_geforce_c::s2d_mh_ofs_src(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->s2d_locked = true;
  ch->s2d_ofs_src = param;
}

void bx_geforce_c::s2d_mh_ofs_dst(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->s2d_locked = true;
  ch->s2d_ofs_dst = param;
}


void bx_geforce_c::iifc_mh_palette(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_palette = param;
}

void bx_geforce_c::iifc_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_operation = param;
}

void bx_geforce_c::iifc_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_color_fmt = param;
  update_color_bytes_iifc(ch);
}

void bx_geforce_c::iifc_mh_bpp4(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_bpp4 = param;
}

void bx_geforce_c::iifc_mh_palette_ofs(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_palette_ofs = param;
}

void bx_geforce_c::iifc_mh_yx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_yx = param;
}

void bx_geforce_c::iifc_mh_dhw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_dhw = param;
}

void bx_geforce_c::iifc_mh_shw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_shw = param;
  Bit32u width = ch->iifc_shw & 0xFFFF;
  Bit32u height = ch->iifc_shw >> 16;
  Bit32u wordCount = ALIGN(width * height * (ch->iifc_bpp4 ? 4 : 8), 32) >> 5;
  if (ch->iifc_words != nullptr)
    delete[] ch->iifc_words;
  ch->iifc_words_ptr = 0;
  ch->iifc_words_left = wordCount;
  ch->iifc_words = new Bit32u[wordCount];
}

void bx_geforce_c::iifc_mh_iifc(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->iifc_words[ch->iifc_words_ptr++] = param;
  ch->iifc_words_left--;
  if (!ch->iifc_words_left) {
    iifc(ch);
    delete[] ch->iifc_words;
    ch->iifc_words = nullptr;
  }
}


void bx_geforce_c::sifc_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_operation = param;
}

void bx_geforce_c::sifc_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_color_fmt = param;
  update_color_bytes_sifc(ch);
}

void bx_geforce_c::sifc_mh_shw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_shw = param;
}

void bx_geforce_c::sifc_mh_dxds(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_dxds = param;
}

void bx_geforce_c::sifc_mh_dydt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_dydt = param;
}

void bx_geforce_c::sifc_mh_clip_yx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_clip_yx = param;
}

void bx_geforce_c::sifc_mh_clip_hw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_clip_hw = param;
}

void bx_geforce_c::sifc_mh_syx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_syx = param;
  Bit32u width = ch->sifc_shw & 0xFFFF;
  Bit32u height = ch->sifc_shw >> 16;
  Bit32u wordCount = ALIGN(width * height * ch->sifc_color_bytes, 4) >> 2;
  if (ch->sifc_words != nullptr)
    delete[] ch->sifc_words;
  ch->sifc_words_ptr = 0;
  ch->sifc_words_left = wordCount;
  ch->sifc_words = new Bit32u[wordCount];
}

void bx_geforce_c::sifc_mh_sifc(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifc_words[ch->sifc_words_ptr++] = param;
  ch->sifc_words_left--;
  if (!ch->sifc_words_left) {
    sifc(ch);
    delete[] ch->sifc_words;
    ch->sifc_words = nullptr;
  }
}


void bx_geforce_c::beta_mh_beta(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->beta = param;
}


void bx_geforce_c::tfc_mh_swizzled(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit8u cls8 = ramin_read32(param);
  ch->tfc_swizzled = cls8 == 0x52 || cls8 == 0x9e;
}

void bx_geforce_c::tfc_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->tfc_color_fmt = param;
  update_color_bytes_tfc(ch);
}

void bx_geforce_c::tfc_mh_yx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->tfc_yx = param;
}

void bx_geforce_c::tfc_mh_hw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->tfc_hw = param;
  ch->tfc_upload = param == 0x01000100 && ch->tfc_yx == 0 &&
    ch->tfc_color_fmt == 4 && ch->s2d_color_fmt == 0xA &&
    ch->s2d_pitch_src == 0x0400 && ch->s2d_pitch_dst == 0x0400;
  if (ch->tfc_upload) {
    ch->tfc_upload_offset = ch->s2d_ofs_dst;
  } else {
    Bit32u width = ch->tfc_hw & 0xFFFF;
    Bit32u height = ch->tfc_hw >> 16;
    Bit32u wordCount = ALIGN(width * height * ch->tfc_color_bytes, 4) >> 2;
    if (ch->tfc_words != nullptr)
      delete[] ch->tfc_words;
    ch->tfc_words_ptr = 0;
    ch->tfc_words_left = wordCount;
    ch->tfc_words = new Bit32u[wordCount];
  }
}

void bx_geforce_c::tfc_mh_clip_wx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->tfc_clip_wx = param;
}

void bx_geforce_c::tfc_mh_clip_hy(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->tfc_clip_hy = param;
}

void bx_geforce_c::tfc_mh_tfc(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (ch->tfc_upload) {
    dma_write32(ch->s2d_img_dst, ch->tfc_upload_offset, param);
    ch->tfc_upload_offset += 4;
  } else if (ch->tfc_words != nullptr) {
    ch->tfc_words[ch->tfc_words_ptr++] = param;
    ch->tfc_words_left--;
    if (!ch->tfc_words_left) {
      tfc(ch);
      delete[] ch->tfc_words;
      ch->tfc_words = nullptr;
    }
  }
}


void bx_geforce_c::sifm_mh_src(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_src = param;
}

void bx_geforce_c::sifm_mh_swizzled(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit8u surf_cls8 = ramin_read32(param);
  bool swizzled = surf_cls8 == 0x52 || surf_cls8 == 0x9e;
  if (cls == 0x0389)
    ch->sifm_swizzled_0389 = swizzled;
  else
    ch->sifm_swizzled = swizzled;
}

void bx_geforce_c::sifm_mh_color_fmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_color_fmt = param;
  if (ch->sifm_color_fmt == 8)        // ???
    ch->sifm_color_bytes = 1;
  else if (ch->sifm_color_fmt == 1 || // A1R5G5B5
            ch->sifm_color_fmt == 2 || // X1R5G5B5
            ch->sifm_color_fmt == 7)   // R5G6B5
    ch->sifm_color_bytes = 2;
  else if (ch->sifm_color_fmt == 3 || // A8R8G8B8
            ch->sifm_color_fmt == 4)   // X8R8G8B8
    ch->sifm_color_bytes = 4;
  else {
    BX_ERROR(("unknown sifm color format: 0x%02x",
      ch->sifm_color_fmt));
  }
}

void bx_geforce_c::sifm_mh_operation(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_operation = param;
}

void bx_geforce_c::sifm_mh_dyx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_dyx = param;
}

void bx_geforce_c::sifm_mh_dhw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_dhw = param;
}

void bx_geforce_c::sifm_mh_dudx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_dudx = param;
}

void bx_geforce_c::sifm_mh_dvdy(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_dvdy = param;
}

void bx_geforce_c::sifm_mh_shw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_shw = param;
}

void bx_geforce_c::sifm_mh_sfmt(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_sfmt = param;
}

void bx_geforce_c::sifm_mh_sofs(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_sofs = param;
}

void bx_geforce_c::sifm_mh_syx(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->sifm_syx = param;
  sifm(ch, cls == 0x0389 ? ch->sifm_swizzled_0389 : ch->sifm_swizzled);
}


void bx_geforce_c::d3d_mh_object(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  // There may be better place for initialization
  if (cls == 0x0096)
    ch->d3d_card_type = 0x15;
  else if (cls == 0x0097)
    ch->d3d_card_type = 0x20;
  else if (cls == 0x0497)
    ch->d3d_card_type = 0x35;
  else if (cls == 0x4097)
    ch->d3d_card_type = 0x40;
  else {
    BX_PANIC(("Unknown 3D class 0x%04x", cls));
    ch->d3d_card_type = 0;
  }
  if (cls == 0x0096) {
    ch->d3d_window_offset_x = 2048;
    ch->d3d_window_offset_y = 2048;
    ch->d3d_attrib_count = 8;
  } else {
    ch->d3d_window_offset_x = 0;
    ch->d3d_window_offset_y = 0;
    ch->d3d_attrib_count = 16;
  }
  for (Bit32u j = 0; j < ch->d3d_attrib_count; j++) {
    ch->d3d_vertex_data_array_format_type[j] = 0;
    ch->d3d_vertex_data_array_format_size[j] = 0;
    ch->d3d_vertex_data_array_format_stride[j] = 0;
    ch->d3d_vertex_data_array_format_dx[j] = false;
    ch->d3d_vertex_data_array_format_homogeneous[j] = false;
  }
  if (cls == 0x0096)
    ch->d3d_vs_temp_regs_count = 0;
  else if (cls == 0x0097)
    ch->d3d_vs_temp_regs_count = 12;
  else if (cls <= 0x0497)
    ch->d3d_vs_temp_regs_count = 16;
  else
    ch->d3d_vs_temp_regs_count = 32;
  if (cls == 0x0096) {
    ch->d3d_combiner_num_stages = 2;
    ch->d3d_combiner_unique_c0 = false;
    ch->d3d_combiner_unique_c1 = false;
    ch->d3d_tex_coord_count = 2;
  } else if (cls == 0x0097) {
    ch->d3d_tex_coord_count = 4;
  } else {
    ch->d3d_tex_coord_count = 8;
  }
  if (cls == 0x0096) {
    ch->d3d_attrib_in_color[0] = 1;
    ch->d3d_attrib_in_color[1] = 2;
    ch->d3d_attrib_in_normal = 5;
  } else {
    ch->d3d_attrib_in_color[0] = 3;
    ch->d3d_attrib_in_color[1] = 4;
    ch->d3d_attrib_in_normal = 2;
  }
  ch->d3d_attrib_out_color[0] = 3;
  ch->d3d_attrib_out_color[1] = 4;
  ch->d3d_attrib_out_fogc = 5;
  for (Bit32u j = 0; j < 32; j++)
    ch->d3d_attrib_out_enable[j] = true;
  for (Bit32u j = 0; j < 16; j++) {
    ch->d3d_attrib_in_tex_coord[j] = 0xf;
    ch->d3d_attrib_out_tex_coord[j] = 0xf;
  }
  for (Bit32u j = 0; j < ch->d3d_tex_coord_count; j++) {
    if (cls == 0x0096)
      ch->d3d_attrib_in_tex_coord[j] = j + 3;
    else if (cls == 0x0097)
      ch->d3d_attrib_in_tex_coord[j] = j + 9;
    else
      ch->d3d_attrib_in_tex_coord[j] = j + 8;
    if (cls <= 0x0097)
      ch->d3d_attrib_out_tex_coord[j] = j + 9;
    else if (cls <= 0x0497)
      ch->d3d_attrib_out_tex_coord[j] = j + 8;
    else
      ch->d3d_attrib_out_tex_coord[j] = j + 7;
  }
  for (Bit32u ci = 0; ci < 4; ci++)
    ch->d3d_vertex_data_imm[ch->d3d_attrib_in_color[0]][ci] = 1.0f;
}

void bx_geforce_c::d3d_mh_flip_read(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS graph_flip_read = param;
}

void bx_geforce_c::d3d_mh_flip_write(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS graph_flip_write = param;
}

void bx_geforce_c::d3d_mh_flip_modulo(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS graph_flip_modulo = param;
}

void bx_geforce_c::d3d_mh_flip_incr(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS graph_flip_write++;
  if (BX_GEFORCE_THIS graph_flip_modulo != 0)
    BX_GEFORCE_THIS graph_flip_write %= BX_GEFORCE_THIS graph_flip_modulo;
}

void bx_geforce_c::d3d_mh_fifo_wait(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (BX_GEFORCE_THIS graph_flip_read == BX_GEFORCE_THIS graph_flip_write) {
    BX_GEFORCE_THIS fifo_wait_flip = true;
    BX_GEFORCE_THIS fifo_wait = true;
  }
}

void bx_geforce_c::d3d_mh_a_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_a_obj = param;
}

void bx_geforce_c::d3d_mh_b_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_b_obj = param;
}

void bx_geforce_c::d3d_mh_vertex_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_vertex_a_obj = param;
  ch->d3d_vertex_b_obj = param;
}

void bx_geforce_c::d3d_mh_color_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_color_obj = param;
}

void bx_geforce_c::d3d_mh_zeta_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_zeta_obj = param;
}

void bx_geforce_c::d3d_mh_vertex_a_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_vertex_a_obj = param;
}

void bx_geforce_c::d3d_mh_vertex_b_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_vertex_b_obj = param;
}

void bx_geforce_c::d3d_mh_semaphore_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_semaphore_obj = param;
}

void bx_geforce_c::d3d_mh_report_obj(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_report_obj = param;
}

void bx_geforce_c::d3d_mh_clip_horizontal(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_clip_horizontal = param;
}

void bx_geforce_c::d3d_mh_clip_vertical(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_clip_vertical = param;
}

void bx_geforce_c::d3d_mh_surface_format(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_surface_format = param;
  ch->d3d_swizzled = ((param >> 8) & 0xf) == 2;
  ch->d3d_swz_width = 1 << ((param >> 16) & 0xff);
  ch->d3d_swz_height = 1 << ((param >> 24) & 0xff);
  Bit32u format_color;
  Bit32u format_depth;
  if (cls <= 0x0097) {
    format_color = param & 0x0000000F;
    format_depth = (param >> 4) & 0x0000000F;
  } else {
    format_color = param & 0x0000001F;
    format_depth = (param >> 5) & 0x00000007;
  }
  if (format_color == 0x9)        // B8
    ch->d3d_color_bytes = 1;
  else if (format_color == 0x3)   // R5G6B5
    ch->d3d_color_bytes = 2;
  else if (format_color == 0x4 || // X8R8G8B8_Z8R8G8B8
           format_color == 0x5 || // X8R8G8B8_O8R8G8B8
           format_color == 0x8)   // A8R8G8B8
    ch->d3d_color_bytes = 4;
  else
    BX_ERROR(("unknown D3D color format: 0x%01x", format_color));
  if (format_depth == 0)
    ch->d3d_depth_bytes = ch->d3d_color_bytes;
  else if (format_depth == 1) // Z16
    ch->d3d_depth_bytes = 2;
  else if (format_depth == 2) // Z24S8
    ch->d3d_depth_bytes = 4;
  else
    BX_ERROR(("unknown D3D depth format: 0x%01x", format_depth));
  if (cls == 0x0096)
    ch->d3d_viewport_scale[2] = ch->d3d_depth_bytes == 2 ? 32767.0f : 8388607.0f;
}

void bx_geforce_c::d3d_mh_surface_pitch_a(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_surface_pitch_color = param & 0xFFFF;
  ch->d3d_surface_pitch_zeta = param >> 16;
}

void bx_geforce_c::d3d_mh_surface_pitch_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_surface_pitch_color = param;
}

void bx_geforce_c::d3d_mh_surface_color_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_surface_color_offset = param;
}

void bx_geforce_c::d3d_mh_surface_zeta_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_surface_zeta_offset = param;
}

void bx_geforce_c::d3d_mh_surface_pitch_zeta(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_surface_pitch_zeta = param;
}

void bx_geforce_c::d3d_mh_combiner_alpha_icw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u s = method - 0x098;
  ch->d3d_combiner_stages[s].icw[1] = param;
}

void bx_geforce_c::d3d_mh_combiner_final(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - (cls <= 0x0097 ? 0x0a2 : 0x23d);
  ch->d3d_combiner_final[i] = param;
}

void bx_geforce_c::d3d_mh_0096_0a5(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_local_viewer = (param & 0x00010000) != 0;
}

void bx_geforce_c::d3d_mh_0096_0a6(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (cls == 0x0096) {
    ch->d3d_color_material_emission = (param >> 0) & 1;
    ch->d3d_color_material_ambient = (param >> 1) & 1;
    ch->d3d_color_material_diffuse = (param >> 2) & 1;
    ch->d3d_color_material_specular = (param >> 3) & 1;
  } else {
    ch->d3d_color_material_emission = (param >> 0) & 3;
    ch->d3d_color_material_ambient = (param >> 2) & 3;
    ch->d3d_color_material_diffuse = (param >> 4) & 3;
    ch->d3d_color_material_specular = (param >> 6) & 3;
  }
}

void bx_geforce_c::d3d_mh_fog_mode(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_fog_mode = param;
}

void bx_geforce_c::d3d_mh_fog_gen_mode(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_fog_gen_mode = param;
}

void bx_geforce_c::d3d_mh_fog_params(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 3;
  ch->d3d_fog_params[i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_fog_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_fog_enable = param;
}

void bx_geforce_c::d3d_mh_fog_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  for (Bit32u ci = 0; ci < 4; ci++)
    ch->d3d_fog_color[ci] = ((param >> (ci * 8)) & 0xff) / 255.0f;
}

void bx_geforce_c::d3d_mh_window_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_window_offset_x = (Bit16s)param;
  ch->d3d_window_offset_y = (Bit16s)(param >> 16);
}

void bx_geforce_c::d3d_mh_window_clip(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u index = (method >> 1) & 7;
  if ((method & 1) == 0) {
    ch->d3d_window_clip_x1[index] = param & 0x0000ffff;
    ch->d3d_window_clip_x2[index] = param >> 16;
  } else {
    ch->d3d_window_clip_y1[index] = param & 0x0000ffff;
    ch->d3d_window_clip_y2[index] = param >> 16;
  }
}

void bx_geforce_c::d3d_mh_alpha_test_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_alpha_test_enable = param;
}

void bx_geforce_c::d3d_mh_alpha_func(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_alpha_func = param;
}

void bx_geforce_c::d3d_mh_alpha_ref(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_alpha_ref = param;
}

void bx_geforce_c::d3d_mh_blend_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_enable = param;
}

void bx_geforce_c::d3d_mh_cull_face_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_cull_face_enable = param;
}

void bx_geforce_c::d3d_mh_depth_test_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_depth_test_enable = param;
}

void bx_geforce_c::d3d_mh_lighting_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_lighting_enable = param;
}

void bx_geforce_c::d3d_mh_stencil_test_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_test_enable = param;
}

void bx_geforce_c::d3d_mh_blend_sfactor_0096(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_sfactor_rgb = (Bit16u)param;
  ch->d3d_blend_sfactor_alpha = (Bit16u)param;
}

void bx_geforce_c::d3d_mh_blend_dfactor_0096(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_dfactor_rgb = (Bit16u)param;
  ch->d3d_blend_dfactor_alpha = (Bit16u)param;
}

void bx_geforce_c::d3d_mh_blend_equation_0096(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_equation_rgb = (Bit16u)param;
  ch->d3d_blend_equation_alpha = (Bit16u)param;
}

void bx_geforce_c::d3d_mh_blend_sfactor_0497(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_sfactor_rgb = (Bit16u)param;
  ch->d3d_blend_sfactor_alpha = param >> 16;
}

void bx_geforce_c::d3d_mh_blend_dfactor_0497(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_dfactor_rgb = (Bit16u)param;
  ch->d3d_blend_dfactor_alpha = param >> 16;
}

void bx_geforce_c::d3d_mh_blend_equation_0497(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_equation_rgb = (Bit16u)param;
  ch->d3d_blend_equation_alpha = param >> 16;
}

void bx_geforce_c::d3d_mh_blend_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_blend_color[0] = ((param >> 16) & 0xff) / 255.0f;
  ch->d3d_blend_color[1] = ((param >> 8) & 0xff) / 255.0f;
  ch->d3d_blend_color[2] = ((param >> 0) & 0xff) / 255.0f;
  ch->d3d_blend_color[3] = ((param >> 24) & 0xff) / 255.0f;
}

void bx_geforce_c::d3d_mh_depth_func(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_depth_func = param;
}

void bx_geforce_c::d3d_mh_color_mask(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_color_mask = param;
  ch->d3d_color_mask_565 = 0;
  ch->d3d_color_mask_8888 = 0;
  if (((param >> 0) & 1) != 0) {
    ch->d3d_color_mask_565 |= 0x001f;
    ch->d3d_color_mask_8888 |= 0x000000ff;
  }
  if (((param >> 8) & 1) != 0) {
    ch->d3d_color_mask_565 |= 0x07e0;
    ch->d3d_color_mask_8888 |= 0x0000ff00;
  }
  if (((param >> 16) & 1) != 0) {
    ch->d3d_color_mask_565 |= 0xf800;
    ch->d3d_color_mask_8888 |= 0x00ff0000;
  }
  if (((param >> 24) & 1) != 0)
    ch->d3d_color_mask_8888 |= 0xff000000;
}

void bx_geforce_c::d3d_mh_depth_write_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_depth_write_enable = param;
}

void bx_geforce_c::d3d_mh_stencil_mask(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_mask = param;
}

void bx_geforce_c::d3d_mh_stencil_func(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_func = param;
}

void bx_geforce_c::d3d_mh_stencil_func_ref(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_func_ref = param;
}

void bx_geforce_c::d3d_mh_stencil_func_mask(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_func_mask = param;
}

void bx_geforce_c::d3d_mh_0096_0dc(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_op_sfail = param;
}

void bx_geforce_c::d3d_mh_stencil_op_dpfail(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_op_dpfail = param;
}

void bx_geforce_c::d3d_mh_stencil_op_dppass(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_stencil_op_dppass = param;
}

void bx_geforce_c::d3d_mh_shade_mode(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_shade_mode = param;
}

void bx_geforce_c::d3d_mh_clip_min(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_clip_min = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_clip_max(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_clip_max = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_cull_face(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_cull_face = param;
}

void bx_geforce_c::d3d_mh_front_face(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_front_face = param;
}

void bx_geforce_c::d3d_mh_normalize_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_normalize_enable = param;
}

void bx_geforce_c::d3d_mh_material_factor(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - 0x0ea;
  ch->d3d_material_factor[i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_separate_specular(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_separate_specular = param & 1;
}

void bx_geforce_c::d3d_mh_light_enable_mask(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_light_enable_mask = param;
}

void bx_geforce_c::d3d_mh_texgen(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u method_offset = method - (cls <= 0x0097 ? 0x0f0 : 0x100);
  Bit32u tex_index = method_offset >> 2;
  Bit32u i = method_offset & 0x003;
  ch->d3d_texgen[tex_index][i] = param;
}

void bx_geforce_c::d3d_mh_texture_matrix_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - (cls == 0x0096 ? 0x0f8 : (cls == 0x0097 ? 0x108 : 0x090));
  ch->d3d_texture_matrix_enable[i] = param;
}

void bx_geforce_c::d3d_mh_view_matrix_enable(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_view_matrix_enable = param;
}

void bx_geforce_c::d3d_mh_model_view_matrix(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x00f;
  Bit32u m = (method >> 4) & 1;
  ch->d3d_model_view_matrix[m][i] = uint32_as_float(param);
  if (ch->d3d_card_type == 0x35)
    ch->d3d_transform_constant[0x44 + (i >> 2)][i & 3] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_inverse_model_view_matrix(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x00f;
  ch->d3d_inverse_model_view_matrix[i] = uint32_as_float(param);
  if (ch->d3d_card_type == 0x35)
    ch->d3d_transform_constant[0x48 + (i >> 2)][i & 3] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_composite_matrix(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x00f;
  ch->d3d_composite_matrix[i] = uint32_as_float(param);
  if (ch->d3d_card_type == 0x20)
    ch->d3d_transform_constant[0x00 + (i >> 2)][i & 3] = uint32_as_float(param);
  else if (ch->d3d_card_type == 0x35)
    ch->d3d_transform_constant[0x3C + (i >> 2)][i & 3] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_texture_matrix(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u method_offset = method - (cls == 0x0096 ? 0x150 : 0x1b0);
  Bit32u tex_index = method_offset >> 4;
  Bit32u i = method_offset & 0x00f;
  ch->d3d_texture_matrix[tex_index][i] = uint32_as_float(param);
  if (ch->d3d_card_type == 0x35) {
    Bit32u const_ofs = i >> 2;
    if (tex_index <= 3)
      const_ofs += 0x80 + tex_index * 8;
    else
      const_ofs += 0x04 + (tex_index - 4) * 8;
    ch->d3d_transform_constant[const_ofs][i & 3] = uint32_as_float(param);
  }
}

void bx_geforce_c::d3d_mh_texgen_plane(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u method_offset = method - (cls == 0x0096 ? 0x180 : (cls == 0x0097 ? 0x210 : 0x380));
  Bit32u tex_index = method_offset >> 4;
  Bit32u tex_coord = (method_offset >> 2) & 3;
  Bit32u i = method_offset & 0x003;
  ch->d3d_texgen_plane[tex_index][tex_coord][i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_scissor_x_width(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_scissor_x = param & 0x0000ffff;
  ch->d3d_scissor_width = param >> 16;
}

void bx_geforce_c::d3d_mh_scissor_y_height(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_scissor_y = param & 0x0000ffff;
  ch->d3d_scissor_height = param >> 16;
}

void bx_geforce_c::d3d_mh_shader_program(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_shader_program_address = param;
  d3d_rebuild_pixel_shader_cache(ch);
}

void bx_geforce_c::d3d_rebuild_pixel_shader_cache(gf_channel* ch)
{
  ch->d3d_shader_program_size = 0;
  if (ch->d3d_shader_program_cache != nullptr) {
    delete[] ch->d3d_shader_program_cache;
    ch->d3d_shader_program_cache = nullptr;
  }
  if (ch->d3d_shader_program_address == 0)
    return;
  Bit32u shader_offset = ch->d3d_shader_program_address & ~3;
  Bit32u location = ch->d3d_shader_program_address & 3;
  Bit32u shader_obj;
  if (location == 1) {
    shader_obj = ch->d3d_a_obj;
  } else if (location == 2) {
    shader_obj = ch->d3d_b_obj;
  } else {
    BX_ERROR(("Unknown pixel shader location"));
    return;
  }
  Bit32u shader_ptr = shader_offset;
  Bit32u new_shader_program_size = 0;
  for (Bit32u ii = 0; ii < 4096; ii++) {
    Bit32u dst_word = dma_read32(shader_obj, shader_ptr);
    shader_ptr += 4;
    bool any_src_constant = false;
    for (Bit32u pi = 0; pi < 3; pi++) {
      Bit32u src_word = dma_read32(shader_obj, shader_ptr);
      shader_ptr += 4;
      Bit32u reg_type = src_word & 3;
      if (reg_type == 2)
        any_src_constant = true;
    }
    if (any_src_constant)
      shader_ptr += 16;
    bool end = dst_word & 1;
    if (end) {
      new_shader_program_size = ii + 1;
      break;
    }
  }
  if (new_shader_program_size == 0) {
    BX_ERROR(("Can't find the end of pixel shader"));
    return;
  }
  shader_ptr = shader_offset;
  ch->d3d_shader_program_size = new_shader_program_size;
  ch->d3d_shader_program_cache = new gf_ps_insn[new_shader_program_size];
  for (Bit32u ii = 0; ii < new_shader_program_size; ii++) {
    gf_ps_insn* insn = &ch->d3d_shader_program_cache[ii];
    Bit32u dst_word = dma_read32(shader_obj, shader_ptr);
    shader_ptr += 4;
    Bit32u src_words[3];
    for (Bit32u pi = 0; pi < 3; pi++) {
      src_words[pi] = dma_read32(shader_obj, shader_ptr);
      shader_ptr += 4;
    }
    bool const_loaded = false;
    for (Bit32u pi = 0; pi < 3; pi++) {
      gf_ps_src* src = &insn->src[pi];
      src->reg_type = src_words[pi] & 3;
      if (src->reg_type == 2 && !const_loaded) {
        for (Bit32u ci = 0; ci < 4; ci++) {
          insn->cnst[ci] = uint32_as_float(dma_read32(shader_obj, shader_ptr));
          shader_ptr += 4;
        }
        const_loaded = true;
      }
      src->tmp_index = (src_words[pi] >> 2) & 0x3f;
      src->fp16 = (src_words[pi] >> 8) & 1;
      for (Bit32u si = 0; si < 4; si++)
        src->swizzle[si] = (src_words[pi] >> (9 + si * 2)) & 3;
      src->negate = (src_words[pi] >> 17) & 1;
      src->src_abs = (pi == 0 ? src_words[0] >> 29 : src_words[pi] >> 18) & 1;
    }
    insn->cond = (src_words[0] >> 18) & 7;
    for (Bit32u si = 0; si < 4; si++)
      insn->cond_swizzle[si] = (src_words[0] >> (21 + si * 2)) & 3;
    static const float dst_scales[] = { 1.0f, 2.0f, 4.0f, 8.0f, 1.0f, 0.5f, 0.25f, 0.125f };
    insn->dst_scale = dst_scales[(src_words[1] >> 28) & 7];
    insn->dst_tmp_reg = (dst_word >> 1) & 0x3f;
    insn->dst_fp16 = (dst_word >> 7) & 1;
    insn->set_cc = (dst_word >> 8) & 1;
    insn->mask = (dst_word >> 9) & 0xf;
    insn->in_index = (dst_word >> 13) & 0xf;
    insn->tex_unit = (dst_word >> 17) & 0xf;
    insn->exp_tex = (dst_word >> 21) & 1;
    insn->op = (dst_word >> 24) & 0x3f;
    insn->no_dst = (dst_word >> 30) & 1;
    insn->saturate = (dst_word >> 31) & 1;
  }
}

void bx_geforce_c::d3d_mh_0497_240(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u stage = (method >> 3) & 7;
  Bit32u rc_method = method & 7;
  if (rc_method == 0)
    ch->d3d_combiner_stages[stage].icw[1] = param;
  else if (rc_method == 1)
    ch->d3d_combiner_stages[stage].icw[0] = param;
  else if (rc_method == 2 || rc_method == 3) {
    Bit32u i = rc_method - 2;
    ch->d3d_combiner_stages[stage].const_color[i][0] = ((param >> 16) & 0xff) / 255.0f;
    ch->d3d_combiner_stages[stage].const_color[i][1] = ((param >> 8) & 0xff) / 255.0f;
    ch->d3d_combiner_stages[stage].const_color[i][2] = ((param >> 0) & 0xff) / 255.0f;
    ch->d3d_combiner_stages[stage].const_color[i][3] = ((param >> 24) & 0xff) / 255.0f;
  } else if (rc_method == 4)
    ch->d3d_combiner_stages[stage].alpha_ocw = param;
  else if (rc_method == 5)
    ch->d3d_combiner_stages[stage].color_ocw = param;
}

void bx_geforce_c::d3d_mh_viewport_x_width(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_viewport_x = param & 0x0000ffff;
  ch->d3d_viewport_width = param >> 16;
}

void bx_geforce_c::d3d_mh_viewport_y_height(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_viewport_y = param & 0x0000ffff;
  ch->d3d_viewport_height = param >> 16;
}

void bx_geforce_c::d3d_mh_specular_params(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 7;
  ch->d3d_specular_params[i] = uint32_as_float(param);
  if (i == 5) {
    // Very rough approximation
    if (ch->d3d_specular_params[0] > -0.2f)
      ch->d3d_specular_power = ch->d3d_specular_params[2];
    else {
      ch->d3d_specular_power = 1.0f / (1.0f + ch->d3d_specular_params[0]);
      ch->d3d_specular_power = ch->d3d_specular_power *
        (2.7f + 0.25f * log(ch->d3d_specular_power)) - 1.0f;
    }
  }
}

void bx_geforce_c::d3d_mh_scene_ambient_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - (cls == 0x0096 ? 0x1b1 : 0x284);
  ch->d3d_scene_ambient_color[i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_viewport_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - (cls == 0x0096 ? 0x1ba : 0x288);
  ch->d3d_viewport_offset[i] = uint32_as_float(param);
  if (ch->d3d_card_type == 0x20)
    ch->d3d_transform_constant[0x3b][i] = uint32_as_float(param);
  else if (ch->d3d_card_type == 0x35)
    ch->d3d_transform_constant[0x77][i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_eye_position(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - 0x294;
  ch->d3d_eye_position[i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_0096_09c(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 1;
  ch->d3d_combiner_stages[0].const_color[i][0] = ((param >> 16) & 0xff) / 255.0f;
  ch->d3d_combiner_stages[0].const_color[i][1] = ((param >> 8) & 0xff) / 255.0f;
  ch->d3d_combiner_stages[0].const_color[i][2] = ((param >> 0) & 0xff) / 255.0f;
  ch->d3d_combiner_stages[0].const_color[i][3] = ((param >> 24) & 0xff) / 255.0f;
}

void bx_geforce_c::d3d_mh_0097_298(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u method_offset = method - 0x298;
  Bit32u s = method_offset & 7;
  Bit32u i = method_offset >> 3;
  ch->d3d_combiner_stages[s].const_color[i][0] = ((param >> 16) & 0xff) / 255.0f;
  ch->d3d_combiner_stages[s].const_color[i][1] = ((param >> 8) & 0xff) / 255.0f;
  ch->d3d_combiner_stages[s].const_color[i][2] = ((param >> 0) & 0xff) / 255.0f;
  ch->d3d_combiner_stages[s].const_color[i][3] = ((param >> 24) & 0xff) / 255.0f;
}

void bx_geforce_c::d3d_mh_combiner_alpha_ocw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u s = method - (cls == 0x0096 ? 0x09e : 0x2a8);
  ch->d3d_combiner_stages[s].alpha_ocw = param;
}

void bx_geforce_c::d3d_mh_combiner_color_icw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u s = method - (cls == 0x0096 ? 0x09a : 0x2b0);
  ch->d3d_combiner_stages[s].icw[0] = param;
}

void bx_geforce_c::d3d_mh_texture_key_color(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u texture_index = method - (cls == 0x0097 ? 0x2b8 : 0x740);
  ch->d3d_texture[texture_index].key_color = param;
}

void bx_geforce_c::d3d_mh_viewport_scale(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x003;
  ch->d3d_viewport_scale[i] = uint32_as_float(param);
  if (ch->d3d_card_type == 0x20)
    ch->d3d_transform_constant[0x3a][i] = uint32_as_float(param);
  else if (ch->d3d_card_type == 0x35)
    ch->d3d_transform_constant[0x76][i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_transform_program(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (ch->d3d_transform_program_load >= GEFORCE_VS_PROGRAM_SIZE) {
    BX_ERROR(("vertex program upload index 0x%08x out of range", ch->d3d_transform_program_load));
    return;
  }
  Bit32u i = method & 0x003;
  gf_vs_insn* insn = &ch->d3d_transform_program[ch->d3d_transform_program_load];
  insn->tokens[i] = param;
  if (i != 3)
    return;
  ch->d3d_transform_program_load++;
  Bit32u* tokens = insn->tokens;
  for (int p = 0; p < 3; p++) {
    gf_vs_src* src = &insn->src[p];
    src->absolute = false;
    if (p == 0) {
      if (ch->d3d_card_type >= 0x35)
        src->absolute = (tokens[0] >> 21) & 1;
      if (ch->d3d_card_type <= 0x35) {
        src->reg_type = (tokens[2] >> 26) & 3;
        src->tmp_index = (tokens[2] >> 28) & 0xf;
        src->negate = (tokens[1] >> 8) & 1;
        for (int i = 0; i < 4; i++)
          src->swizzle[i] = (tokens[1] >> (6 - i * 2)) & 3;
      } else {
        src->reg_type = (tokens[2] >> 23) & 3;
        src->tmp_index = (tokens[2] >> 25) & 0x3f;
        src->swizzle[3] = ((tokens[1] & 1) << 1) | ((tokens[2] >> 31) & 1);
        src->swizzle[2] = (tokens[1] >> 1) & 3;
        src->swizzle[1] = (tokens[1] >> 3) & 3;
        src->swizzle[0] = (tokens[1] >> 5) & 3;
        src->negate = (tokens[1] >> 7) & 1;
      }
    } else if (p == 1) {
      if (ch->d3d_card_type >= 0x35)
        src->absolute = (tokens[0] >> 22) & 1;
      if (ch->d3d_card_type <= 0x35) {
        src->reg_type = (tokens[2] >> 11) & 3;
        src->tmp_index = (tokens[2] >> 13) & 0xf;
        src->negate = (tokens[2] >> 25) & 1;
        for (int i = 0; i < 4; i++)
          src->swizzle[i] = (tokens[2] >> (23 - i * 2)) & 3;
      } else {
        src->reg_type = (tokens[2] >> 6) & 3;
        src->tmp_index = (tokens[2] >> 8) & 0x3f;
        for (int i = 0; i < 4; i++)
          src->swizzle[i] = (tokens[2] >> (20 - i * 2)) & 3;
        src->negate = (tokens[2] >> 22) & 1;
      }
    } else if (p == 2) {
      if (ch->d3d_card_type >= 0x35)
        src->absolute = (tokens[0] >> 23) & 1;
      if (ch->d3d_card_type <= 0x35) {
        src->reg_type = (tokens[3] >> 28) & 3;
        src->tmp_index = ((tokens[2] & 3) << 2) | ((tokens[3] >> 30) & 3);
        src->negate = (tokens[2] >> 10) & 1;
        for (int i = 0; i < 4; i++)
          src->swizzle[i] = (tokens[2] >> (8 - i * 2)) & 3;
      } else {
        src->reg_type = (tokens[3] >> 21) & 3;
        src->tmp_index = (tokens[3] >> 23) & 0x3f;
        src->swizzle[3] = (tokens[3] >> 29) & 3;
        src->swizzle[2] = ((tokens[2] & 1) << 1) | ((tokens[3] >> 31) & 1);
        src->swizzle[1] = (tokens[2] >> 1) & 3;
        src->swizzle[0] = (tokens[2] >> 3) & 3;
        src->negate = (tokens[2] >> 5) & 1;
      }
    }
    if (src->tmp_index > ch->d3d_vs_temp_regs_count + 1)
      src->tmp_index = ch->d3d_vs_temp_regs_count + 1;
  }
  if (ch->d3d_card_type <= 0x35)
    insn->in_index = (tokens[1] >> 9) & 0xf;
  else
    insn->in_index = (tokens[1] >> 8) & 0xf;
  if (ch->d3d_card_type == 0x20)
    insn->const_index = (tokens[1] >> 13) & 0xff;
  else if (ch->d3d_card_type == 0x35)
    insn->const_index = (tokens[1] >> 14) & 0x1ff;
  else
    insn->const_index = (tokens[1] >> 12) & 0x1ff;
  insn->const_relative = ((tokens[3] >> 1) & 1) != 0;
  if (ch->d3d_card_type == 0x20) {
    insn->addr_reg_sel = 0;
    insn->addr_swz = 0;
  } else {
    insn->addr_reg_sel = (tokens[0] >> 24) & 1;
    if (ch->d3d_card_type == 0x35)
      insn->addr_swz = (tokens[0] >> 1) & 3;
    else
      insn->addr_swz = tokens[0] & 3;
  }
  if (ch->d3d_card_type == 0x20) {
    insn->vec_op = (tokens[1] >> 21) & 0xf;
    insn->sca_op = (tokens[1] >> 25) & 7;
  } else if (ch->d3d_card_type == 0x35) {
    insn->vec_op = (tokens[1] >> 23) & 0x1f;
    insn->sca_op = ((tokens[0] & 1) << 4) | ((tokens[1] >> 28) & 0x0f);
  } else {
    insn->vec_op = (tokens[1] >> 22) & 0x1f;
    insn->sca_op = (tokens[1] >> 27) & 0x1f;
  }
  if (ch->d3d_card_type == 0x20) {
    insn->dst_out_reg = (tokens[3] >> 3) & 0xf;
    insn->dst_vec_mask = (tokens[3] >> 24) & 0xf;
    insn->dst_sca_mask = (tokens[3] >> 16) & 0xf;
    insn->dst_out_mask = (tokens[3] >> 12) & 0xf;
    insn->dst_tmp_reg = (tokens[3] >> 20) & 0xf;
    insn->dst_out_sca = (tokens[3] >> 2) & 1;
    if (insn->dst_tmp_reg > 12)
      insn->dst_tmp_reg = 12;
  } else if (ch->d3d_card_type == 0x35) {
    insn->dst_out_reg = (tokens[3] >> 2) & 0x1f;
    insn->dst_tmp_reg = (tokens[0] >> 16) & 0x1f;
    insn->dst_vec_out_mask = (tokens[3] >> 12) & 0xf;
    insn->dst_sca_out_mask = (tokens[3] >> 16) & 0xf;
    insn->dst_vec_tmp_mask = (tokens[3] >> 20) & 0xf;
    insn->dst_sca_tmp_mask = (tokens[3] >> 24) & 0xf;
  } else {
    insn->dst_out_reg = (tokens[3] >> 2) & 0x1f;
    insn->dst_vec_mask = (tokens[3] >> 13) & 0xf;
    insn->dst_sca_mask = (tokens[3] >> 17) & 0xf;
    insn->dst_tmp_vec = (tokens[0] >> 15) & 0x3f;
    insn->dst_tmp_sca = (tokens[3] >> 7) & 0x3f;
    insn->dst_out_vec = (tokens[0] >> 30) & 1;
  }
  insn->end = (tokens[3] & 1) == 1;
}

void bx_geforce_c::d3d_mh_transform_constant(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x003;
  if (ch->d3d_transform_constant_load < 512) {
    ch->d3d_transform_constant[
      ch->d3d_transform_constant_load][i] = uint32_as_float(param);
  } else {
    BX_ERROR(("vertex constant upload index 0x%08x out of range", ch->d3d_transform_constant_load));
  }
  if (i == 3)
    ch->d3d_transform_constant_load++;
}

void bx_geforce_c::d3d_mh_light(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u light_index;
  Bit32u light_method;
  if (cls <= 0x0097) {
    light_index = (method >> 5) & 7;
    light_method = method & 0x01f;
  } else {
    light_index = (method >> 4) & 7;
    light_method = (method & 0x00f) | ((method & 0x080) >> 3);
  }
  gf_light* light = &ch->d3d_light[light_index];
  if (light_method >= 0x00 && light_method <= 0x02) {
    light->ambient_color[light_method] = uint32_as_float(param);
  } else if (light_method >= 0x03 && light_method <= 0x05) {
    Bit32u i = light_method - 0x03;
    light->diffuse_color[i] = uint32_as_float(param);
  } else if (light_method >= 0x06 && light_method <= 0x08) {
    Bit32u i = light_method - 0x06;
    light->specular_color[i] = uint32_as_float(param);
  } else if (light_method >= 0x0a && light_method <= 0x0c) {
    Bit32u i = light_method - 0x0a;
    light->inf_half_vector[i] = uint32_as_float(param);
    if (ch->d3d_card_type == 0x35)
      ch->d3d_transform_constant[0x30 + light_index][i] = uint32_as_float(param);
  } else if (light_method >= 0x0d && light_method <= 0x0f) {
    Bit32u i = light_method - 0x0d;
    light->inf_direction[i] = uint32_as_float(param);
  } else if (light_method >= 0x13 && light_method <= 0x16) {
    Bit32u i = light_method - 0x13;
    light->spot_direction[i] = uint32_as_float(param);
  } else if (light_method >= 0x17 && light_method <= 0x19) {
    Bit32u i = light_method - 0x17;
    light->local_position[i] = uint32_as_float(param);
    if (ch->d3d_card_type == 0x35)
      ch->d3d_transform_constant[0x64 + light_index][i] = uint32_as_float(param);
  } else if (light_method >= 0x1a && light_method <= 0x1c) {
    Bit32u i = light_method - 0x1a;
    light->local_attenuation[i] = uint32_as_float(param);
    if (ch->d3d_card_type == 0x35)
      ch->d3d_transform_constant[0x30 + light_index][i] = uint32_as_float(param);
  }
}

void bx_geforce_c::d3d_mh_0096_300(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u comp_index = method & 0x003;
  ch->d3d_vertex_data_imm[0][comp_index] = uint32_as_float(param);
  if (comp_index == 2) {
    ch->d3d_vertex_data_imm[0][3] = 1.0f;
    BX_GEFORCE_THIS d3d_process_vertex(ch, true);
  }
}

void bx_geforce_c::d3d_mh_0497_540(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u comp_index = method & 0x003;
  if (comp_index != 3) {
    Bit32u attrib_index = (method >> 2) & 0xf;
    ch->d3d_vertex_data_imm[attrib_index][comp_index] = uint32_as_float(param);
    if (comp_index == 2) {
      ch->d3d_vertex_data_imm[attrib_index][3] = 1.0f;
      if (attrib_index == 0)
        BX_GEFORCE_THIS d3d_process_vertex(ch, true);
    }
  }
}

void bx_geforce_c::d3d_mh_0096_306(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - (cls == 0x0096 ? 0x306 : 0x546);
  ch->d3d_vertex_data_imm[0][i] = uint32_as_float(param);
  if (i == 3)
    BX_GEFORCE_THIS d3d_process_vertex(ch, true);
}

void bx_geforce_c::d3d_mh_0096_30c(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x003;
  ch->d3d_vertex_data_imm[ch->d3d_attrib_in_normal][i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_0096_314(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x003;
  ch->d3d_vertex_data_imm[ch->d3d_attrib_in_color[0]][i] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_0096_318(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method & 0x003;
  ch->d3d_vertex_data_imm[ch->d3d_attrib_in_color[0]][i] = uint32_as_float(param);
  if (i == 2)
    ch->d3d_vertex_data_imm[ch->d3d_attrib_in_color[0]][3] = 1.0f;
}

void bx_geforce_c::d3d_mh_0096_31b(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  unpack_attribute(param, false,
    ch->d3d_vertex_data_imm[ch->d3d_attrib_in_color[0]]);
}

void bx_geforce_c::d3d_mh_texcoord(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u method_offset = method - (cls == 0x0096 ? 0x324 : 0x564);
  Bit32u texcoord_index = method_offset / 10;
  Bit32u texcoord_method = method_offset % 10;
  float* texcoord = ch->d3d_vertex_data_imm[
    ch->d3d_attrib_in_tex_coord[texcoord_index]];
  // TEXCOORD3_4F/4S may require special handling
  if (texcoord_method >= 0 && texcoord_method <= 1) {
    if (texcoord_method == 1) {
      texcoord[2] = 0.0f;
      texcoord[3] = 1.0f;
    }
    texcoord[texcoord_method] = uint32_as_float(param);
  } else if (texcoord_method == 2) {
    texcoord[0] = (Bit16s)(param & 0xffff);
    texcoord[1] = (Bit16s)(param >> 16);
    texcoord[2] = 0.0f;
    texcoord[3] = 1.0f;
  } else if (texcoord_method >= 4 && texcoord_method <= 7)
    texcoord[texcoord_method - 4] = uint32_as_float(param);
}

void bx_geforce_c::d3d_mh_0097_5c8(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i = method - (cls == 0x0097 ? 0x5c8 : 0x5a0);
  ch->d3d_vertex_data_array_offset[i] = param;
}

void bx_geforce_c::d3d_mh_vertex_data_base_index(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_vertex_data_base_index = param;
}

void bx_geforce_c::d3d_mh_vertex_data_array_format(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u i;
  if (cls == 0x0096) {
    Bit32u method_offset = method - 0x340;
    i = method_offset >> 1;
    if ((method_offset & 1) == 0) {
      ch->d3d_vertex_data_array_offset[i] = param;
      return;
    }
  } else {
    i = method - (cls == 0x0097 ? 0x5d8 : 0x5d0);
  }
  ch->d3d_vertex_data_array_format_stride[i] = (param >> 8) & 0xff;
  ch->d3d_vertex_data_array_format_dx[i] = (param & 0x00010000) != 0;
  ch->d3d_vertex_data_array_format_homogeneous[i] = (param & 0x01000000) != 0;
  if (!ch->d3d_vertex_data_array_format_dx[i]) {
    ch->d3d_vertex_data_array_format_type[i] = param & 0xf;
    ch->d3d_vertex_data_array_format_size[i] = (param >> 4) & 0xf;
    if (ch->d3d_vertex_data_array_format_size[i] > 4) {
      BX_ERROR(("vertex attribute %d with %d components, using 4", i,
                ch->d3d_vertex_data_array_format_size[i]));
      ch->d3d_vertex_data_array_format_size[i] = 4;
    }
  } else {
    Bit32u dxtype = param & 0xff;
    if (dxtype == 0x44) {
      ch->d3d_vertex_data_array_format_type[i] = 4;
      ch->d3d_vertex_data_array_format_size[i] = 4;
    } else if (dxtype == 0x88) {
      ch->d3d_vertex_data_array_format_type[i] = 2;
      ch->d3d_vertex_data_array_format_size[i] = 1;
    } else if (dxtype == 0x99) {
      ch->d3d_vertex_data_array_format_type[i] = 2;
      ch->d3d_vertex_data_array_format_size[i] = 2;
    } else if (dxtype == 0xaa) {
      ch->d3d_vertex_data_array_format_type[i] = 2;
      ch->d3d_vertex_data_array_format_size[i] = 3;
    } else if (dxtype == 0xbb) {
      ch->d3d_vertex_data_array_format_type[i] = 2;
      ch->d3d_vertex_data_array_format_size[i] = 4;
    } else if (dxtype == 0xcc) {
      ch->d3d_vertex_data_array_format_type[i] = 0;
      ch->d3d_vertex_data_array_format_size[i] = 4;
    } else if (dxtype == 0xee) {
      ch->d3d_vertex_data_array_format_type[i] = 5;
      ch->d3d_vertex_data_array_format_size[i] = 2;
    }
  }
}

void bx_geforce_c::d3d_mh_get_report(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u offset = param & 0x00ffffff;
  BX_GEFORCE_THIS dma_write64(ch->d3d_report_obj, offset + 0x0, BX_GEFORCE_THIS get_current_time());
  BX_GEFORCE_THIS dma_write32(ch->d3d_report_obj, offset + 0x8, 0);
  BX_GEFORCE_THIS dma_write32(ch->d3d_report_obj, offset + 0xC, 0);
}

void bx_geforce_c::d3d_mh_begin_end(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (param != 0) {
    ch->d3d_primitive_done = false;
    ch->d3d_triangle_flip = false;
    ch->d3d_vertex_index = 0;
    ch->d3d_attrib_index = cls == 0x0096 ? 7 : 0;
    ch->d3d_comp_index = 0;
  }
  ch->d3d_begin_end = param;
}

void bx_geforce_c::d3d_mh_array_element16(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS d3d_load_vertex(ch, param & 0x0000ffff);
  BX_GEFORCE_THIS d3d_load_vertex(ch, param >> 16);
}

void bx_geforce_c::d3d_mh_array_element32(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS d3d_load_vertex(ch, param);
}

void bx_geforce_c::d3d_mh_draw_arrays(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u vertex_first = param & 0x00ffffff;
  Bit32u vertex_last = vertex_first + (param >> 24);
  for (Bit32u v = vertex_first; v <= vertex_last; v++)
    BX_GEFORCE_THIS d3d_load_vertex(ch, v);
}

void bx_geforce_c::d3d_mh_inline_array(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (cls == 0x0096)
    while (ch->d3d_vertex_data_array_format_size[ch->d3d_attrib_index] == 0) {
      for (Bit32u ci = 0; ci < 4; ci++) {
        ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][ci] =
          ch->d3d_vertex_data_imm[ch->d3d_attrib_index][ci];
      }
      ch->d3d_attrib_index--;
    }
  if (ch->d3d_comp_index == 0) {
    ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][2] = 0.0f;
    ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][3] = 1.0f;
  }
  Bit32u format_type = ch->d3d_vertex_data_array_format_type[ch->d3d_attrib_index];
  if ((format_type == 0 || format_type == 4) &&
      ch->d3d_vertex_data_array_format_size[ch->d3d_attrib_index] == 4) {
    unpack_attribute(param, format_type == 0,
      ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index]);
    ch->d3d_comp_index = 4;
  } else if (format_type == 5 && ch->d3d_vertex_data_array_format_size[ch->d3d_attrib_index] == 2) {
    ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][0] = (float)(Bit16s)param;
    ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][1] = (float)(Bit16s)(param >> 16);
    ch->d3d_comp_index = 2;
  } else {
    ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][
      ch->d3d_comp_index++] = uint32_as_float(param);
  }
  bool process = false;
  while (ch->d3d_comp_index ==
         ch->d3d_vertex_data_array_format_size[ch->d3d_attrib_index]) {
    if (ch->d3d_comp_index == 0) {
      for (Bit32u ci = 0; ci < 4; ci++) {
        ch->d3d_vertex_data[ch->d3d_vertex_index][ch->d3d_attrib_index][ci] =
          ch->d3d_vertex_data_imm[ch->d3d_attrib_index][ci];
      }
    } else {
      ch->d3d_comp_index = 0;
    }
    if (cls == 0x0096) {
      if (ch->d3d_attrib_index == 0) {
        ch->d3d_attrib_index = 7;
        process = true;
        break;
      } else {
        ch->d3d_attrib_index--;
      }
    } else {
      if (ch->d3d_attrib_index == 15) {
        ch->d3d_attrib_index = 0;
        process = true;
        break;
      } else {
        ch->d3d_attrib_index++;
      }
    }
  }
  if (process)
    BX_GEFORCE_THIS d3d_process_vertex(ch, false);
}

void bx_geforce_c::d3d_mh_index_array_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_index_array_offset = param;
}

void bx_geforce_c::d3d_mh_index_array_dma(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_index_array_dma = (param & 1) != 0;
  ch->d3d_index_array_type_16 = ((param >> 4) & 1) != 0;
}

void bx_geforce_c::d3d_mh_0497_609(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u vertex_first = param & 0x00ffffff;
  Bit32u vertex_last = vertex_first + (param >> 24);
  Bit32u index_array_obj = ch->d3d_index_array_dma ?
    ch->d3d_vertex_b_obj : ch->d3d_vertex_a_obj;
  for (Bit32u v = vertex_first; v <= vertex_last; v++) {
    Bit32u vertex_array_index;
    if (ch->d3d_index_array_type_16) {
      vertex_array_index = BX_GEFORCE_THIS dma_read16(index_array_obj, ch->d3d_index_array_offset + v * 2);
      if (vertex_array_index == 0xFFFF)
        continue;
    } else
      vertex_array_index = BX_GEFORCE_THIS dma_read32(index_array_obj, ch->d3d_index_array_offset + v * 4);
    BX_GEFORCE_THIS d3d_load_vertex(ch, vertex_array_index);
  }
}

void bx_geforce_c::d3d_mh_0097_60a(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  if (ch->d3d_vertex_index != 2) {
    for (Bit32u ai = 0; ai < ch->d3d_attrib_count; ai++) {
      for (Bit32u ci = 0; ci < 4; ci++) {
        ch->d3d_vertex_data[ch->d3d_vertex_index][ai][ci] =
          ch->d3d_vertex_data[2 - (param & 1)][ai][ci];
      }
    }
  }
  BX_GEFORCE_THIS d3d_process_vertex(ch, false);
}

void bx_geforce_c::d3d_mh_0497_610(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u texture_index = method & 0x00f;
  gf_texture* tex = &ch->d3d_texture[texture_index];
  if (cls == 0x0497) {
    tex->pal_dma_obj = (param & 1) == 1 ? ch->d3d_b_obj : ch->d3d_a_obj;
    tex->pal_ofs = param & 0xffffffc0;
  } else {
    tex->pitch = param & 0x000fffff;
    tex->size_npot[2] = param >> 20;
    texture_update_size(tex, cls);
  }
}

void bx_geforce_c::d3d_mh_0097_620(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u comp_index = method & 1;
  Bit32u attrib_index = (method >> 1) & 0xf;
  ch->d3d_vertex_data_imm[attrib_index][comp_index] = uint32_as_float(param);
  if (comp_index == 1) {
    ch->d3d_vertex_data_imm[attrib_index][2] = 0.0f;
    ch->d3d_vertex_data_imm[attrib_index][3] = 1.0f;
    if (attrib_index == 0)
      BX_GEFORCE_THIS d3d_process_vertex(ch, true);
  }
}

void bx_geforce_c::d3d_mh_0097_640(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u attrib_index = method & 0xf;
  ch->d3d_vertex_data_imm[attrib_index][0] = (Bit16s)(param & 0xffff);
  ch->d3d_vertex_data_imm[attrib_index][1] = (Bit16s)(param >> 16);
  ch->d3d_vertex_data_imm[attrib_index][2] = 0.0f;
  ch->d3d_vertex_data_imm[attrib_index][3] = 1.0f;
  if (attrib_index == 0)
    BX_GEFORCE_THIS d3d_process_vertex(ch, true);
}

void bx_geforce_c::d3d_mh_0097_650(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u attrib_index = method & 0xf;
  unpack_attribute(param, false, ch->d3d_vertex_data_imm[attrib_index]);
  if (attrib_index == 0)
    BX_GEFORCE_THIS d3d_process_vertex(ch, true);
}

void bx_geforce_c::d3d_mh_0097_680(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u comp_index = method & 3;
  Bit32u attrib_index = (method >> 2) & 0xf;
  ch->d3d_vertex_data_imm[attrib_index][comp_index] = uint32_as_float(param);
  if (comp_index == 3 && attrib_index == 0)
    BX_GEFORCE_THIS d3d_process_vertex(ch, true);
}

void bx_geforce_c::d3d_mh_texture(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u method_offset = method -
    (cls == 0x0096 ? 0x086 : (cls == 0x0097 ? 0x6c0 : 0x680));
  Bit32u texture_index;
  Bit32u texture_method;
  if (cls == 0x0096) {
    texture_index = method_offset & 1;
    texture_method = method_offset >> 1;
  } else {
    texture_index = method_offset >> (cls == 0x0097 ? 4 : 3);
    texture_method = method_offset & (cls == 0x0097 ? 0xf : 7);
  }
  gf_texture* tex = &ch->d3d_texture[texture_index];
  if (texture_method == 0)
    tex->offset = param;
  else if (texture_method == 1) {
    tex->dma_obj = (param & 3) == 1 ? ch->d3d_a_obj : ch->d3d_b_obj;
    tex->cubemap = (param & 4) != 0;
    if (cls == 0x0096) {
      tex->dimensions = 2;
      tex->format = (param >> 7) & 0x1f;
      tex->levels = (param >> 12) & 0xf;
      tex->size_log[0] = (param >> 16) & 0xf;
      tex->size_log[1] = (param >> 20) & 0xf;
      tex->size_log[2] = 0;
      tex->wrap[0] = (param >> 24) & 0xf;
      tex->wrap[1] = (param >> 28) & 0xf;
      tex->wrap[2] = 1; // WRAP
    } else {
      tex->dimensions = (param >> 4) & 0xf;
      if (tex->dimensions < 1 || tex->dimensions > 3) {
        BX_ERROR(("Texture with %d dimensions, using 2", tex->dimensions));
        tex->dimensions = 2;
      }
      tex->format = (param >> 8) & 0xff;
      tex->levels = (param >> 16) & 0xf;
      tex->size_log[0] = (param >> 20) & 0xf;
      tex->size_log[1] = (param >> 24) & 0xf;
      tex->size_log[2] = (param >> 28) & 0xf;
    }
    if (tex->levels == 0) {
      BX_ERROR(("Texture with 0 mipmap levels, using 1"));
      tex->levels = 1;
    }
    d3d_texture_process_format(tex);
    texture_update_size(tex, cls);
  } else if (texture_method == 2 && cls != 0x0096) {
    tex->wrap[0] = (param >> 0) & 0xf;
    tex->wrap[1] = (param >> 8) & 0xf;
    tex->wrap[2] = (param >> 16) & 0xf;
  } else if ((texture_method == 2 && cls == 0x0096) ||
             (texture_method == 3 && cls != 0x0096)) {
    tex->control0 = param;
    if (cls == 0x4097)
      tex->enabled = param >> 31;
    else
      tex->enabled = (param >> 30) & 1;
    if (cls == 0x0096)
      ch->d3d_tex_shader_op[texture_index] = tex->enabled ? 0x01 : 0x00;
  } else if ((texture_method == 3 && cls == 0x0096) ||
             (texture_method == 4 && cls != 0x0096)) {
    for (Bit32u i = 0; i < 4; i++) {
      tex->s0[i] = (param >> (8 + i * 2)) & 3;
      tex->s1[i] = (param >> (i * 2)) & 3;
    }
    if (cls <= 0x0497) {
      tex->pitch = param >> 16;
      texture_update_size(tex, cls);
    }
  } else if ((texture_method == 6 && cls == 0x0096) ||
             (texture_method == 5 && cls != 0x0096)) {
    if (cls != 0x0096) {
      tex->filter_min = (param >> 16) & 7;
      tex->filter_mag = (param >> 24) & 7;
      Bit32u signed_argb = param >> 28;
      tex->signed_any = signed_argb != 0;
      for (Bit32u i = 0; i < 4; i++)
        tex->signed_comp[i] = (signed_argb & (1 << i)) != 0;
    } else {
      tex->filter_min = (param >> 24) & 7;
      tex->filter_mag = (param >> 28) & 7;
      tex->signed_any = false;
    }
  } else if ((texture_method == 5 && cls == 0x0096) ||
             (texture_method == 7 && cls == 0x0097) ||
             (texture_method == 6 && cls >= 0x0497)) {
    tex->size_npot[0] = param >> 16;
    tex->size_npot[1] = param & 0x0000ffff;
    texture_update_size(tex, cls);
  } else if ((texture_method == 7 && cls == 0x0096) ||
             (texture_method == 8 && cls == 0x0097)) {
    tex->pal_dma_obj = (param & 1) == 1 ? ch->d3d_b_obj : ch->d3d_a_obj;
    tex->pal_ofs = param & 0xffffffc0;
  } else if ((texture_method == 9 && cls == 0x0097) ||
             (texture_method == 7 && cls >= 0x0497)) {
    tex->border_color[0] = ((param >> 16) & 0xff) / 255.0f;
    tex->border_color[1] = ((param >> 8) & 0xff) / 255.0f;
    tex->border_color[2] = ((param >> 0) & 0xff) / 255.0f;
    tex->border_color[3] = ((param >> 24) & 0xff) / 255.0f;
  } else if (texture_method >= 10 && texture_method <= 13 && cls == 0x0097) {
    tex->bem_matrix[texture_method - 10] = uint32_as_float(param);
  } else if (texture_method == 14 && cls == 0x0097) {
    tex->lum_scale = uint32_as_float(param);
  } else if (texture_method == 15 && cls == 0x0097) {
    tex->lum_offset = uint32_as_float(param);
  }
}

void bx_geforce_c::d3d_mh_shader_control(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_shader_control = param;
}

void bx_geforce_c::d3d_mh_semaphore_offset(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_semaphore_offset = param;
}

void bx_geforce_c::d3d_mh_75c(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  BX_GEFORCE_THIS dma_write32(ch->d3d_semaphore_obj, ch->d3d_semaphore_offset, param);
}

void bx_geforce_c::d3d_mh_75d(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  // Semaphore release mechanism should be used instead
  BX_GEFORCE_THIS crtc_start = param;
  BX_GEFORCE_THIS svga_needs_update_mode = 1;
}

void bx_geforce_c::d3d_mh_zstencil_clear_value(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_zstencil_clear_value = param;
}

void bx_geforce_c::d3d_mh_color_clear_value(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_color_clear_value = param;
}

void bx_geforce_c::d3d_mh_clear_surface(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_clear_surface = param;
  BX_GEFORCE_THIS d3d_clear_surface(ch);
}

void bx_geforce_c::d3d_mh_combiner_color_ocw(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  Bit32u s = method - (cls == 0x0096 ? 0x0a0 : 0x790);
  ch->d3d_combiner_stages[s].color_ocw = param;
}

void bx_geforce_c::d3d_mh_combiner_control(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_combiner_num_stages = param & 0xf;
  if (ch->d3d_combiner_num_stages > 8) {
    BX_ERROR(("register combiners: %d stages, using 8", ch->d3d_combiner_num_stages));
    ch->d3d_combiner_num_stages = 8;
  }
  ch->d3d_combiner_unique_c0 = (param >> 12) & 1;
  ch->d3d_combiner_unique_c1 = (param >> 16) & 1;
}

void bx_geforce_c::d3d_mh_tex_shader_op(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  for (Bit32u i = 0; i < 4; i++)
    ch->d3d_tex_shader_op[i] = (param >> (i * 5)) & 0x1f;
}

void bx_geforce_c::d3d_mh_tex_shader_dotmapping(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_tex_shader_dotmapping[1] = (param >> 0) & 0xf;
  ch->d3d_tex_shader_dotmapping[2] = (param >> 4) & 0xf;
  ch->d3d_tex_shader_dotmapping[3] = (param >> 8) & 0xf;
}

void bx_geforce_c::d3d_mh_tex_shader_previous(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_tex_shader_previous[2] = (param >> 16) & 3;
  ch->d3d_tex_shader_previous[3] = (param >> 20) & 3;
}

void bx_geforce_c::d3d_mh_transform_execution_mode(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_transform_execution_mode = param;
}

void bx_geforce_c::d3d_mh_transform_program_load(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_transform_program_load = param;
}

void bx_geforce_c::d3d_mh_transform_program_start(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_transform_program_start = param;
}

void bx_geforce_c::d3d_mh_transform_constant_load(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_transform_constant_load = param;
}

void bx_geforce_c::d3d_mh_4097_7f1(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  ch->d3d_attrib_out_color[0] = param & 0xf;
  ch->d3d_attrib_out_color[1] = (param >> 4) & 0xf;
  ch->d3d_attrib_out_fogc = (param >> 24) == 6 ? 5 : 1; // hack
}

void bx_geforce_c::d3d_mh_4097_7f2(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  for (Bit32u i = 0; i < 8; i++)
    ch->d3d_attrib_out_tex_coord[i] = (param >> (i * 4)) & 0xf;
}

void bx_geforce_c::d3d_mh_4097_7f3(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  for (Bit32u i = 0; i < 2; i++)
    ch->d3d_attrib_out_tex_coord[i + 8] = (param >> (i * 4)) & 0xf;
}

void bx_geforce_c::d3d_mh_4097_7fd(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
  for (Bit32u i = 0; i < 32; i++)
    ch->d3d_attrib_out_enable[i] = (bool)((param >> i) & 1);
  ch->d3d_fog_enable = ch->d3d_attrib_out_enable[4];
}


void bx_geforce_c::empty_method_handler(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
}


void bx_geforce_c::set_method_handler(Bit32u cls, Bit32u method, gf_method_handler handler)
{
  if (cls >= GEFORCE_CLASS_COUNT) {
    BX_PANIC(("set_method_handler: wrong class 0x%08x", cls));
    return;
  }
  if (method >= GEFORCE_METHOD_COUNT) {
    BX_PANIC(("set_method_handler: wrong method 0x%08x", method));
    return;
  }
  if (BX_GEFORCE_THIS class_method_handlers[cls][method] == &bx_geforce_c::empty_method_handler)
    BX_GEFORCE_THIS class_method_handlers[cls][method] = handler;
  else
    BX_PANIC(("set_method_handler: class 0x%04x method 0x%03x is already set", cls, method));
}

void bx_geforce_c::set_method_handler(Bit32u cls, Bit32u method_start, Bit32u method_end, gf_method_handler handler)
{
  if (method_start > method_end) {
    BX_PANIC(("set_method_handler: method_start 0x%08x > method_end 0x%08x", method_start, method_end));
    return;
  }
  for (Bit32u i = method_start; i <= method_end; i++)
    set_method_handler(cls, i, handler);
}

void bx_geforce_c::set_gdi_method_handler(Bit32u cl004a, Bit32u cl004b,
  Bit32u method_start, Bit32u method_end, gf_method_handler handler)
{
  if (cl004a)
    set_method_handler(0x004a, method_start, method_end, handler);
  if (cl004b)
    set_method_handler(0x004b, method_start, method_end, handler);
}

void bx_geforce_c::set_gdi_method_handler(Bit32u cl004a, Bit32u cl004b,
  Bit32u method, gf_method_handler handler)
{
  if (cl004a)
    set_method_handler(0x004a, method, handler);
  if (cl004b)
    set_method_handler(0x004b, method, handler);
}

void bx_geforce_c::set_d3d_method_handler(Bit32u cl0096, Bit32u cl0097,
  Bit32u cl0497, Bit32u cl4097, Bit32u method_start, Bit32u method_end, gf_method_handler handler)
{
  if (cl0096)
    set_method_handler(0x0096, method_start, method_end, handler);
  if (cl0097)
    set_method_handler(0x0097, method_start, method_end, handler);
  if (cl0497)
    set_method_handler(0x0497, method_start, method_end, handler);
  if (cl4097)
    set_method_handler(0x4097, method_start, method_end, handler);
}

void bx_geforce_c::set_d3d_method_handler(Bit32u cl0096, Bit32u cl0097,
  Bit32u cl0497, Bit32u cl4097, Bit32u method, gf_method_handler handler)
{
  if (cl0096)
    set_method_handler(0x0096, method, handler);
  if (cl0097)
    set_method_handler(0x0097, method, handler);
  if (cl0497)
    set_method_handler(0x0497, method, handler);
  if (cl4097)
    set_method_handler(0x4097, method, handler);
}

void bx_geforce_c::init_method_handlers()
{
  for (int i = 0; i < GEFORCE_METHOD_COUNT; i++) {
    BX_GEFORCE_THIS empty_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0019_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0039_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0043_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0044_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl004a_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl004b_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0052_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0057_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl005c_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl005e_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl005f_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0061_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0062_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0064_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0066_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0072_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl007b_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0089_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0096_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0097_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl0497_method_handlers[i] = &bx_geforce_c::empty_method_handler;
    BX_GEFORCE_THIS cl4097_method_handlers[i] = &bx_geforce_c::empty_method_handler;
  }
  for (int i = 0; i < GEFORCE_CLASS_COUNT; i++)
    BX_GEFORCE_THIS class_method_handlers[i] = BX_GEFORCE_THIS empty_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0018] = BX_GEFORCE_THIS cl0044_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0019] = BX_GEFORCE_THIS cl0019_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x001c] = BX_GEFORCE_THIS cl005c_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x001e] = BX_GEFORCE_THIS cl005e_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0021] = BX_GEFORCE_THIS cl0061_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0039] = BX_GEFORCE_THIS cl0039_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0043] = BX_GEFORCE_THIS cl0043_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0044] = BX_GEFORCE_THIS cl0044_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x004a] = BX_GEFORCE_THIS cl004a_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x004b] = BX_GEFORCE_THIS cl004b_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0052] = BX_GEFORCE_THIS cl0052_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0057] = BX_GEFORCE_THIS cl0057_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x005c] = BX_GEFORCE_THIS cl005c_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x005e] = BX_GEFORCE_THIS cl005e_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x005f] = BX_GEFORCE_THIS cl005f_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0061] = BX_GEFORCE_THIS cl0061_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0062] = BX_GEFORCE_THIS cl0062_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0064] = BX_GEFORCE_THIS cl0064_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0065] = BX_GEFORCE_THIS cl0061_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0066] = BX_GEFORCE_THIS cl0066_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0072] = BX_GEFORCE_THIS cl0072_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x007b] = BX_GEFORCE_THIS cl007b_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0089] = BX_GEFORCE_THIS cl0089_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0076] = BX_GEFORCE_THIS cl0066_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x008a] = BX_GEFORCE_THIS cl0061_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0096] = BX_GEFORCE_THIS cl0096_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0097] = BX_GEFORCE_THIS cl0097_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x009e] = BX_GEFORCE_THIS cl0052_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x009f] = BX_GEFORCE_THIS cl005f_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x035c] = BX_GEFORCE_THIS cl005c_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0362] = BX_GEFORCE_THIS cl0062_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0364] = BX_GEFORCE_THIS cl0064_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0366] = BX_GEFORCE_THIS cl0066_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x037b] = BX_GEFORCE_THIS cl007b_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0389] = BX_GEFORCE_THIS cl0089_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x038a] = BX_GEFORCE_THIS cl0061_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x039e] = BX_GEFORCE_THIS cl0052_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x0497] = BX_GEFORCE_THIS cl0497_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x305c] = BX_GEFORCE_THIS cl005c_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x3062] = BX_GEFORCE_THIS cl0062_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x3064] = BX_GEFORCE_THIS cl0064_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x3066] = BX_GEFORCE_THIS cl0066_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x307b] = BX_GEFORCE_THIS cl007b_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x3089] = BX_GEFORCE_THIS cl0089_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x308a] = BX_GEFORCE_THIS cl0061_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x309e] = BX_GEFORCE_THIS cl0052_method_handlers;
  BX_GEFORCE_THIS class_method_handlers[0x4097] = BX_GEFORCE_THIS cl4097_method_handlers;

  set_method_handler(0x0019, 0x0c0, &bx_geforce_c::clip_mh_yx);
  set_method_handler(0x0019, 0x0c1, &bx_geforce_c::clip_mh_height_width);

  set_method_handler(0x0039, 0x061, &bx_geforce_c::m2mf_mh_src);
  set_method_handler(0x0039, 0x062, &bx_geforce_c::m2mf_mh_dst);
  set_method_handler(0x0039, 0x0c3, &bx_geforce_c::m2mf_mh_src_offset);
  set_method_handler(0x0039, 0x0c4, &bx_geforce_c::m2mf_mh_dst_offset);
  set_method_handler(0x0039, 0x0c5, &bx_geforce_c::m2mf_mh_src_pitch);
  set_method_handler(0x0039, 0x0c6, &bx_geforce_c::m2mf_mh_dst_pitch);
  set_method_handler(0x0039, 0x0c7, &bx_geforce_c::m2mf_mh_line_length);
  set_method_handler(0x0039, 0x0c8, &bx_geforce_c::m2mf_mh_line_count);
  set_method_handler(0x0039, 0x0c9, &bx_geforce_c::m2mf_mh_format);
  set_method_handler(0x0039, 0x0ca, &bx_geforce_c::m2mf_mh_buffer_notify); 

  set_method_handler(0x0043, 0x0c0, &bx_geforce_c::rop_mh_rop);

  set_method_handler(0x0044, 0x0c1, &bx_geforce_c::patt_mh_format);
  set_method_handler(0x0044, 0x0c2, &bx_geforce_c::patt_mh_shape);
  set_method_handler(0x0044, 0x0c3, &bx_geforce_c::patt_mh_type_color);
  set_method_handler(0x0044, 0x0c4, &bx_geforce_c::patt_mh_bg_color);
  set_method_handler(0x0044, 0x0c5, &bx_geforce_c::patt_mh_fg_color);
  set_method_handler(0x0044, 0x0c6, 0x0c7, &bx_geforce_c::patt_mh_data_mono);
  set_method_handler(0x0044, 0x100, 0x10f, &bx_geforce_c::patt_mh_data_color8);
  set_method_handler(0x0044, 0x140, 0x15f, &bx_geforce_c::patt_mh_data_color16);
  set_method_handler(0x0044, 0x1c0, 0x1ff, &bx_geforce_c::patt_mh_data_color32);

  set_gdi_method_handler(1, 1, 0x0bf, &bx_geforce_c::gdi_mh_operation);
  set_gdi_method_handler(1, 1, 0x0c0, &bx_geforce_c::gdi_mh_color_fmt);
  set_gdi_method_handler(1, 1, 0x0c1, &bx_geforce_c::gdi_mh_mono_fmt);
  set_gdi_method_handler(1, 1, 0x0ff, &bx_geforce_c::gdi_mh_rect_color);
  for (int i = 0; i < 0x20; i++) {
    set_gdi_method_handler(1, 1, 0x100 + i * 2, &bx_geforce_c::gdi_mh_rect_xy);
    set_gdi_method_handler(1, 1, 0x101 + i * 2, &bx_geforce_c::gdi_mh_rect_wh);
  }
  set_gdi_method_handler(1, 1, 0x17d, &bx_geforce_c::gdi_mh_clip_yx0);
  set_gdi_method_handler(1, 1, 0x17e, &bx_geforce_c::gdi_mh_clip_yx1);
  set_gdi_method_handler(1, 1, 0x17f, &bx_geforce_c::gdi_mh_rect_color);
  for (int i = 0; i < 0x20; i++) {
    set_gdi_method_handler(1, 1, 0x180 + i * 2, &bx_geforce_c::gdi_mh_rect_yx0);
    set_gdi_method_handler(1, 1, 0x181 + i * 2, &bx_geforce_c::gdi_mh_rect_yx1);
  }
  set_gdi_method_handler(1, 0, 0x1fb, &bx_geforce_c::gdi_mh_clip_yx0);
  set_gdi_method_handler(0, 1, 0x2fb, &bx_geforce_c::gdi_mh_clip_yx0);
  set_gdi_method_handler(1, 0, 0x1fc, &bx_geforce_c::gdi_mh_clip_yx1);
  set_gdi_method_handler(0, 1, 0x2fc, &bx_geforce_c::gdi_mh_clip_yx1);
  set_gdi_method_handler(1, 0, 0x1fd, &bx_geforce_c::gdi_mh_fg_color);
  set_gdi_method_handler(0, 1, 0x2fd, &bx_geforce_c::gdi_mh_fg_color);
  set_gdi_method_handler(1, 0, 0x1fe, &bx_geforce_c::gdi_mh_image_swh);
  set_gdi_method_handler(0, 1, 0x2fe, &bx_geforce_c::gdi_mh_image_swh);
  set_gdi_method_handler(1, 0, 0x1ff, &bx_geforce_c::gdi_mh_image_xy);
  set_gdi_method_handler(0, 1, 0x2ff, &bx_geforce_c::gdi_mh_image_xy);
  set_gdi_method_handler(1, 0, 0x200, 0x27f, &bx_geforce_c::gdi_mh_blit0);
  set_gdi_method_handler(0, 1, 0x300, 0x37f, &bx_geforce_c::gdi_mh_blit0);
  set_gdi_method_handler(1, 0, 0x2f9, &bx_geforce_c::gdi_mh_clip_yx0);
  set_gdi_method_handler(0, 1, 0x4f9, &bx_geforce_c::gdi_mh_clip_yx0);
  set_gdi_method_handler(1, 0, 0x2fa, &bx_geforce_c::gdi_mh_clip_yx1);
  set_gdi_method_handler(0, 1, 0x4fa, &bx_geforce_c::gdi_mh_clip_yx1);
  set_gdi_method_handler(1, 0, 0x2fb, &bx_geforce_c::gdi_mh_bg_color);
  set_gdi_method_handler(0, 1, 0x4fb, &bx_geforce_c::gdi_mh_bg_color);
  set_gdi_method_handler(1, 0, 0x2fc, &bx_geforce_c::gdi_mh_fg_color);
  set_gdi_method_handler(0, 1, 0x4fc, &bx_geforce_c::gdi_mh_fg_color);
  set_gdi_method_handler(1, 0, 0x2fd, &bx_geforce_c::gdi_mh_image_swh);
  set_gdi_method_handler(0, 1, 0x4fd, &bx_geforce_c::gdi_mh_image_swh);
  set_gdi_method_handler(1, 0, 0x2fe, &bx_geforce_c::gdi_mh_image_dwh);
  set_gdi_method_handler(0, 1, 0x4fe, &bx_geforce_c::gdi_mh_image_dwh);
  set_gdi_method_handler(1, 0, 0x2ff, &bx_geforce_c::gdi_mh_image_xy);
  set_gdi_method_handler(0, 1, 0x4ff, &bx_geforce_c::gdi_mh_image_xy);
  set_gdi_method_handler(1, 0, 0x300, 0x37f, &bx_geforce_c::gdi_mh_blit1);
  set_gdi_method_handler(0, 1, 0x500, 0x57f, &bx_geforce_c::gdi_mh_blit1);
  set_gdi_method_handler(1, 1, 0x3fd, &bx_geforce_c::gdi_mh_clip_yx0);
  set_gdi_method_handler(1, 1, 0x3fe, &bx_geforce_c::gdi_mh_clip_yx1);
  set_gdi_method_handler(1, 1, 0x3ff, &bx_geforce_c::gdi_mh_fg_color);

  set_method_handler(0x0052, 0x061, &bx_geforce_c::swzs_mh_img_obj);
  set_method_handler(0x0052, 0x0c0, &bx_geforce_c::swzs_mh_fmt);
  set_method_handler(0x0052, 0x0c1, &bx_geforce_c::swzs_mh_ofs);

  set_method_handler(0x0057, 0x0c0, &bx_geforce_c::chroma_mh_color_fmt);
  set_method_handler(0x0057, 0x0c1, &bx_geforce_c::chroma_mh_color);

  set_method_handler(0x005c, 0x0bf, &bx_geforce_c::lin_mh_operation);
  set_method_handler(0x005c, 0x0c0, &bx_geforce_c::lin_mh_color_fmt);
  set_method_handler(0x005c, 0x0c1, &bx_geforce_c::lin_mh_color);
  for (int i = 0; i < 0x10; i++) {
    set_method_handler(0x005c, 0x100 + i * 2, &bx_geforce_c::lin_mh_yx0);
    set_method_handler(0x005c, 0x101 + i * 2, &bx_geforce_c::lin_mh_yx1);
  }
  for (int i = 0; i < 8; i++) {
    set_method_handler(0x005c, 0x120 + i * 4, &bx_geforce_c::lin_mh_x0);
    set_method_handler(0x005c, 0x121 + i * 4, &bx_geforce_c::lin_mh_y0);
    set_method_handler(0x005c, 0x122 + i * 4, &bx_geforce_c::lin_mh_x1);
    set_method_handler(0x005c, 0x123 + i * 4, &bx_geforce_c::lin_mh_y1);
  }
  set_method_handler(0x005c, 0x140, 0x15f, &bx_geforce_c::lin_mh_yx1_poly);
  for (int i = 0; i < 0x10; i++) {
    set_method_handler(0x005c, 0x160 + i * 2, &bx_geforce_c::lin_mh_x1_poly);
    set_method_handler(0x005c, 0x161 + i * 2, &bx_geforce_c::lin_mh_y1_poly);
  }

  set_method_handler(0x005e, 0x0bf, &bx_geforce_c::rect_mh_operation);
  set_method_handler(0x005e, 0x0c0, &bx_geforce_c::rect_mh_color_fmt);
  set_method_handler(0x005e, 0x0c1, &bx_geforce_c::rect_mh_color);
  for (int i = 0; i < 0x10; i++) {
    set_method_handler(0x005e, 0x100 + i * 2, &bx_geforce_c::rect_mh_yx);
    set_method_handler(0x005e, 0x101 + i * 2, &bx_geforce_c::rect_mh_hw);
  }

  set_method_handler(0x005f, 0x061, &bx_geforce_c::blit_mh_color_key_enable);
  set_method_handler(0x005f, 0x0bf, &bx_geforce_c::blit_mh_operation);
  set_method_handler(0x005f, 0x0c0, &bx_geforce_c::blit_mh_syx);
  set_method_handler(0x005f, 0x0c1, &bx_geforce_c::blit_mh_dyx);
  set_method_handler(0x005f, 0x0c2, &bx_geforce_c::blit_mh_hw);

  set_method_handler(0x0061, 0x061, &bx_geforce_c::ifc_mh_color_key_enable);
  set_method_handler(0x0061, 0x062, &bx_geforce_c::ifc_mh_clip_enable);
  set_method_handler(0x0061, 0x0bf, &bx_geforce_c::ifc_mh_operation);
  set_method_handler(0x0061, 0x0c0, &bx_geforce_c::ifc_mh_color_fmt);
  set_method_handler(0x0061, 0x0c1, &bx_geforce_c::ifc_mh_ofs_yx);
  set_method_handler(0x0061, 0x0c2, &bx_geforce_c::ifc_mh_dst_height_width);
  set_method_handler(0x0061, 0x0c3, &bx_geforce_c::ifc_mh_src_height_width);
  set_method_handler(0x0061, 0x100, 0x7ff, &bx_geforce_c::ifc_mh_ifc);

  set_method_handler(0x0062, 0x061, &bx_geforce_c::s2d_mh_img_src);
  set_method_handler(0x0062, 0x062, &bx_geforce_c::s2d_mh_img_dst);
  set_method_handler(0x0062, 0x0c0, &bx_geforce_c::s2d_mh_color_fmt);
  set_method_handler(0x0062, 0x0c1, &bx_geforce_c::s2d_mh_pitch);
  set_method_handler(0x0062, 0x0c2, &bx_geforce_c::s2d_mh_ofs_src);
  set_method_handler(0x0062, 0x0c3, &bx_geforce_c::s2d_mh_ofs_dst);

  set_method_handler(0x0064, 0x061, &bx_geforce_c::iifc_mh_palette);
  set_method_handler(0x0064, 0x0f9, &bx_geforce_c::iifc_mh_operation);
  set_method_handler(0x0064, 0x0fa, &bx_geforce_c::iifc_mh_color_fmt);
  set_method_handler(0x0064, 0x0fb, &bx_geforce_c::iifc_mh_bpp4);
  set_method_handler(0x0064, 0x0fc, &bx_geforce_c::iifc_mh_palette_ofs);
  set_method_handler(0x0064, 0x0fd, &bx_geforce_c::iifc_mh_yx);
  set_method_handler(0x0064, 0x0fe, &bx_geforce_c::iifc_mh_dhw);
  set_method_handler(0x0064, 0x0ff, &bx_geforce_c::iifc_mh_shw);
  set_method_handler(0x0064, 0x100, 0x7ff, &bx_geforce_c::iifc_mh_iifc);

  set_method_handler(0x0066, 0x0bf, &bx_geforce_c::sifc_mh_operation);
  set_method_handler(0x0066, 0x0c0, &bx_geforce_c::sifc_mh_color_fmt);
  set_method_handler(0x0066, 0x0c1, &bx_geforce_c::sifc_mh_shw);
  set_method_handler(0x0066, 0x0c2, &bx_geforce_c::sifc_mh_dxds);
  set_method_handler(0x0066, 0x0c3, &bx_geforce_c::sifc_mh_dydt);
  set_method_handler(0x0066, 0x0c4, &bx_geforce_c::sifc_mh_clip_yx);
  set_method_handler(0x0066, 0x0c5, &bx_geforce_c::sifc_mh_clip_hw);
  set_method_handler(0x0066, 0x0c6, &bx_geforce_c::sifc_mh_syx);
  set_method_handler(0x0066, 0x100, 0x7ff, &bx_geforce_c::sifc_mh_sifc);

  set_method_handler(0x0072, 0x0c0, &bx_geforce_c::beta_mh_beta);

  set_method_handler(0x007b, 0x061, &bx_geforce_c::tfc_mh_swizzled);
  set_method_handler(0x007b, 0x0c0, &bx_geforce_c::tfc_mh_color_fmt);
  set_method_handler(0x007b, 0x0c1, &bx_geforce_c::tfc_mh_yx);
  set_method_handler(0x007b, 0x0c2, &bx_geforce_c::tfc_mh_hw);
  set_method_handler(0x007b, 0x0c3, &bx_geforce_c::tfc_mh_clip_wx);
  set_method_handler(0x007b, 0x0c4, &bx_geforce_c::tfc_mh_clip_hy);
  set_method_handler(0x007b, 0x100, 0x7ff, &bx_geforce_c::tfc_mh_tfc);

  set_method_handler(0x0089, 0x061, &bx_geforce_c::sifm_mh_src);
  set_method_handler(0x0089, 0x066, &bx_geforce_c::sifm_mh_swizzled);
  set_method_handler(0x0089, 0x0c0, &bx_geforce_c::sifm_mh_color_fmt);
  set_method_handler(0x0089, 0x0c1, &bx_geforce_c::sifm_mh_operation);
  set_method_handler(0x0089, 0x0c4, &bx_geforce_c::sifm_mh_dyx);
  set_method_handler(0x0089, 0x0c5, &bx_geforce_c::sifm_mh_dhw);
  set_method_handler(0x0089, 0x0c6, &bx_geforce_c::sifm_mh_dudx);
  set_method_handler(0x0089, 0x0c7, &bx_geforce_c::sifm_mh_dvdy);
  set_method_handler(0x0089, 0x100, &bx_geforce_c::sifm_mh_shw);
  set_method_handler(0x0089, 0x101, &bx_geforce_c::sifm_mh_sfmt);
  set_method_handler(0x0089, 0x102, &bx_geforce_c::sifm_mh_sofs);
  set_method_handler(0x0089, 0x103, &bx_geforce_c::sifm_mh_syx);

  set_d3d_method_handler(1, 1, 1, 1, 0x000, &bx_geforce_c::d3d_mh_object);
  set_d3d_method_handler(1, 1, 1, 1, 0x048, &bx_geforce_c::d3d_mh_flip_read);
  set_d3d_method_handler(1, 1, 1, 1, 0x049, &bx_geforce_c::d3d_mh_flip_write);
  set_d3d_method_handler(1, 1, 1, 1, 0x04a, &bx_geforce_c::d3d_mh_flip_modulo);
  set_d3d_method_handler(1, 1, 1, 1, 0x04b, &bx_geforce_c::d3d_mh_flip_incr);
  set_d3d_method_handler(1, 1, 1, 1, 0x04c, &bx_geforce_c::d3d_mh_fifo_wait);
  set_d3d_method_handler(1, 1, 1, 1, 0x061, &bx_geforce_c::d3d_mh_a_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x062, &bx_geforce_c::d3d_mh_b_obj);
  set_d3d_method_handler(1, 0, 0, 0, 0x063, &bx_geforce_c::d3d_mh_vertex_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x065, &bx_geforce_c::d3d_mh_color_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x066, &bx_geforce_c::d3d_mh_zeta_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x067, &bx_geforce_c::d3d_mh_vertex_a_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x068, &bx_geforce_c::d3d_mh_vertex_b_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x069, &bx_geforce_c::d3d_mh_semaphore_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x06a, &bx_geforce_c::d3d_mh_report_obj);
  set_d3d_method_handler(1, 1, 1, 1, 0x080, &bx_geforce_c::d3d_mh_clip_horizontal);
  set_d3d_method_handler(1, 1, 1, 1, 0x081, &bx_geforce_c::d3d_mh_clip_vertical);
  set_d3d_method_handler(1, 1, 1, 1, 0x082, &bx_geforce_c::d3d_mh_surface_format);
  set_d3d_method_handler(1, 1, 1, 0, 0x083, &bx_geforce_c::d3d_mh_surface_pitch_a);
  set_d3d_method_handler(0, 0, 0, 1, 0x083, &bx_geforce_c::d3d_mh_surface_pitch_color);
  set_d3d_method_handler(1, 1, 1, 1, 0x084, &bx_geforce_c::d3d_mh_surface_color_offset);
  set_d3d_method_handler(1, 1, 1, 1, 0x085, &bx_geforce_c::d3d_mh_surface_zeta_offset);
  set_d3d_method_handler(0, 0, 0, 1, 0x08b, &bx_geforce_c::d3d_mh_surface_pitch_zeta);
  set_d3d_method_handler(1, 0, 0, 0, 0x098, 0x099, &bx_geforce_c::d3d_mh_combiner_alpha_icw);
  set_d3d_method_handler(0, 1, 0, 0, 0x098, 0x09f, &bx_geforce_c::d3d_mh_combiner_alpha_icw);
  set_d3d_method_handler(1, 1, 0, 0, 0x0a2, 0x0a3, &bx_geforce_c::d3d_mh_combiner_final);
  set_d3d_method_handler(0, 0, 1, 0, 0x23d, 0x23e, &bx_geforce_c::d3d_mh_combiner_final);
  set_d3d_method_handler(1, 1, 0, 0, 0x0a5, &bx_geforce_c::d3d_mh_0096_0a5);
  set_d3d_method_handler(0, 0, 1, 0, 0x509, &bx_geforce_c::d3d_mh_0096_0a5);
  set_d3d_method_handler(1, 1, 0, 0, 0x0a6, &bx_geforce_c::d3d_mh_0096_0a6);
  set_d3d_method_handler(0, 0, 1, 1, 0x0e4, &bx_geforce_c::d3d_mh_0096_0a6);
  set_d3d_method_handler(1, 1, 0, 0, 0x0a7, &bx_geforce_c::d3d_mh_fog_mode);
  set_d3d_method_handler(0, 0, 1, 1, 0x233, &bx_geforce_c::d3d_mh_fog_mode);
  set_d3d_method_handler(1, 1, 0, 0, 0x0a8, &bx_geforce_c::d3d_mh_fog_gen_mode);
  set_d3d_method_handler(0, 0, 1, 1, 0x232, &bx_geforce_c::d3d_mh_fog_gen_mode);
  set_d3d_method_handler(1, 0, 0, 0, 0x1a0, 0x1a2, &bx_geforce_c::d3d_mh_fog_params);
  set_d3d_method_handler(0, 1, 0, 0, 0x270, 0x272, &bx_geforce_c::d3d_mh_fog_params);
  set_d3d_method_handler(0, 0, 1, 1, 0x234, 0x236, &bx_geforce_c::d3d_mh_fog_params);
  set_d3d_method_handler(1, 1, 0, 0, 0x0a9, &bx_geforce_c::d3d_mh_fog_enable);
  set_d3d_method_handler(0, 0, 1, 0, 0x0db, &bx_geforce_c::d3d_mh_fog_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0aa, &bx_geforce_c::d3d_mh_fog_color);
  set_d3d_method_handler(0, 0, 1, 0, 0x0dc, &bx_geforce_c::d3d_mh_fog_color);
  set_d3d_method_handler(0, 0, 1, 1, 0x0ae, &bx_geforce_c::d3d_mh_window_offset);
  set_d3d_method_handler(0, 0, 1, 1, 0x0b0, 0x0bf, &bx_geforce_c::d3d_mh_window_clip);
  set_d3d_method_handler(1, 1, 0, 0, 0x0c0, &bx_geforce_c::d3d_mh_alpha_test_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c1, &bx_geforce_c::d3d_mh_alpha_test_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0cf, &bx_geforce_c::d3d_mh_alpha_func);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c2, &bx_geforce_c::d3d_mh_alpha_func);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d0, &bx_geforce_c::d3d_mh_alpha_ref);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c3, &bx_geforce_c::d3d_mh_alpha_ref);
  set_d3d_method_handler(1, 1, 0, 0, 0x0c1, &bx_geforce_c::d3d_mh_blend_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c4, &bx_geforce_c::d3d_mh_blend_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0c2, &bx_geforce_c::d3d_mh_cull_face_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x60f, &bx_geforce_c::d3d_mh_cull_face_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0c3, &bx_geforce_c::d3d_mh_depth_test_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x29d, &bx_geforce_c::d3d_mh_depth_test_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0c5, &bx_geforce_c::d3d_mh_lighting_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x516, &bx_geforce_c::d3d_mh_lighting_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0cb, &bx_geforce_c::d3d_mh_stencil_test_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x0ca, &bx_geforce_c::d3d_mh_stencil_test_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d1, &bx_geforce_c::d3d_mh_blend_sfactor_0096);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d2, &bx_geforce_c::d3d_mh_blend_dfactor_0096);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d4, &bx_geforce_c::d3d_mh_blend_equation_0096);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c5, &bx_geforce_c::d3d_mh_blend_sfactor_0497);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c6, &bx_geforce_c::d3d_mh_blend_dfactor_0497);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c8, &bx_geforce_c::d3d_mh_blend_equation_0497);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d3, &bx_geforce_c::d3d_mh_blend_color);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c7, &bx_geforce_c::d3d_mh_blend_color);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d5, &bx_geforce_c::d3d_mh_depth_func);
  set_d3d_method_handler(0, 0, 1, 1, 0x29b, &bx_geforce_c::d3d_mh_depth_func);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d6, &bx_geforce_c::d3d_mh_color_mask);
  set_d3d_method_handler(0, 0, 1, 1, 0x0c9, &bx_geforce_c::d3d_mh_color_mask);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d7, &bx_geforce_c::d3d_mh_depth_write_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x29c, &bx_geforce_c::d3d_mh_depth_write_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d8, &bx_geforce_c::d3d_mh_stencil_mask);
  set_d3d_method_handler(0, 0, 1, 1, 0x0cb, &bx_geforce_c::d3d_mh_stencil_mask);
  set_d3d_method_handler(1, 1, 0, 0, 0x0d9, &bx_geforce_c::d3d_mh_stencil_func);
  set_d3d_method_handler(0, 0, 1, 1, 0x0cc, &bx_geforce_c::d3d_mh_stencil_func);
  set_d3d_method_handler(1, 1, 0, 0, 0x0da, &bx_geforce_c::d3d_mh_stencil_func_ref);
  set_d3d_method_handler(0, 0, 1, 1, 0x0cd, &bx_geforce_c::d3d_mh_stencil_func_ref);
  set_d3d_method_handler(1, 1, 0, 0, 0x0db, &bx_geforce_c::d3d_mh_stencil_func_mask);
  set_d3d_method_handler(0, 0, 1, 1, 0x0ce, &bx_geforce_c::d3d_mh_stencil_func_mask);
  set_d3d_method_handler(1, 1, 0, 0, 0x0dc, &bx_geforce_c::d3d_mh_0096_0dc);
  set_d3d_method_handler(0, 0, 1, 1, 0x0cf, &bx_geforce_c::d3d_mh_0096_0dc);
  set_d3d_method_handler(1, 1, 0, 0, 0x0dd, &bx_geforce_c::d3d_mh_stencil_op_dpfail);
  set_d3d_method_handler(0, 0, 1, 1, 0x0d0, &bx_geforce_c::d3d_mh_stencil_op_dpfail);
  set_d3d_method_handler(1, 1, 0, 0, 0x0de, &bx_geforce_c::d3d_mh_stencil_op_dppass);
  set_d3d_method_handler(0, 0, 1, 1, 0x0d1, &bx_geforce_c::d3d_mh_stencil_op_dppass);
  set_d3d_method_handler(1, 1, 0, 0, 0x0df, &bx_geforce_c::d3d_mh_shade_mode);
  set_d3d_method_handler(0, 0, 1, 1, 0x0da, &bx_geforce_c::d3d_mh_shade_mode);
  set_d3d_method_handler(1, 1, 1, 1, 0x0e5, &bx_geforce_c::d3d_mh_clip_min);
  set_d3d_method_handler(1, 1, 1, 1, 0x0e6, &bx_geforce_c::d3d_mh_clip_max);
  set_d3d_method_handler(1, 1, 0, 0, 0x0e7, &bx_geforce_c::d3d_mh_cull_face);
  set_d3d_method_handler(0, 0, 1, 1, 0x60c, &bx_geforce_c::d3d_mh_cull_face);
  set_d3d_method_handler(1, 1, 0, 0, 0x0e8, &bx_geforce_c::d3d_mh_front_face);
  set_d3d_method_handler(0, 0, 1, 1, 0x60d, &bx_geforce_c::d3d_mh_front_face);
  set_d3d_method_handler(1, 1, 0, 0, 0x0e9, &bx_geforce_c::d3d_mh_normalize_enable);
  set_d3d_method_handler(0, 0, 1, 1, 0x0df, &bx_geforce_c::d3d_mh_normalize_enable);
  set_d3d_method_handler(1, 1, 0, 0, 0x0ea, 0x0ed, &bx_geforce_c::d3d_mh_material_factor);
  set_d3d_method_handler(0, 0, 1, 0, 0x0ed, &bx_geforce_c::d3d_mh_material_factor);
  set_d3d_method_handler(1, 1, 0, 0, 0x0ee, &bx_geforce_c::d3d_mh_separate_specular);
  set_d3d_method_handler(0, 0, 1, 1, 0x50a, &bx_geforce_c::d3d_mh_separate_specular);
  set_d3d_method_handler(1, 1, 0, 0, 0x0ef, &bx_geforce_c::d3d_mh_light_enable_mask);
  set_d3d_method_handler(0, 0, 1, 1, 0x508, &bx_geforce_c::d3d_mh_light_enable_mask);
  set_d3d_method_handler(1, 0, 0, 0, 0x0f0, 0x0f7, &bx_geforce_c::d3d_mh_texgen);
  set_d3d_method_handler(0, 1, 0, 0, 0x0f0, 0x0ff, &bx_geforce_c::d3d_mh_texgen);
  set_d3d_method_handler(0, 0, 1, 0, 0x100, 0x11f, &bx_geforce_c::d3d_mh_texgen);
  set_d3d_method_handler(1, 0, 0, 0, 0x0f8, 0x0f9, &bx_geforce_c::d3d_mh_texture_matrix_enable);
  set_d3d_method_handler(0, 1, 0, 0, 0x108, 0x10b, &bx_geforce_c::d3d_mh_texture_matrix_enable);
  set_d3d_method_handler(0, 0, 1, 0, 0x090, 0x097, &bx_geforce_c::d3d_mh_texture_matrix_enable);
  set_d3d_method_handler(1, 0, 0, 0, 0x0fa, &bx_geforce_c::d3d_mh_view_matrix_enable);
  set_d3d_method_handler(1, 0, 0, 0, 0x100, 0x11f, &bx_geforce_c::d3d_mh_model_view_matrix);
  set_d3d_method_handler(0, 1, 1, 0, 0x120, 0x13f, &bx_geforce_c::d3d_mh_model_view_matrix);
  set_d3d_method_handler(1, 0, 0, 0, 0x120, 0x12b, &bx_geforce_c::d3d_mh_inverse_model_view_matrix);
  set_d3d_method_handler(0, 1, 1, 0, 0x160, 0x16b, &bx_geforce_c::d3d_mh_inverse_model_view_matrix);
  set_d3d_method_handler(1, 0, 0, 0, 0x140, 0x14f, &bx_geforce_c::d3d_mh_composite_matrix);
  set_d3d_method_handler(0, 1, 1, 0, 0x1a0, 0x1af, &bx_geforce_c::d3d_mh_composite_matrix);
  set_d3d_method_handler(1, 0, 0, 0, 0x150, 0x16f, &bx_geforce_c::d3d_mh_texture_matrix);
  set_d3d_method_handler(0, 1, 0, 0, 0x1b0, 0x1ef, &bx_geforce_c::d3d_mh_texture_matrix);
  set_d3d_method_handler(0, 0, 1, 0, 0x1b0, 0x22f, &bx_geforce_c::d3d_mh_texture_matrix);
  set_d3d_method_handler(1, 0, 0, 0, 0x180, 0x19f, &bx_geforce_c::d3d_mh_texgen_plane);
  set_d3d_method_handler(0, 1, 0, 0, 0x210, 0x24f, &bx_geforce_c::d3d_mh_texgen_plane);
  set_d3d_method_handler(0, 0, 1, 0, 0x380, 0x3ff, &bx_geforce_c::d3d_mh_texgen_plane);
  set_d3d_method_handler(0, 0, 1, 1, 0x230, &bx_geforce_c::d3d_mh_scissor_x_width);
  set_d3d_method_handler(0, 0, 1, 1, 0x231, &bx_geforce_c::d3d_mh_scissor_y_height);
  set_d3d_method_handler(0, 0, 1, 1, 0x239, &bx_geforce_c::d3d_mh_shader_program);
  set_d3d_method_handler(0, 0, 1, 0, 0x240, 0x27f, &bx_geforce_c::d3d_mh_0497_240);
  set_d3d_method_handler(0, 0, 1, 1, 0x280, &bx_geforce_c::d3d_mh_viewport_x_width);
  set_d3d_method_handler(0, 0, 1, 1, 0x281, &bx_geforce_c::d3d_mh_viewport_y_height);
  set_d3d_method_handler(1, 0, 0, 0, 0x1a8, 0x1ad, &bx_geforce_c::d3d_mh_specular_params);
  set_d3d_method_handler(0, 1, 0, 0, 0x278, 0x27d, &bx_geforce_c::d3d_mh_specular_params);
  set_d3d_method_handler(0, 0, 1, 0, 0x500, 0x505, &bx_geforce_c::d3d_mh_specular_params);
  set_d3d_method_handler(1, 0, 0, 0, 0x1b1, 0x1b3, &bx_geforce_c::d3d_mh_scene_ambient_color);
  set_d3d_method_handler(0, 1, 1, 1, 0x284, 0x286, &bx_geforce_c::d3d_mh_scene_ambient_color);
  set_d3d_method_handler(1, 0, 0, 0, 0x1ba, 0x1bd, &bx_geforce_c::d3d_mh_viewport_offset);
  set_d3d_method_handler(0, 1, 1, 1, 0x288, 0x28b, &bx_geforce_c::d3d_mh_viewport_offset);
  set_d3d_method_handler(0, 1, 1, 1, 0x294, 0x297, &bx_geforce_c::d3d_mh_eye_position);
  set_d3d_method_handler(1, 0, 0, 0, 0x09c, 0x09d, &bx_geforce_c::d3d_mh_0096_09c);
  set_d3d_method_handler(0, 1, 0, 0, 0x298, 0x2a7, &bx_geforce_c::d3d_mh_0097_298);
  set_d3d_method_handler(1, 0, 0, 0, 0x09e, 0x09f, &bx_geforce_c::d3d_mh_combiner_alpha_ocw);
  set_d3d_method_handler(0, 1, 0, 0, 0x2a8, 0x2af, &bx_geforce_c::d3d_mh_combiner_alpha_ocw);
  set_d3d_method_handler(1, 0, 0, 0, 0x09a, 0x09b, &bx_geforce_c::d3d_mh_combiner_color_icw);
  set_d3d_method_handler(0, 1, 0, 0, 0x2b0, 0x2b7, &bx_geforce_c::d3d_mh_combiner_color_icw);
  set_d3d_method_handler(0, 1, 0, 0, 0x2b8, 0x2bb, &bx_geforce_c::d3d_mh_texture_key_color);
  set_d3d_method_handler(0, 0, 1, 1, 0x740, 0x74f, &bx_geforce_c::d3d_mh_texture_key_color);
  set_d3d_method_handler(0, 1, 0, 0, 0x2bc, 0x2bf, &bx_geforce_c::d3d_mh_viewport_scale);
  set_d3d_method_handler(0, 0, 1, 1, 0x28c, 0x28f, &bx_geforce_c::d3d_mh_viewport_scale);
  set_d3d_method_handler(0, 1, 0, 0, 0x2c0, 0x2c3, &bx_geforce_c::d3d_mh_transform_program);
  set_d3d_method_handler(0, 0, 1, 1, 0x2e0, 0x2e3, &bx_geforce_c::d3d_mh_transform_program);
  set_d3d_method_handler(0, 1, 0, 0, 0x2e0, 0x2ef, &bx_geforce_c::d3d_mh_transform_constant);
  set_d3d_method_handler(0, 0, 1, 1, 0x7c0, 0x7cf, &bx_geforce_c::d3d_mh_transform_constant);
  set_d3d_method_handler(1, 0, 0, 0, 0x200, 0x2ff, &bx_geforce_c::d3d_mh_light);
  set_d3d_method_handler(0, 1, 1, 1, 0x400, 0x4ff, &bx_geforce_c::d3d_mh_light);
  set_d3d_method_handler(1, 0, 0, 0, 0x300, 0x302, &bx_geforce_c::d3d_mh_0096_300);
  set_d3d_method_handler(0, 1, 0, 0, 0x540, 0x542, &bx_geforce_c::d3d_mh_0096_300);
  set_d3d_method_handler(0, 0, 1, 1, 0x540, 0x57f, &bx_geforce_c::d3d_mh_0497_540);
  set_d3d_method_handler(1, 0, 0, 0, 0x306, 0x309, &bx_geforce_c::d3d_mh_0096_306);
  set_d3d_method_handler(0, 1, 0, 0, 0x546, 0x549, &bx_geforce_c::d3d_mh_0096_306);
  set_d3d_method_handler(1, 0, 0, 0, 0x30c, 0x30e, &bx_geforce_c::d3d_mh_0096_30c);
  set_d3d_method_handler(0, 1, 0, 0, 0x54c, 0x54e, &bx_geforce_c::d3d_mh_0096_30c);
  set_d3d_method_handler(1, 0, 0, 0, 0x314, 0x317, &bx_geforce_c::d3d_mh_0096_314);
  set_d3d_method_handler(0, 1, 0, 0, 0x554, 0x557, &bx_geforce_c::d3d_mh_0096_314);
  set_d3d_method_handler(1, 0, 0, 0, 0x318, 0x31a, &bx_geforce_c::d3d_mh_0096_318);
  set_d3d_method_handler(0, 1, 0, 0, 0x558, 0x55a, &bx_geforce_c::d3d_mh_0096_318);
  set_d3d_method_handler(1, 0, 0, 0, 0x31b, &bx_geforce_c::d3d_mh_0096_31b);
  set_d3d_method_handler(0, 1, 0, 0, 0x55b, &bx_geforce_c::d3d_mh_0096_31b);
  set_d3d_method_handler(1, 0, 0, 0, 0x324, 0x337, &bx_geforce_c::d3d_mh_texcoord);
  set_d3d_method_handler(0, 1, 0, 0, 0x564, 0x58b, &bx_geforce_c::d3d_mh_texcoord);
  set_d3d_method_handler(0, 1, 0, 0, 0x5c8, 0x5d7, &bx_geforce_c::d3d_mh_0097_5c8);
  set_d3d_method_handler(0, 0, 1, 1, 0x5a0, 0x5af, &bx_geforce_c::d3d_mh_0097_5c8);
  set_d3d_method_handler(0, 0, 0, 1, 0x5cf, &bx_geforce_c::d3d_mh_vertex_data_base_index);
  set_d3d_method_handler(1, 0, 0, 0, 0x340, 0x34f, &bx_geforce_c::d3d_mh_vertex_data_array_format);
  set_d3d_method_handler(0, 1, 0, 0, 0x5d8, 0x5e7, &bx_geforce_c::d3d_mh_vertex_data_array_format);
  set_d3d_method_handler(0, 0, 1, 1, 0x5d0, 0x5df, &bx_geforce_c::d3d_mh_vertex_data_array_format);
  set_d3d_method_handler(0, 1, 0, 0, 0x5f4, &bx_geforce_c::d3d_mh_get_report);
  set_d3d_method_handler(0, 0, 1, 1, 0x600, &bx_geforce_c::d3d_mh_get_report);
  set_d3d_method_handler(1, 0, 0, 0, 0x37f, &bx_geforce_c::d3d_mh_begin_end);
  set_d3d_method_handler(1, 0, 0, 0, 0x4ff, &bx_geforce_c::d3d_mh_begin_end);
  set_d3d_method_handler(1, 1, 0, 0, 0x5ff, &bx_geforce_c::d3d_mh_begin_end);
  set_d3d_method_handler(0, 0, 1, 1, 0x602, &bx_geforce_c::d3d_mh_begin_end);
  set_d3d_method_handler(1, 0, 0, 0, 0x380, &bx_geforce_c::d3d_mh_array_element16);
  set_d3d_method_handler(0, 1, 0, 0, 0x600, &bx_geforce_c::d3d_mh_array_element16);
  set_d3d_method_handler(0, 0, 1, 1, 0x603, &bx_geforce_c::d3d_mh_array_element16);
  set_d3d_method_handler(1, 0, 0, 0, 0x440, &bx_geforce_c::d3d_mh_array_element32);
  set_d3d_method_handler(0, 1, 0, 0, 0x602, &bx_geforce_c::d3d_mh_array_element32);
  set_d3d_method_handler(0, 0, 1, 1, 0x604, &bx_geforce_c::d3d_mh_array_element32);
  set_d3d_method_handler(1, 0, 0, 0, 0x500, &bx_geforce_c::d3d_mh_draw_arrays);
  set_d3d_method_handler(0, 1, 0, 0, 0x604, &bx_geforce_c::d3d_mh_draw_arrays);
  set_d3d_method_handler(0, 0, 1, 1, 0x605, &bx_geforce_c::d3d_mh_draw_arrays);
  set_d3d_method_handler(1, 0, 0, 0, 0x600, 0x7ff, &bx_geforce_c::d3d_mh_inline_array);
  set_d3d_method_handler(0, 1, 1, 1, 0x606, &bx_geforce_c::d3d_mh_inline_array);
  set_d3d_method_handler(0, 0, 1, 1, 0x607, &bx_geforce_c::d3d_mh_index_array_offset);
  set_d3d_method_handler(0, 0, 1, 1, 0x608, &bx_geforce_c::d3d_mh_index_array_dma);
  set_d3d_method_handler(0, 0, 1, 1, 0x609, &bx_geforce_c::d3d_mh_0497_609);
  set_d3d_method_handler(0, 1, 0, 0, 0x60a, &bx_geforce_c::d3d_mh_0097_60a);
  set_d3d_method_handler(0, 0, 1, 0, 0x0e7, &bx_geforce_c::d3d_mh_0097_60a);
  set_d3d_method_handler(0, 0, 1, 1, 0x610, 0x61f, &bx_geforce_c::d3d_mh_0497_610);
  set_d3d_method_handler(0, 1, 1, 1, 0x620, 0x63f, &bx_geforce_c::d3d_mh_0097_620);
  set_d3d_method_handler(0, 1, 1, 1, 0x640, 0x64f, &bx_geforce_c::d3d_mh_0097_640);
  set_d3d_method_handler(0, 1, 1, 1, 0x650, 0x65f, &bx_geforce_c::d3d_mh_0097_650);
  set_d3d_method_handler(0, 1, 0, 0, 0x680, 0x6bf, &bx_geforce_c::d3d_mh_0097_680);
  set_d3d_method_handler(0, 0, 1, 1, 0x700, 0x73f, &bx_geforce_c::d3d_mh_0097_680);
  set_d3d_method_handler(1, 0, 0, 0, 0x086, 0x095, &bx_geforce_c::d3d_mh_texture);
  set_d3d_method_handler(0, 1, 0, 0, 0x6c0, 0x6ff, &bx_geforce_c::d3d_mh_texture);
  set_d3d_method_handler(0, 0, 1, 1, 0x680, 0x6ff, &bx_geforce_c::d3d_mh_texture);
  set_d3d_method_handler(0, 1, 1, 1, 0x758, &bx_geforce_c::d3d_mh_shader_control);
  set_d3d_method_handler(0, 1, 1, 1, 0x75b, &bx_geforce_c::d3d_mh_semaphore_offset);
  set_d3d_method_handler(0, 1, 1, 1, 0x75c, &bx_geforce_c::d3d_mh_75c);
  set_d3d_method_handler(0, 1, 1, 1, 0x75d, &bx_geforce_c::d3d_mh_75d);
  set_d3d_method_handler(0, 1, 1, 1, 0x763, &bx_geforce_c::d3d_mh_zstencil_clear_value);
  set_d3d_method_handler(0, 1, 1, 1, 0x764, &bx_geforce_c::d3d_mh_color_clear_value);
  set_d3d_method_handler(0, 1, 1, 1, 0x765, &bx_geforce_c::d3d_mh_clear_surface);
  set_d3d_method_handler(1, 0, 0, 0, 0x0a0, 0x0a1, &bx_geforce_c::d3d_mh_combiner_color_ocw);
  set_d3d_method_handler(0, 1, 0, 0, 0x790, 0x797, &bx_geforce_c::d3d_mh_combiner_color_ocw);
  set_d3d_method_handler(0, 1, 0, 0, 0x798, &bx_geforce_c::d3d_mh_combiner_control);
  set_d3d_method_handler(0, 0, 1, 0, 0x23f, &bx_geforce_c::d3d_mh_combiner_control);
  set_d3d_method_handler(0, 1, 0, 0, 0x79c, &bx_geforce_c::d3d_mh_tex_shader_op);
  set_d3d_method_handler(0, 1, 0, 0, 0x79d, &bx_geforce_c::d3d_mh_tex_shader_dotmapping);
  set_d3d_method_handler(0, 1, 0, 0, 0x79e, &bx_geforce_c::d3d_mh_tex_shader_previous);
  set_d3d_method_handler(0, 1, 1, 1, 0x7a5, &bx_geforce_c::d3d_mh_transform_execution_mode);
  set_d3d_method_handler(0, 1, 1, 1, 0x7a7, &bx_geforce_c::d3d_mh_transform_program_load);
  set_d3d_method_handler(0, 1, 1, 1, 0x7a8, &bx_geforce_c::d3d_mh_transform_program_start);
  set_d3d_method_handler(0, 1, 0, 0, 0x7a9, &bx_geforce_c::d3d_mh_transform_constant_load);
  set_d3d_method_handler(0, 0, 1, 1, 0x7bf, &bx_geforce_c::d3d_mh_transform_constant_load);
  set_d3d_method_handler(0, 0, 0, 1, 0x7f1, &bx_geforce_c::d3d_mh_4097_7f1);
  set_d3d_method_handler(0, 0, 0, 1, 0x7f2, &bx_geforce_c::d3d_mh_4097_7f2);
  set_d3d_method_handler(0, 0, 0, 1, 0x7f3, &bx_geforce_c::d3d_mh_4097_7f3);
  set_d3d_method_handler(0, 0, 0, 1, 0x7fd, &bx_geforce_c::d3d_mh_4097_7fd);
}

void bx_geforce_c::handle_method(gf_channel* ch, Bit32u cls, Bit32u method, Bit32u param, Bit32u subc)
{
#if BX_USE_GEFORCE_SMF
  BX_GEFORCE_THIS class_method_handlers[cls][method](ch, cls, method, param, subc);
#else
  (this->*class_method_handlers[cls][method])(ch, cls, method, param, subc);
#endif
}

void bx_geforce_c::object_save(gf_channel* ch, Bit32u subc)
{
  Bit32u object = ch->schs[subc].object;
  Bit8u engine = ch->schs[subc].engine;
  if (engine == 0x01) {
    if (object == 0) {
      BX_ERROR(("object_save: empty object"));
      return;
    }
    Bit32u word1 = ramin_read32(object + 0x4);
    if (BX_GEFORCE_THIS card_type < 0x40)
      word1 = (word1 & 0x0000FFFF) | (ch->schs[subc].notifier >> 4 << 16);
    else
      word1 = (word1 & 0xFFF00000) | (ch->schs[subc].notifier >> 4);
    Bit32u word0 = ramin_read32(object);
    Bit8u cls8 = word0;
    if (cls8 == 0x44 || cls8 == 0x18) {
      if (BX_GEFORCE_THIS card_type < 0x40)
        word1 = (word1 & 0xFFFFFFFC) | ch->patt_format;
      else
        word1 = (word1 & 0xFCFFFFFF) | (ch->patt_format << 24);
    } else if (cls8 == 0x4a || cls8 == 0x4b) {
      if (BX_GEFORCE_THIS card_type < 0x40) {
        word0 = (word0 & 0xFFFC7FFF) | (ch->gdi_operation << 15);
        word1 = (word1 & 0xFFFFFFFC) | ch->gdi_mono_fmt;
      } else {
        word0 = (word0 & 0xFFC7FFFF) | (ch->gdi_operation << 19);
        word1 = (word1 & 0xFCFFFFFF) | (ch->gdi_mono_fmt << 24);
      }
      ramin_write32(object, word0);
    } else if (cls8 == 0x62) {
      if (BX_GEFORCE_THIS card_type < 0x40) {
        ramin_write32(object + 0x8,
          (ch->s2d_img_src >> 4) |
          (ch->s2d_img_dst >> 4 << 16));
      } else {
        ramin_write32(object + 0x8, ch->s2d_img_src >> 4);
        ramin_write32(object + 0xC, ch->s2d_img_dst >> 4);
      }
    } else if (cls8 == 0x64) {
      ramin_write32(object + 0x8, ch->iifc_palette >> 4);
      if (BX_GEFORCE_THIS card_type < 0x40)
        word0 = (word0 & 0xFFFC7FFF) | (ch->iifc_operation << 15);
      else
        word0 = (word0 & 0xFFC7FFFF) | (ch->iifc_operation << 19);
      ramin_write32(object, word0);
      if (BX_GEFORCE_THIS card_type < 0x40) {
        word1 = (word1 & 0xFFFF00FF) | ((ch->iifc_color_fmt + 9) << 8);
      } else {
        // should be stored somewhere else
        ramin_write32(object + 0x10, ch->iifc_color_fmt);
      }
    } else if (cls8 == 0x89) {
      ramin_write32(object + 0x8, ch->sifm_src >> 4);
      Bit32u cls12 = word0 & 0x00000FFF;
      bool swizzled = cls12 == 0x389 ? ch->sifm_swizzled_0389 : ch->sifm_swizzled;
      if (BX_GEFORCE_THIS card_type < 0x40)
        word0 = (word0 & 0xFFFFBFFF) | (swizzled << 14);
      else
        word0 = (word0 & 0xFFFBFFFF) | (swizzled << 18);
      ramin_write32(object, word0);
    }
    ramin_write32(object + 0x4, word1);
  }
}

void bx_geforce_c::object_load(gf_channel* ch, Bit32u subc)
{
  Bit32u object = ch->schs[subc].object;
  if (object == 0) {
    BX_ERROR(("object_load: empty object"));
    return;
  }
  Bit32u word1 = ramin_read32(object + 0x4);
  if (BX_GEFORCE_THIS card_type < 0x40)
    ch->schs[subc].notifier = word1 >> 16 << 4;
  else
    ch->schs[subc].notifier = (word1 & 0xFFFFF) << 4;
  Bit32u word0 = ramin_read32(object);
  Bit8u cls8 = word0;
  if (cls8 == 0x48) {
    // Hack for XFree86 4.1.0 - 4.3.0
    if (!ch->s2d_locked) {
      Bit32u srcdst = ramin_read32(object + 0x8);
      ch->s2d_img_src = (srcdst & 0xFFFF) << 4;
      ch->s2d_img_dst = srcdst >> 16 << 4;
      ch->s2d_color_fmt = BX_GEFORCE_THIS graph_bpixel & 0xf;
      update_color_bytes_s2d(ch);
      ch->s2d_pitch_src = BX_GEFORCE_THIS graph_pitch0 & 0xffff;
      ch->s2d_pitch_dst = ch->s2d_pitch_src;
      ch->s2d_ofs_src = BX_GEFORCE_THIS graph_offset0;
      ch->s2d_ofs_dst = BX_GEFORCE_THIS graph_offset0;
    }
  } else if (cls8 == 0x44 || cls8 == 0x18) {
    if (BX_GEFORCE_THIS card_type < 0x40)
      ch->patt_format = word1 & 3;
    else
      ch->patt_format = (word1 >> 24) & 3;
  } else if (cls8 == 0x4a || cls8 == 0x4b) {
    if (BX_GEFORCE_THIS card_type < 0x40) {
      ch->gdi_operation = (word0 >> 15) & 7;
      ch->gdi_mono_fmt = word1 & 3;
    } else {
      ch->gdi_operation = (word0 >> 19) & 7;
      ch->gdi_mono_fmt = (word1 >> 24) & 3;
    }
  } else if (cls8 == 0x62) {
    if (BX_GEFORCE_THIS card_type < 0x40) {
      Bit32u srcdst = ramin_read32(object + 0x8);
      ch->s2d_img_src = (srcdst & 0xFFFF) << 4;
      ch->s2d_img_dst = srcdst >> 16 << 4;
    } else {
      ch->s2d_img_src = ramin_read32(object + 0x8) << 4;
      ch->s2d_img_dst = ramin_read32(object + 0xC) << 4;
    }
  } else if (cls8 == 0x64) {
    ch->iifc_palette = ramin_read32(object + 0x8) << 4;
    Bit32u shift = BX_GEFORCE_THIS card_type < 0x40 ? 15 : 19;
    ch->iifc_operation = (word0 >> shift) & 7;
    if (BX_GEFORCE_THIS card_type < 0x40) {
      ch->iifc_color_fmt = (word1 >> 8 & 0xFF) - 9;
    } else {
      // should be stored somewhere else
      ch->iifc_color_fmt = ramin_read32(object + 0x10);
      if (ch->iifc_color_fmt == 0)
        ch->iifc_color_fmt = 1;
    }
    update_color_bytes_iifc(ch);
  } else if (cls8 == 0x89) {
    ch->sifm_src = ramin_read32(object + 0x8) << 4;
    Bit32u shift = BX_GEFORCE_THIS card_type < 0x40 ? 14 : 18;
    bool swizzled = (word0 >> shift) & 1;
    Bit32u cls12 = word0 & 0x00000FFF;
    if (cls12 == 0x389)
      ch->sifm_swizzled_0389 = swizzled;
    else
      ch->sifm_swizzled = swizzled;
  } else if (cls8 == 0x96 || cls8 == 0x97) {
    handle_method(ch, word0 & BX_GEFORCE_THIS class_mask, 0, 0, subc);
  }
}

int bx_geforce_c::execute_command(Bit32u chid, Bit32u subc, Bit32u method, Bit32u param)
{
  int result = 0;
  bool software_method = false;
  BX_DEBUG(("execute_command: chid 0x%02x, subc 0x%02x, method 0x%03x, param 0x%08x",
    chid, subc, method, param));
  gf_channel* ch = &BX_GEFORCE_THIS chs[chid];
  if (method < 0x040) {
    if (method == 0x000) {
      Bit32u object = 0;
      Bit8u engine = 0;
      ramht_lookup(param, chid, &object, &engine);
      for (Bit32u subc_it = 0; subc_it < GEFORCE_SUBCHANNEL_COUNT; subc_it++)
        if (ch->schs[subc_it].object == object && ch->schs[subc_it].engine == engine && subc_it != subc)
          object_save(ch, subc_it);
      object_save(ch, subc);
      ch->schs[subc].object = object;
      ch->schs[subc].engine = engine;
      if (ch->schs[subc].engine == 0x01) {
        object_load(ch, subc);
      } else if (ch->schs[subc].engine == 0x00) {
        software_method = true;
      } else {
        BX_DEBUG(("execute_command: unknown engine %d", ch->schs[subc].engine));
      }
    } else if (method == 0x014) {
      BX_GEFORCE_THIS fifo_cache1_ref_cnt = param;
    } else if (method == 0x018) {
      Bit32u semaphore_obj;
      ramht_lookup(param, chid, &semaphore_obj, nullptr);
      BX_GEFORCE_THIS fifo_cache1_semaphore = semaphore_obj >> 4;
    } else if (method == 0x019) {
      BX_GEFORCE_THIS fifo_cache1_semaphore &= 0x000FFFFF;
      BX_GEFORCE_THIS fifo_cache1_semaphore |= param << 20;
    } else if (method == 0x01a || method == 0x01b) {
      Bit32u semaphore_obj = (BX_GEFORCE_THIS fifo_cache1_semaphore & 0x000FFFFF) << 4;
      Bit32u semaphore_offset = BX_GEFORCE_THIS fifo_cache1_semaphore >> 20;
      if (method == 0x01a) {
        if (dma_read32(semaphore_obj, semaphore_offset) != param) {
          BX_GEFORCE_THIS fifo_wait_acquire = true;
          BX_GEFORCE_THIS fifo_wait = true;
          result = 2;
        }
      } else {
        dma_write32(semaphore_obj, semaphore_offset, param);
      }
    }
  } else { // method >= 0x040
    if (ch->schs[subc].engine == 0x01) {
      if (method >= 0x060 && method < 0x080)
        ramht_lookup(param, chid, &param, nullptr);
      Bit32u cls = ramin_read32(
        ch->schs[subc].object) & BX_GEFORCE_THIS class_mask;
      BX_DEBUG(("execute_command: obj 0x%08x, class 0x%04x, method 0x%03x, param 0x%08x",
        ch->schs[subc].object, cls, method, param));
      handle_method(ch, cls, method, param, subc);
      if (BX_GEFORCE_THIS fifo_wait_flip)
        result = 1;
      if (ch->notify_pending) {
        ch->notify_pending = false;
        if ((ramin_read32(ch->schs[subc].notifier) & 0xFF) == 0x30) {
          BX_DEBUG(("execute_command: DMA notify skipped"));
        } else {
          BX_DEBUG(("execute_command: DMA notify 0x%08x",
            ch->schs[subc].notifier));
          dma_write64(ch->schs[subc].notifier, 0x0, get_current_time());
          dma_write32(ch->schs[subc].notifier, 0x8, 0);
          dma_write32(ch->schs[subc].notifier, 0xC, 0);
        }
        if (ch->notify_type) {
          BX_GEFORCE_THIS graph_intr |= 0x00000001; // NOTIFY
          update_irq_level();
          BX_GEFORCE_THIS graph_nsource |= 0x00000001; // NOTIFICATION
          BX_GEFORCE_THIS graph_notify = 0x00110000;
          Bit32u notifier = ch->schs[subc].notifier >> 4;
          if (BX_GEFORCE_THIS card_type < 0x40)
            BX_GEFORCE_THIS graph_ctx_switch2 = notifier << 16;
          else
            BX_GEFORCE_THIS graph_ctx_switch1 = notifier;
          BX_GEFORCE_THIS graph_ctx_switch4 = ch->schs[subc].object >> 4;
          BX_GEFORCE_THIS graph_trapped_addr = (method << 2) | (subc << 16) | (chid << 20);
          BX_GEFORCE_THIS graph_trapped_data = param;
          BX_GEFORCE_THIS fifo_wait_notify = true;
          BX_GEFORCE_THIS fifo_wait = true;
          BX_DEBUG(("execute_command: notify interrupt triggered"));
        }
      }
      if (method == 0x041) {
        ch->notify_pending = true;
        ch->notify_type = param;
      } else if (method == 0x060)
        ch->schs[subc].notifier = param;
    } else if (ch->schs[subc].engine == 0x00) {
      software_method = true;
    } else {
      BX_DEBUG(("execute_command: unknown engine %d", ch->schs[subc].engine));
    }
  }
  if (software_method) {
    BX_GEFORCE_THIS fifo_wait_soft = true;
    BX_GEFORCE_THIS fifo_wait = true;
    BX_GEFORCE_THIS fifo_intr |= 0x00000001;
    update_irq_level();
    BX_GEFORCE_THIS fifo_cache1_pull0 |= 0x00000100;
    BX_GEFORCE_THIS fifo_cache1_method[BX_GEFORCE_THIS fifo_cache1_put / 4] = (method << 2) | (subc << 13);
    BX_GEFORCE_THIS fifo_cache1_data[BX_GEFORCE_THIS fifo_cache1_put / 4] = param;
    BX_GEFORCE_THIS fifo_cache1_put += 4;
    if (BX_GEFORCE_THIS fifo_cache1_put == GEFORCE_CACHE1_SIZE * 4)
      BX_GEFORCE_THIS fifo_cache1_put = 0;
    BX_DEBUG(("execute_command: software method"));
    result = 1;
  }
  return result;
}

void bx_geforce_c::update_fifo_wait()
{
  BX_GEFORCE_THIS fifo_wait =
    BX_GEFORCE_THIS fifo_wait_soft ||
    BX_GEFORCE_THIS fifo_wait_notify ||
    BX_GEFORCE_THIS fifo_wait_flip ||
    BX_GEFORCE_THIS fifo_wait_acquire;
}

void bx_geforce_c::fifo_process()
{
  Bit32u offset = (BX_GEFORCE_THIS fifo_cache1_push1 & 0x1f) + 1;
  for (Bit32u i = 0; i < GEFORCE_CHANNEL_COUNT; i++)
    fifo_process((i + offset) & 0x1f);
}

void bx_geforce_c::fifo_process(Bit32u chid)
{
  if (BX_GEFORCE_THIS fifo_wait)
    return;
  if ((BX_GEFORCE_THIS fifo_mode & (1 << chid)) == 0)
    return;
  if ((BX_GEFORCE_THIS fifo_cache1_push0 & 1) == 0)
    return;
  if ((BX_GEFORCE_THIS fifo_cache1_pull0 & 1) == 0)
    return;
  Bit32u oldchid = BX_GEFORCE_THIS fifo_cache1_push1 & 0x1F;
  if (oldchid == chid) {
    if (BX_GEFORCE_THIS fifo_cache1_dma_put == BX_GEFORCE_THIS fifo_cache1_dma_get)
      return;
  } else {
    if (ramfc_read32(chid, 0x0) == ramfc_read32(chid, 0x4))
      return;
  }
  if (oldchid != chid) {
    ramfc_write32(oldchid, 0x0, BX_GEFORCE_THIS fifo_cache1_dma_put);
    ramfc_write32(oldchid, 0x4, BX_GEFORCE_THIS fifo_cache1_dma_get);
    ramfc_write32(oldchid, 0x8, BX_GEFORCE_THIS fifo_cache1_ref_cnt);
    ramfc_write32(oldchid, 0xC, BX_GEFORCE_THIS fifo_cache1_dma_instance);
    Bit32u sro;
    if (BX_GEFORCE_THIS card_type >= 0x20) {
      sro = BX_GEFORCE_THIS card_type < 0x40 ? 0x2C : 0x30;
      ramfc_write32(oldchid, sro, BX_GEFORCE_THIS fifo_cache1_semaphore);
    }
    if (BX_GEFORCE_THIS card_type >= 0x40)
      ramfc_write32(oldchid, 0x38, BX_GEFORCE_THIS fifo_grctx_instance);
    BX_GEFORCE_THIS fifo_cache1_dma_put = ramfc_read32(chid, 0x0);
    BX_GEFORCE_THIS fifo_cache1_dma_get = ramfc_read32(chid, 0x4);
    BX_GEFORCE_THIS fifo_cache1_ref_cnt = ramfc_read32(chid, 0x8);
    BX_GEFORCE_THIS fifo_cache1_dma_instance = ramfc_read32(chid, 0xC);
    if (BX_GEFORCE_THIS card_type >= 0x20)
      BX_GEFORCE_THIS fifo_cache1_semaphore = ramfc_read32(chid, sro);
    if (BX_GEFORCE_THIS card_type >= 0x40) {
      BX_GEFORCE_THIS fifo_grctx_instance = ramfc_read32(chid, 0x38);
      BX_GEFORCE_THIS graph_ctxctl_cur = BX_GEFORCE_THIS fifo_grctx_instance | 0x01000000;
    }
    BX_GEFORCE_THIS fifo_cache1_push1 = (BX_GEFORCE_THIS fifo_cache1_push1 & ~0x1F) | chid;
  }
  BX_GEFORCE_THIS fifo_cache1_dma_push |= 0x100;
  if (BX_GEFORCE_THIS fifo_cache1_dma_instance == 0) {
    BX_PANIC(("fifo: DMA instance = 0"));
    return;
  }
  gf_channel* ch = &BX_GEFORCE_THIS chs[chid];
  while (BX_GEFORCE_THIS fifo_cache1_dma_get != BX_GEFORCE_THIS fifo_cache1_dma_put) {
    BX_DEBUG(("fifo: processing at 0x%08x", BX_GEFORCE_THIS fifo_cache1_dma_get));
    Bit32u word = dma_read32(
      BX_GEFORCE_THIS fifo_cache1_dma_instance << 4,
      BX_GEFORCE_THIS fifo_cache1_dma_get);
    BX_GEFORCE_THIS fifo_cache1_dma_get += 4;
    if (ch->dma_state.mcnt) {
      int cmd_result = execute_command(chid,
        ch->dma_state.subc, ch->dma_state.mthd, word);
      if (cmd_result <= 1) {
        if (!ch->dma_state.ni)
          ch->dma_state.mthd = (ch->dma_state.mthd + 1) & 0x7ff;
        ch->dma_state.mcnt--;
      } else {
        BX_GEFORCE_THIS fifo_cache1_dma_get -= 4;
      }
      if (cmd_result != 0)
        break;
    } else {
      if ((word & 0xe0000003) == 0x20000000) {
        // old jump
        BX_GEFORCE_THIS fifo_cache1_dma_get = word & 0x1fffffff;
        BX_DEBUG(("fifo: jump to 0x%08x", BX_GEFORCE_THIS fifo_cache1_dma_get));
      } else if ((word & 3) == 1) {
        // jump
        BX_GEFORCE_THIS fifo_cache1_dma_get = word & 0xfffffffc;
        BX_DEBUG(("fifo: jump to 0x%08x", BX_GEFORCE_THIS fifo_cache1_dma_get));
      } else if ((word & 3) == 2) {
        // call
        if (ch->subr_active)
          BX_PANIC(("fifo: call with subroutine active"));
        ch->subr_return = BX_GEFORCE_THIS fifo_cache1_dma_get;
        ch->subr_active = true;
        BX_GEFORCE_THIS fifo_cache1_dma_get = word & 0xfffffffc;
        BX_DEBUG(("fifo: call 0x%08x", BX_GEFORCE_THIS fifo_cache1_dma_get));
      } else if (word == 0x00020000) {
        // return
        if (!ch->subr_active)
          BX_PANIC(("fifo: return with subroutine inactive"));
        BX_DEBUG(("fifo: return to 0x%08x", ch->subr_return));
        BX_GEFORCE_THIS fifo_cache1_dma_get = ch->subr_return;
        ch->subr_active = false;
      } else if ((word & 0xa0030003) == 0) {
        ch->dma_state.mthd = (word >> 2) & 0x7ff;
        ch->dma_state.subc = (word >> 13) & 7;
        ch->dma_state.mcnt = (word >> 18) & 0x7ff;
        ch->dma_state.ni = word & 0x40000000;
      } else {
        BX_PANIC(("fifo: unexpected word 0x%08x", word));
      }
    }
  }
}

Bit64u bx_geforce_c::get_current_time()
{
  return (BX_GEFORCE_THIS timer_inittime1 +
    bx_pc_system.time_nsec() - BX_GEFORCE_THIS timer_inittime2) & ~BX_CONST64(0x1F);
}

void bx_geforce_c::set_irq_level(bool level)
{
  DEV_pci_set_irq(BX_GEFORCE_THIS devfunc, BX_GEFORCE_THIS pci_conf[0x3d], level);
}

Bit32u bx_geforce_c::get_mc_intr()
{
  Bit32u value = 0x00000000;
  if (BX_GEFORCE_THIS bus_intr & BX_GEFORCE_THIS bus_intr_en)
    value |= 0x10000000;
  if (BX_GEFORCE_THIS fifo_intr & BX_GEFORCE_THIS fifo_intr_en)
    value |= 0x00000100;
  if (BX_GEFORCE_THIS graph_intr & BX_GEFORCE_THIS graph_intr_en)
    value |= 0x00001000;
  if (BX_GEFORCE_THIS crtc_intr & BX_GEFORCE_THIS crtc_intr_en)
    value |= 0x01000000;
  return value;
}

void bx_geforce_c::update_irq_level()
{
  set_irq_level((get_mc_intr() && BX_GEFORCE_THIS mc_intr_en & 1) ||
    (BX_GEFORCE_THIS mc_soft_intr && BX_GEFORCE_THIS mc_intr_en & 2));
}


Bit32u bx_geforce_c::register_read32(Bit32u address)
{
  Bit32u value;

  if (address == 0x0) {
    if (BX_GEFORCE_THIS card_type == 0x20)
      value = 0x020200A5;
    else
      value = BX_GEFORCE_THIS card_type << 20;
  } else if (address == 0x100) {
    value = get_mc_intr();
    if (BX_GEFORCE_THIS mc_soft_intr)
      value |= 0x80000000;
  } else if (address == 0x140)
    value = BX_GEFORCE_THIS mc_intr_en;
  else if (address == 0x200)
    value = BX_GEFORCE_THIS mc_enable;
  else if (address == 0x1100)
    value = BX_GEFORCE_THIS bus_intr;
  else if (address == 0x1140)
    value = BX_GEFORCE_THIS bus_intr_en;
  else if (address >= 0x1800 && address < 0x1900) {
    Bit32u offset = (address - 0x1800) & 0xfc;
    value = 
      (BX_GEFORCE_THIS pci_conf[offset + 0] << 0) |
      (BX_GEFORCE_THIS pci_conf[offset + 1] << 8) |
      (BX_GEFORCE_THIS pci_conf[offset + 2] << 16) |
      (BX_GEFORCE_THIS pci_conf[offset + 3] << 24);
  } else if (address == 0x2100) {
    value = BX_GEFORCE_THIS fifo_intr;
  } else if (address == 0x2140) {
    value = BX_GEFORCE_THIS fifo_intr_en;
  } else if (address == 0x2210) {
    value = BX_GEFORCE_THIS fifo_ramht;
  } else if (address == 0x2214 && BX_GEFORCE_THIS card_type < 0x40) {
    value = BX_GEFORCE_THIS fifo_ramfc;
  } else if (address == 0x2218) {
    value = BX_GEFORCE_THIS fifo_ramro;
  } else if (address == 0x2220 && BX_GEFORCE_THIS card_type >= 0x40) {
    value = BX_GEFORCE_THIS fifo_ramfc;
  } else if (address == 0x2400) { // PFIFO_RUNOUT_STATUS
    value = 0x00000010;
    if (BX_GEFORCE_THIS fifo_cache1_get != BX_GEFORCE_THIS fifo_cache1_put)
      value = 0x00000000;
  } else if (address == 0x2504) {
    value = BX_GEFORCE_THIS fifo_mode;
  } else if (address == 0x3200) {
    value = BX_GEFORCE_THIS fifo_cache1_push0;
  } else if (address == 0x3204) {
    value = BX_GEFORCE_THIS fifo_cache1_push1;
  } else if (address == 0x3210) {
    value = BX_GEFORCE_THIS fifo_cache1_put;
  } else if (address == 0x3214) { // PFIFO_CACHE1_STATUS
    value = 0x00000010;
    if (BX_GEFORCE_THIS fifo_cache1_get != BX_GEFORCE_THIS fifo_cache1_put)
      value = 0x00000000;
  } else if (address == 0x3220) {
    value = BX_GEFORCE_THIS fifo_cache1_dma_push;
  } else if (address == 0x322c) {
    value = BX_GEFORCE_THIS fifo_cache1_dma_instance;
  } else if (address == 0x3230) { // PFIFO_CACHE1_DMA_CTL
    value = 0x80000000;
  } else if (address == 0x3240) {
    value = BX_GEFORCE_THIS fifo_cache1_dma_put;
  } else if (address == 0x3244) {
    value = BX_GEFORCE_THIS fifo_cache1_dma_get;
  } else if (address == 0x3248) {
    value = BX_GEFORCE_THIS fifo_cache1_ref_cnt;
  } else if (address == 0x3250) {
    if (BX_GEFORCE_THIS fifo_cache1_get != BX_GEFORCE_THIS fifo_cache1_put)
      BX_GEFORCE_THIS fifo_cache1_pull0 |= 0x00000100;
    value = BX_GEFORCE_THIS fifo_cache1_pull0;
  } else if (address == 0x3270) {
    value = BX_GEFORCE_THIS fifo_cache1_get;
  } else if (address == 0x32e0) {
    value = BX_GEFORCE_THIS fifo_grctx_instance;
  } else if (address == 0x3304) {
    value = 0x00000001;
  } else if ((address >= 0x3800 && address < 0x4000 && BX_GEFORCE_THIS card_type < 0x40) ||
             (address >= 0x90000 && address < 0x92000 && BX_GEFORCE_THIS card_type >= 0x40)) {
    Bit32u offset;
    if (BX_GEFORCE_THIS card_type < 0x40)
      offset = address - 0x3800;
    else
      offset = address - 0x90000;
    Bit32u index = offset / 8;
    if (index >= GEFORCE_CACHE1_SIZE)
      value = 0;
    else if (offset % 8 == 0)
      value = BX_GEFORCE_THIS fifo_cache1_method[index];
    else
      value = BX_GEFORCE_THIS fifo_cache1_data[index];
  } else if (address == 0x9100) {
    value = BX_GEFORCE_THIS timer_intr;
  } else if (address == 0x9140) {
    value = BX_GEFORCE_THIS timer_intr_en;
  } else if (address == 0x9200)
    value = BX_GEFORCE_THIS timer_num;
  else if (address == 0x9210)
    value = BX_GEFORCE_THIS timer_den;
  else if (address == 0x9400)
    value = (Bit32u)get_current_time();
  else if (address == 0x9410)
    value = get_current_time() >> 32;
  else if (address == 0x9420)
    value = BX_GEFORCE_THIS timer_alarm;
  else if ((address >= 0xc0300 && address < 0xc0400) ||
           (address >= 0xc2300 && address < 0xc2400))
    value = register_read8(address);
  else if (address == 0x10020c)
    value = BX_GEFORCE_THIS s.memsize;
  else if (address == 0x100320) { // PFB_ZCOMP_SIZE
    if (BX_GEFORCE_THIS card_type == 0x20)
      value = 0x00007fff;
    else if (BX_GEFORCE_THIS card_type == 0x35)
      value = 0x0005c7ff;
    else
      value = 0x0002e3ff;
  } else if (address == 0x101000)
    value = BX_GEFORCE_THIS straps0_primary;
  else if (address >= 0x300000 && address < 0x310000) {
    Bit32u offset = address - 0x300000;
    if (BX_GEFORCE_THIS pci_conf[0x50] == 0x00) {
      value = 
        (BX_GEFORCE_THIS pci_rom[offset + 0] << 0) |
        (BX_GEFORCE_THIS pci_rom[offset + 1] << 8) |
        (BX_GEFORCE_THIS pci_rom[offset + 2] << 16) |
        (BX_GEFORCE_THIS pci_rom[offset + 3] << 24);
    } else {
      value = 0x00000000;
    }
  } else if (address == 0x400100) {
    value = BX_GEFORCE_THIS graph_intr;
  } else if (address == 0x400104) {
    value = BX_GEFORCE_THIS graph_nstatus;
  } else if (address == 0x400108) {
    value = BX_GEFORCE_THIS graph_nsource;
  } else if ((address == 0x40013C && BX_GEFORCE_THIS card_type >= 0x40) ||
             (address == 0x400140 && BX_GEFORCE_THIS card_type <  0x40)) {
    value = BX_GEFORCE_THIS graph_intr_en;
  } else if (address == 0x40014C) {
    value = BX_GEFORCE_THIS graph_ctx_switch1;
  } else if (address == 0x400150) {
    value = BX_GEFORCE_THIS graph_ctx_switch2;
  } else if (address == 0x400158) {
    value = BX_GEFORCE_THIS graph_ctx_switch4;
  } else if (address == 0x40032c) {
    value = BX_GEFORCE_THIS graph_ctxctl_cur;
  } else if (address == 0x400700) {
    value = BX_GEFORCE_THIS graph_status;
  } else if (address == 0x400704) {
    value = BX_GEFORCE_THIS graph_trapped_addr;
  } else if (address == 0x400708) {
    value = BX_GEFORCE_THIS graph_trapped_data;
  } else if (address == 0x400718) {
    value = BX_GEFORCE_THIS graph_notify;
  } else if (address == 0x400720) {
    value = BX_GEFORCE_THIS graph_fifo;
  } else if (address == 0x400724) {
    value = BX_GEFORCE_THIS graph_bpixel;
  } else if (address == 0x400780) {
    value = BX_GEFORCE_THIS graph_channel_ctx_table;
  } else if ((address == 0x400640 && BX_GEFORCE_THIS card_type == 0x15) ||
             (address == 0x400820 && BX_GEFORCE_THIS card_type == 0x20)) {
    value = BX_GEFORCE_THIS graph_offset0;
  } else if ((address == 0x400670 && BX_GEFORCE_THIS card_type == 0x15) ||
             (address == 0x400850 && BX_GEFORCE_THIS card_type == 0x20)) {
    value = BX_GEFORCE_THIS graph_pitch0;
  } else if (address == 0x600100) {
    value = BX_GEFORCE_THIS crtc_intr;
  } else if (address == 0x600140) {
    value = BX_GEFORCE_THIS crtc_intr_en;
  } else if (address == 0x600800) {
    value = BX_GEFORCE_THIS crtc_start;
  } else if (address == 0x600804) {
    value = BX_GEFORCE_THIS crtc_config;
  } else if (address == 0x600808) {
    BX_GEFORCE_THIS crtc_raster_pos = (BX_GEFORCE_THIS crtc_raster_pos + 1) & 0xfff; // fake
    value = (VGA_READ(0x03da, 1) << 13) | BX_GEFORCE_THIS crtc_raster_pos; // hack
  } else if (address == 0x60080c) {
    value = BX_GEFORCE_THIS crtc_cursor_offset;
  } else if (address == 0x600810) {
    value = BX_GEFORCE_THIS crtc_cursor_config;
  } else if (address == 0x60081c) {
    value = BX_GEFORCE_THIS crtc_gpio_ext;
    if (BX_GEFORCE_THIS card_type == 0x35)
      value |= 0x04000000;
  } else if (address == 0x600868) {
    Bit64u display_usec =
      bx_virt_timer.time_usec(BX_GEFORCE_THIS vsync_realtime) - BX_GEFORCE_THIS s.display_start_usec;
    display_usec = display_usec % BX_GEFORCE_THIS s.vtotal_usec;
    value = (Bit32u)(BX_GEFORCE_THIS get_crtc_vtotal() * display_usec / BX_GEFORCE_THIS s.vtotal_usec);
  } else if ((address >= 0x601300 && address < 0x601400) ||
             (address >= 0x603300 && address < 0x603400)) {
    value = register_read8(address);
  } else if (address == 0x680300) {
    value = BX_GEFORCE_THIS ramdac_cu_start_pos;
  } else if (address == 0x680404) { // RAMDAC_NV10_CURSYNC
    value = 0x00000000;
  } else if (address == 0x680508) {
    value = BX_GEFORCE_THIS ramdac_vpll;
  } else if (address == 0x68050c) {
    value = BX_GEFORCE_THIS ramdac_pll_select;
  } else if (address == 0x680578) {
    value = BX_GEFORCE_THIS ramdac_vpll_b;
  } else if (address == 0x680600) {
    value = BX_GEFORCE_THIS ramdac_general_control;
  } else if (address == 0x680828) { // PRAMDAC_FP_HCRTC
    value = 0x00000000; // Second monitor is disconnected
  } else if ((address >= 0x681300 && address < 0x681400) ||
             (address >= 0x683300 && address < 0x683400)) {
    value = register_read8(address);
  } else if (address >= 0x700000 && address < 0x800000) {
    Bit32u offset = address & 0x000fffff;
    if (offset & 3) {
      value =
        ramin_read8(offset + 0) << 0 |
        ramin_read8(offset + 1) << 8 |
        ramin_read8(offset + 2) << 16 |
        ramin_read8(offset + 3) << 24;
    } else {
      value = ramin_read32(offset);
    }
  } else if ((address >= 0x800000 && address < 0xA00000) ||
             (address >= 0xC00000 && address < 0xE00000)) {
    Bit32u chid;
    Bit32u offset;
    if (address >= 0x800000 && address < 0xA00000) {
      chid = (address >> 16) & 0x1F;
      offset = address & 0x1FFF;
    } else {
      chid = (address >> 12) & 0x1FF;
      if (chid >= GEFORCE_CHANNEL_COUNT) {
        BX_PANIC(("Channel id >= 32"));
        chid = 0;
      }
      offset = address & 0x1FF;
    }
    value = 0x00000000;
    Bit32u curchid = BX_GEFORCE_THIS fifo_cache1_push1 & 0x1F;
    if (offset == 0x54 && address >= 0xC00000 && address < 0xE00000) {
      if (BX_GEFORCE_THIS chs[chid].subr_active)
        value = BX_GEFORCE_THIS chs[chid].subr_return;
      else if (curchid == chid)
        value = BX_GEFORCE_THIS fifo_cache1_dma_get;
      else
        value = ramfc_read32(chid, 0x4);
    } else if (offset == 0x10) {
      value = 0xffff;
    } else if (offset >= 0x40 && offset <= 0x48) {
      if (curchid == chid) {
        if (offset == 0x40)
          value = BX_GEFORCE_THIS fifo_cache1_dma_put;
        else if (offset == 0x44)
          value = BX_GEFORCE_THIS fifo_cache1_dma_get;
        else if (offset == 0x48)
          value = BX_GEFORCE_THIS fifo_cache1_ref_cnt;
      } else {
        if (offset == 0x40)
          value = ramfc_read32(chid, 0x0);
        else if (offset == 0x44)
          value = ramfc_read32(chid, 0x4);
        else if (offset == 0x48)
          value = ramfc_read32(chid, 0x8);
      }
    } else {
      BX_ERROR(("Unknown FIFO offset 0x%08x", offset));
    }
  } else {
    value = BX_GEFORCE_THIS unk_regs[address / 4];
  }
  return value;
}

void bx_geforce_c::register_write32(Bit32u address, Bit32u value)
{
  if (address == 0x100) {
    BX_GEFORCE_THIS mc_soft_intr = (bool)(value >> 31);
    update_irq_level();
  } else if (address == 0x140) {
    BX_GEFORCE_THIS mc_intr_en = value;
    update_irq_level();
  } else if (address == 0x200) {
    BX_GEFORCE_THIS mc_enable = value;
  } else if (address >= 0x1800 && address < 0x1900) {
    // PCI configuration space mirror: same handling as a configuration write
    BX_GEFORCE_THIS pci_write_handler_common((address - 0x1800) & 0xfc, value, 4);
  } else if (address == 0x1100) {
    BX_GEFORCE_THIS bus_intr &= ~value;
    update_irq_level();
  } else if (address == 0x1140) {
    BX_GEFORCE_THIS bus_intr_en = value;
    update_irq_level();
  } else if (address == 0x2100) {
    BX_GEFORCE_THIS fifo_intr &= ~value;
    update_irq_level();
  } else if (address == 0x2140) {
    BX_GEFORCE_THIS fifo_intr_en = value;
    update_irq_level();
  } else if (address == 0x2210) {
    BX_GEFORCE_THIS fifo_ramht = value;
  } else if (address == 0x2214 && BX_GEFORCE_THIS card_type < 0x40) {
    BX_GEFORCE_THIS fifo_ramfc = value;
  } else if (address == 0x2218) {
    BX_GEFORCE_THIS fifo_ramro = value;
  } else if (address == 0x2220 && BX_GEFORCE_THIS card_type >= 0x40) {
    BX_GEFORCE_THIS fifo_ramfc = value;
  } else if (address == 0x2504) {
    bool process = (BX_GEFORCE_THIS fifo_mode | value) != BX_GEFORCE_THIS fifo_mode;
    BX_GEFORCE_THIS fifo_mode = value;
    if (process)
      fifo_process();
  } else if (address == 0x3200) {
    BX_GEFORCE_THIS fifo_cache1_push0 = value;
    if ((BX_GEFORCE_THIS fifo_cache1_push0 & 1) != 0)
      fifo_process();
  } else if (address == 0x3204) {
    BX_GEFORCE_THIS fifo_cache1_push1 = value;
  } else if (address == 0x3210) {
    BX_GEFORCE_THIS fifo_cache1_put = value & (GEFORCE_CACHE1_SIZE * 4 - 1);
  } else if (address == 0x3220) {
    BX_GEFORCE_THIS fifo_cache1_dma_push = value;
  } else if (address == 0x322c) {
    BX_GEFORCE_THIS fifo_cache1_dma_instance = value;
  } else if (address == 0x3240) {
    // pushbuffer pointers are dword aligned
    BX_GEFORCE_THIS fifo_cache1_dma_put = value & ~3;
  } else if (address == 0x3244) {
    BX_GEFORCE_THIS fifo_cache1_dma_get = value & ~3;
  } else if (address == 0x3248) {
    BX_GEFORCE_THIS fifo_cache1_ref_cnt = value;
  } else if (address == 0x3250) {
    BX_GEFORCE_THIS fifo_cache1_pull0 = value;
    if ((BX_GEFORCE_THIS fifo_cache1_pull0 & 1) != 0)
      fifo_process();
  } else if (address == 0x3270) {
    BX_GEFORCE_THIS fifo_cache1_get = value & (GEFORCE_CACHE1_SIZE * 4 - 1);
    if (BX_GEFORCE_THIS fifo_cache1_get != BX_GEFORCE_THIS fifo_cache1_put) {
      BX_GEFORCE_THIS fifo_intr |= 0x00000001;
    } else {
      BX_GEFORCE_THIS fifo_intr &= ~0x00000001;
      BX_GEFORCE_THIS fifo_cache1_pull0 &= ~0x00000100;
      if (BX_GEFORCE_THIS fifo_wait_soft) {
        BX_GEFORCE_THIS fifo_wait_soft = false;
        update_fifo_wait();
        fifo_process();
      }
    }
    update_irq_level();
  } else if (address == 0x32e0) {
    BX_GEFORCE_THIS fifo_grctx_instance = value;
  } else if (address == 0x9100) {
    BX_GEFORCE_THIS timer_intr &= ~value;
  } else if (address == 0x9140) {
    BX_GEFORCE_THIS timer_intr_en = value;
  } else if (address == 0x9200) {
    BX_GEFORCE_THIS timer_num = value;
  } else if (address == 0x9210) {
    BX_GEFORCE_THIS timer_den = value;
  } else if (address == 0x9400 || address == 0x9410) {
    BX_GEFORCE_THIS timer_inittime2 = bx_pc_system.time_nsec();
    if (address == 0x9400) {
      BX_GEFORCE_THIS timer_inittime1 = 
        (BX_GEFORCE_THIS timer_inittime1 & BX_CONST64(0xFFFFFFFF00000000)) | value;
    } else {
      BX_GEFORCE_THIS timer_inittime1 =
        (BX_GEFORCE_THIS timer_inittime1 & BX_CONST64(0x00000000FFFFFFFF)) | ((Bit64u)value << 32);
    }
  } else if (address == 0x9420) {
    BX_GEFORCE_THIS timer_alarm = value;
  } else if ((address >= 0xc0300 && address < 0xc0400) ||
             (address >= 0xc2300 && address < 0xc2400)) {
    register_write8(address, value);
  } else if (address == 0x101000) {
    if (value >> 31)
      BX_GEFORCE_THIS straps0_primary = value;
    else
      BX_GEFORCE_THIS straps0_primary = BX_GEFORCE_THIS straps0_primary_original;
  } else if (address == 0x400100) {
    BX_GEFORCE_THIS graph_intr &= ~value;
    update_irq_level();
    if (BX_GEFORCE_THIS fifo_wait_notify && BX_GEFORCE_THIS graph_intr == 0) {
      BX_GEFORCE_THIS fifo_wait_notify = false;
      update_fifo_wait();
      fifo_process();
    }
  } else if (address == 0x400104) {
    BX_GEFORCE_THIS graph_nstatus = value;
  } else if (address == 0x400108) {
    BX_GEFORCE_THIS graph_nsource = value;
  } else if ((address == 0x40013C && BX_GEFORCE_THIS card_type >= 0x40) ||
             (address == 0x400140 && BX_GEFORCE_THIS card_type < 0x40)) {
    BX_GEFORCE_THIS graph_intr_en = value;
    update_irq_level();
  } else if (address == 0x40014C) {
    BX_GEFORCE_THIS graph_ctx_switch1 = value;
  } else if (address == 0x400150) {
    BX_GEFORCE_THIS graph_ctx_switch2 = value;
  } else if (address == 0x400158) {
    BX_GEFORCE_THIS graph_ctx_switch4 = value;
  } else if (address == 0x40032c) {
    BX_GEFORCE_THIS graph_ctxctl_cur = value;
  } else if (address == 0x400700) {
    BX_GEFORCE_THIS graph_status = value;
  } else if (address == 0x400704) {
    BX_GEFORCE_THIS graph_trapped_addr = value;
  } else if (address == 0x400708) {
    BX_GEFORCE_THIS graph_trapped_data = value;
  } else if (address == 0x400718) {
    BX_GEFORCE_THIS graph_notify = value;
  } else if (address == 0x40071c) {
    if ((value & 0x00000002) != 0) {
      BX_GEFORCE_THIS graph_flip_read++;
      if (BX_GEFORCE_THIS graph_flip_modulo != 0)
        BX_GEFORCE_THIS graph_flip_read %= BX_GEFORCE_THIS graph_flip_modulo;
      if (BX_GEFORCE_THIS fifo_wait_flip &&
          BX_GEFORCE_THIS graph_flip_read != BX_GEFORCE_THIS graph_flip_write) {
        BX_GEFORCE_THIS fifo_wait_flip = false;
        update_fifo_wait();
        fifo_process();
      }
    }
  } else if (address == 0x400720) {
    BX_GEFORCE_THIS graph_fifo = value;
  } else if (address == 0x400724) {
    BX_GEFORCE_THIS graph_bpixel = value;
  } else if (address == 0x400780) {
    BX_GEFORCE_THIS graph_channel_ctx_table = value;
  } else if ((address == 0x400640 && BX_GEFORCE_THIS card_type == 0x15) ||
             (address == 0x400820 && BX_GEFORCE_THIS card_type == 0x20)) {
    BX_GEFORCE_THIS graph_offset0 = value;
  } else if ((address == 0x400670 && BX_GEFORCE_THIS card_type == 0x15) ||
             (address == 0x400850 && BX_GEFORCE_THIS card_type == 0x20)) {
    BX_GEFORCE_THIS graph_pitch0 = value;
  } else if (address == 0x600100) {
    BX_GEFORCE_THIS crtc_intr &= ~value;
    update_irq_level();
  } else if (address == 0x600140) {
    BX_GEFORCE_THIS crtc_intr_en = value;
    update_irq_level();
  } else if (address == 0x600800) {
    BX_GEFORCE_THIS crtc_start = value;
    BX_GEFORCE_THIS svga_needs_update_mode = 1;
  } else if (address == 0x600804) {
    BX_GEFORCE_THIS crtc_config = value;
  } else if (address == 0x60080c) {
    BX_GEFORCE_THIS crtc_cursor_offset = value;
    BX_GEFORCE_THIS hw_cursor.offset = BX_GEFORCE_THIS crtc_cursor_offset;
  } else if (address == 0x600810) {
    BX_GEFORCE_THIS crtc_cursor_config = value;
    BX_GEFORCE_THIS hw_cursor.enabled =
      (BX_GEFORCE_THIS crtc.reg[0x31] & 0x01) || (value & 0x00000001);
    BX_GEFORCE_THIS hw_cursor.vram =
      (BX_GEFORCE_THIS crtc.reg[0x30] & 0x80) || (value & 0x00000100) ||
      (BX_GEFORCE_THIS card_type >= 0x40);
    BX_GEFORCE_THIS hw_cursor.size = value & 0x00010000 ? 64 : 32;
    BX_GEFORCE_THIS hw_cursor.bpp32 = value & 0x00001000;
  } else if (address == 0x60081c) {
    BX_GEFORCE_THIS crtc_gpio_ext = value;
  } else if ((address >= 0x601300 && address < 0x601400) ||
             (address >= 0x603300 && address < 0x603400)) {
    register_write8(address, value);
  } else if (address == 0x680300) {
    Bit16s prevx = BX_GEFORCE_THIS hw_cursor.x;
    Bit16s prevy = BX_GEFORCE_THIS hw_cursor.y;
    BX_GEFORCE_THIS ramdac_cu_start_pos = value;
    BX_GEFORCE_THIS hw_cursor.x = (Bit32s)BX_GEFORCE_THIS ramdac_cu_start_pos << 20 >> 20;
    BX_GEFORCE_THIS hw_cursor.y = (Bit32s)BX_GEFORCE_THIS ramdac_cu_start_pos << 4 >> 20;
    BX_GEFORCE_THIS redraw_area_nd(prevx, prevy,
      BX_GEFORCE_THIS hw_cursor.size, BX_GEFORCE_THIS hw_cursor.size);
    BX_GEFORCE_THIS redraw_area_nd(BX_GEFORCE_THIS hw_cursor.x, BX_GEFORCE_THIS hw_cursor.y,
      BX_GEFORCE_THIS hw_cursor.size, BX_GEFORCE_THIS hw_cursor.size);
  } else if (address == 0x680508) {
    BX_GEFORCE_THIS ramdac_vpll = value;
    BX_GEFORCE_THIS calculate_retrace_timing();
  } else if (address == 0x68050c) {
    BX_GEFORCE_THIS ramdac_pll_select = value;
    BX_GEFORCE_THIS calculate_retrace_timing();
  } else if (address == 0x680578) {
    BX_GEFORCE_THIS ramdac_vpll_b = value;
    BX_GEFORCE_THIS calculate_retrace_timing();
  } else if (address == 0x680600) {
    BX_GEFORCE_THIS ramdac_general_control = value;
    BX_GEFORCE_THIS s.dac_shift = (value >> 20) & 1 ? 0 : 2;
  } else if ((address >= 0x681300 && address < 0x681400) ||
             (address >= 0x683300 && address < 0x683400)) {
    register_write8(address, value);
  } else if (address >= 0x700000 && address < 0x800000) {
    ramin_write32(address - 0x700000, value);
  } else if ((address >= 0x800000 && address < 0xA00000) ||
             (address >= 0xC00000 && address < 0xE00000)) {
    Bit32u chid;
    Bit32u offset;
    if (address >= 0x800000 && address < 0xA00000) {
      chid = (address >> 16) & 0x1F;
      offset = address & 0x1FFF;
    } else {
      chid = (address >> 12) & 0x1FF;
      if (chid >= GEFORCE_CHANNEL_COUNT) {
        BX_PANIC(("Channel id >= 32"));
        chid = 0;
      }
      offset = address & 0x1FF;
    }
    if ((BX_GEFORCE_THIS fifo_mode & (1 << chid)) != 0) {
      if (offset == 0x40) {
        Bit32u curchid = BX_GEFORCE_THIS fifo_cache1_push1 & 0x1F;
        if (curchid == chid)
          BX_GEFORCE_THIS fifo_cache1_dma_put = value & ~3;
        else
          ramfc_write32(chid, 0x0, value & ~3);
        fifo_process(chid);
      }
    } else if (address >= 0x800000 && address < 0xA00000) {
      Bit32u subc = (address >> 13) & 7;
      execute_command(chid, subc, offset / 4, value);
    }
  } else {
    BX_GEFORCE_THIS unk_regs[address / 4] = value;
  }
}

void bx_geforce_c::svga_init_pcihandlers(void)
{
  BX_GEFORCE_THIS devfunc = 0x00;
  DEV_register_pci_handlers2(BX_GEFORCE_THIS_PTR,
      &BX_GEFORCE_THIS devfunc, BX_PLUGIN_GEFORCE, "GeForce AGP", true);
  Bit16u devid = 0x0000;
  Bit8u revid = 0x00;
  if (BX_GEFORCE_THIS card_type == 0x15) {
    devid = 0x0150;
  } else if (BX_GEFORCE_THIS card_type == 0x20) {
    devid = 0x0202;
    revid = 0xA3;
  } else if (BX_GEFORCE_THIS card_type == 0x35) {
    devid = 0x0331;
  } else if (BX_GEFORCE_THIS card_type == 0x40) {
    devid = 0x0045;
  }
  BX_GEFORCE_THIS init_pci_conf(0x10DE, devid, revid, 0x030000, 0x00, BX_PCI_INTA);

  BX_GEFORCE_THIS init_bar_mem(0, GEFORCE_PNPMMIO_SIZE, geforce_mem_read_handler, geforce_mem_write_handler);
  BX_GEFORCE_THIS pci_conf[0x14] = 0x08;
  BX_GEFORCE_THIS init_bar_mem(1, BX_GEFORCE_THIS s.memsize, geforce_mem_read_handler, geforce_mem_write_handler);
  if (BX_GEFORCE_THIS bar2_size != 0) {
    if (BX_GEFORCE_THIS card_type == 0x20)
      BX_GEFORCE_THIS pci_conf[0x18] = 0x08;
    BX_GEFORCE_THIS init_bar_mem(2, BX_GEFORCE_THIS bar2_size, geforce_mem_read_handler, geforce_mem_write_handler);
  }
  BX_GEFORCE_THIS load_pci_rom(SIM->get_param_string(BXPN_VGA_ROM_PATH)->getptr(),
                               geforce_mem_read_handler);

  BX_GEFORCE_THIS pci_conf[0x2c] = 0x7D;
  BX_GEFORCE_THIS pci_conf[0x2d] = 0x10;
  if (BX_GEFORCE_THIS card_type == 0x15) {
    BX_GEFORCE_THIS pci_conf[0x2e] = 0x42;
    BX_GEFORCE_THIS pci_conf[0x2f] = 0x28;
  } else if (BX_GEFORCE_THIS card_type == 0x20) {
    BX_GEFORCE_THIS pci_conf[0x2e] = 0x63;
    BX_GEFORCE_THIS pci_conf[0x2f] = 0x28;
  } else if (BX_GEFORCE_THIS card_type == 0x35) {
    BX_GEFORCE_THIS pci_conf[0x2e] = 0x7B;
    BX_GEFORCE_THIS pci_conf[0x2f] = 0x29;
  } else if (BX_GEFORCE_THIS card_type == 0x40) {
    BX_GEFORCE_THIS pci_conf[0x2e] = 0x96;
    BX_GEFORCE_THIS pci_conf[0x2f] = 0x29;
  }
  BX_GEFORCE_THIS pci_conf[0x40] = BX_GEFORCE_THIS pci_conf[0x2c];
  BX_GEFORCE_THIS pci_conf[0x41] = BX_GEFORCE_THIS pci_conf[0x2d];
  BX_GEFORCE_THIS pci_conf[0x42] = BX_GEFORCE_THIS pci_conf[0x2e];
  BX_GEFORCE_THIS pci_conf[0x43] = BX_GEFORCE_THIS pci_conf[0x2f];

  BX_GEFORCE_THIS pci_conf[0x06] = 0xB0;
  BX_GEFORCE_THIS pci_conf[0x07] = 0x02;
  BX_GEFORCE_THIS pci_conf[0x34] = 0x60;
  BX_GEFORCE_THIS pci_conf[0x44] = 0x02;
  BX_GEFORCE_THIS pci_conf[0x45] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x46] = 0x20;
  BX_GEFORCE_THIS pci_conf[0x47] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x48] = 0x07;
  BX_GEFORCE_THIS pci_conf[0x49] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x4a] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x4b] = 0x1F;
  BX_GEFORCE_THIS pci_conf[0x54] = 0x01;
  BX_GEFORCE_THIS pci_conf[0x55] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x56] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x57] = 0x00;
  BX_GEFORCE_THIS pci_conf[0x60] = 0x01;
  BX_GEFORCE_THIS pci_conf[0x61] = 0x44;
  BX_GEFORCE_THIS pci_conf[0x62] = 0x02;
  BX_GEFORCE_THIS pci_conf[0x63] = 0x00;
}

void bx_geforce_c::pci_write_handler(Bit8u address, Bit32u value, unsigned io_len)
{
  Bit8u value8, oldval;

  if ((address >= 0x1c) && (address < 0x2c))
    return;

  BX_DEBUG_PCI_WRITE(address, value, io_len);
  for (unsigned i=0; i<io_len; i++) {
    value8 = (value >> (i*8)) & 0xFF;
    oldval = pci_conf[address+i];
    switch (address + i) {
      case 0x06:
      case 0x07:
        value8 = oldval;
        break;
    }
    pci_conf[address+i] = value8;
  }
}

#if BX_DEBUGGER
void bx_geforce_c::debug_dump(int argc, char **argv)
{
  bx_vgacore_c::debug_dump(argc, argv);
}
#endif

#endif // BX_SUPPORT_GEFORCE
