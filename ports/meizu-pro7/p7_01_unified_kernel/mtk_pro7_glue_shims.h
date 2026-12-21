/*
 * bsd/dev/mtk_pro7_glue_shims.h
 *
 * Unified XNU-8796 (i16-f12) glue declarations & subsystem coordination API
 * for Meizu PRO 7 (MT6757CD) & Meizu MX6 (MT6797) kernel drivers (MZ02..MZ11).
 *
 * SAFETY INVARIANT:
 *   Every PRO 7 driver is strictly opt-in behind its own boot-arg (default 0).
 *   There is NO "meizu_pro7_all" switch (one-variable-per-run safety rule).
 *   When meizu_mtk=0 (or omitted) and all individual meizu_* boot-args are 0,
 *   ZERO hardware MMIO maps or writes occur on QEMU (-cpu cortex-a53) or vayu.
 */

#ifndef _BSD_DEV_MTK_PRO7_GLUE_SHIMS_H_
#define _BSD_DEV_MTK_PRO7_GLUE_SHIMS_H_

#include <mach/mach_types.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Subsystem IDs tracked by bsd/dev/mtk_pro7_registry.c -------------- */
typedef enum {
	MTK_PRO7_SUBSYS_CORE        = (1u << 0),
	MTK_PRO7_SUBSYS_FB          = (1u << 1),
	MTK_PRO7_SUBSYS_REAR_AMOLED = (1u << 2),
	MTK_PRO7_SUBSYS_USB         = (1u << 3),
	MTK_PRO7_SUBSYS_EMMC        = (1u << 4),
	MTK_PRO7_SUBSYS_I2C         = (1u << 5),
	MTK_PRO7_SUBSYS_TOUCH       = (1u << 6),
	MTK_PRO7_SUBSYS_KEYS        = (1u << 7),
	MTK_PRO7_SUBSYS_BATT        = (1u << 8),
	MTK_PRO7_SUBSYS_AUDIO       = (1u << 9),
	MTK_PRO7_SUBSYS_MALI        = (1u << 10),
	MTK_PRO7_SUBSYS_CAMERA      = (1u << 11),
	MTK_PRO7_SUBSYS_TORCH       = (1u << 12),
	MTK_PRO7_SUBSYS_CCCI        = (1u << 13),
	MTK_PRO7_SUBSYS_CONNSYS_BT  = (1u << 14),
	MTK_PRO7_SUBSYS_CONNSYS_WF  = (1u << 15),
	MTK_PRO7_SUBSYS_WIFI_GEN2   = (1u << 16),
	MTK_PRO7_SUBSYS_CPUFREQ     = (1u << 17),
	MTK_PRO7_SUBSYS_SENSORS     = (1u << 18),
	MTK_PRO7_SUBSYS_SPI0        = (1u << 19),
	MTK_PRO7_SUBSYS_MBACK_CAP   = (1u << 20),
	MTK_PRO7_SUBSYS_POWER_CLK   = (1u << 21),
	MTK_PRO7_SUBSYS_WIFI_EN0    = (1u << 22),
	MTK_PRO7_SUBSYS_BT_BRIDGE   = (1u << 23),
	MTK_PRO7_SUBSYS_MODEM_PDP   = (1u << 24),
	MTK_PRO7_SUBSYS_AUDIO_HAL   = (1u << 25),
	MTK_PRO7_SUBSYS_VSYNC_PM    = (1u << 26),
	MTK_PRO7_SUBSYS_A53_TUNE    = (1u << 27),
	MTK_PRO7_SUBSYS_VDEC        = (1u << 28),
	MTK_PRO7_SUBSYS_VENC        = (1u << 29),
} mtk_pro7_subsys_bit_t;

/* ---- Unified PRO 7 Registry (bsd/dev/mtk_pro7_registry.c) -------------- */
uint32_t mtk_pro7_registry_active_mask(void);
uint32_t mtk_pro7_registry_board(void);
void     mtk_pro7_registry_mark_active(uint32_t subsys_bit);
void     mtk_pro7_registry_bsd_input_hook(void);
void     mtk_pro7_registry_bsd_audio_hook(void);
void     mtk_pro7_quiesce_all(void);

/* ---- MZ02 Core (bsd/dev/mtk_meizu_core.c & pexpert/arm/pe_serial.c) ---- */
void mtk_meizu_core_init(void);
bool mtk_meizu_sysirq_is_active(void);
bool mtk_meizu_sysirq_set_type(uint32_t gic_intid, uint32_t irq_type);
bool mtk_meizu_wdt_pet_now(void);
void mtk_meizu_loader_return_quiesce(void);
void mtk_uart_loader_log_putc(char c);

/* ---- MZ04 Primary Display & Rear AMOLED (mtk_meizu_fb.c, mtk_pro7_rear_amoled.c) */
int  mtk_meizu_fb_init(uint64_t fb_phys, uint32_t width, uint32_t height,
                       uint32_t row_bytes, uint64_t vram_size);
int  mtk_meizu_fb_present(uint32_t next_phys_addr);
int  mtk_meizu_fb_vsync_irq(void);
int  mtk_meizu_fb_set_backlight(uint8_t level_0_255);
int  mtk_meizu_fb_set_hbm(int enable);
int  mtk_meizu_fb_set_lut(uint8_t lut_mode);
void mtk_pro7_rear_amoled_attach(void);

/* ---- MZ05 USB MTU3/MUSB Bridge (mtk_usbnet_bridge.c) ------------------- */
bool        mtk_usbnet_init(void);
bool        mtk_usbnet_is_active(void);
uint32_t    mtk_usbnet_rd(vm_offset_t off);
void        mtk_usbnet_wr(vm_offset_t off, uint32_t v);
vm_offset_t mtk_usbnet_dma_va(vm_offset_t off);
uint64_t    mtk_usbnet_dma_pa(vm_offset_t off);
void        mtk_usbnet_setup_arm(void);
void        mtk_usbnet_setup_done(void);
uint64_t    mtk_usbnet_events(void);
int         mtk_usbnet_ep_config(unsigned int phys, uint32_t type, uint32_t maxpkt,
                                 uint32_t fifo, uint32_t binterval, bool xip, uint32_t action);
int         mtk_usbnet_ep_cmd_rsc(unsigned int phys, uint32_t cmd, uint32_t p0,
                                  uint32_t p1, uint32_t p2, uint32_t *rsc);
void        mtk_usbnet_trb(vm_offset_t trb, uint64_t buf_pa, uint32_t size, uint32_t ctrl);
void        mtk_usbnet_quiesce(void);

/* ---- MZ06 eMMC MSDC0 (mtk_meizu_emmc.c) -------------------------------- */
int  meizu_emmc_root(dev_t *root);
void meizu_emmc_devfs(void);
bool meizu_emmc_is_active(void);

/* ---- MZ07 I2C / Touch / Keys / PWRAP Battery --------------------------- */
void mtk_meizu_i2c_init(void);
void mtk_meizu_touch_init(void);
void mtk_meizu_keys_init(void);
void mtk_meizu_pwrap_batt_init(void);

/* ---- MZ08 Audio AFE + CS43130 Hi-Fi DAC -------------------------------- */
void mtk_meizu_afe_init(void);
void mtk_meizu_afe_irq(void);
void mtk_meizu_afe_quiesce(void);

/* ---- MZ09 Mali-T880 GPU ------------------------------------------------ */
void meizu_mali_init(void);

/* ---- MZ10 Camera SENINF/IMX386 + Torch --------------------------------- */
void mtk_meizu_camera_init(void);
void mtk_meizu_torch_init(void);

/* ---- MZ11 Modem CCCI/CLDMA + CONNSYS BTIF/Wi-Fi ------------------------ */
void mtk_meizu_ccci_init(void);
void mtk_meizu_btif_connsys_init(void);

/* ---- Wave-2 PRO 7 Drivers (P7-02/03/04/06) ----------------------------- */
void mtk_pro7_wifi_init(void) __attribute__((weak));
void meizu_pro7_cpufreq_init(void) __attribute__((weak));
void meizu_pro7_cpufreq_quiesce(void) __attribute__((weak));
int  mtk_pro7_sensors_init(void) __attribute__((weak));
void mtk_pro7_sensors_quiesce(void) __attribute__((weak));
void mtk_pro7_spi0_init(void) __attribute__((weak));
void mtk_pro7_mback_goodix_init(void) __attribute__((weak));

/* ---- Wave-3 PRO 7 Drivers (P7W3-01/02/03/04/05/07/08/10) --------------- */
int  mtk_pro7_clk_init(void) __attribute__((weak));
int  mtk_pro7_clk_enable_i2c_bus(uint32_t bus_id) __attribute__((weak));
int  mtk_pro7_clk_enable_ssusb(void) __attribute__((weak));
int  mtk_pro7_clk_enable_audio(void) __attribute__((weak));
int  mtk_pro7_clk_enable_camera(void) __attribute__((weak));
int  mtk_pro7_clk_enable_consys(void) __attribute__((weak));
void mtk_pro7_clk_quiesce(void) __attribute__((weak));
void mtk_pro7_wifi_en0_bridge_init(void) __attribute__((weak));
void mtk_pro7_bt_ios_bridge_init(void) __attribute__((weak));
void mtk_pro7_bt_ios_bridge_quiesce(void) __attribute__((weak));
void mtk_pro7_modem_ios_bridge_init(void) __attribute__((weak));
void mtk_pro7_audio_hal_bridge_init(void) __attribute__((weak));
void mtk_pro7_audio_hal_bridge_quiesce(void) __attribute__((weak));
int  meizu_pro7_display_vsync_pm_init(uint64_t fb_phys, uint32_t width, uint32_t height,
                                      uint32_t row_bytes, uint64_t vram_size) __attribute__((weak));
void meizu_pro7_display_vsync_pm_quiesce(void) __attribute__((weak));
void meizu_pro7_a53_sched_jetsam_init(void) __attribute__((weak));
void meizu_pro7_a53_sched_jetsam_quiesce(void) __attribute__((weak));

/* ---- Wave-4 PRO 7 Hardware Video Codecs (P7W4-06/07) ------------------- */
void mtk_pro7_vdec_init(void) __attribute__((weak));
void mtk_pro7_vdec_quiesce(void) __attribute__((weak));
void mtk_pro7_venc_init(void) __attribute__((weak));
void mtk_pro7_venc_quiesce(void) __attribute__((weak));

#ifdef __cplusplus
}
#endif

#endif /* _BSD_DEV_MTK_PRO7_GLUE_SHIMS_H_ */
