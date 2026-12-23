/*
 * test_f46_12.c — Host C11 ASan+UBSan test suite for vayu_f46_cmdline_budget.h
 * Verifies:
 *   1. Exact loader.c dynamic prefix byte math across all 3 OSes (i16, i27, mac13).
 *   2. Exact f45 cmdline forensic findings (i27-f45 & mac13-f45 worst-case > 3950)
 *      AND exact proposed f46 cmdlines (ALL 3 strictly <= 3950 / 4095).
 *   3. Slot/partition geometry bounds (boot <= 128 MiB, sda34 <= 16,384 x 4K,
 *      sda35 <= 16,383 x 4K strictly BEFORE HKLAYOUT @ 3,686,399).
 *   4. HKBOOT01 header CRC-32, magic, flags, part_name, NUL-termination, overflow.
 *   5. ANDROID! header magic, version, page alignment, empty-header-cmdline gate.
 *   6. Safety gates: vayu_usb_stable=1, strict vayu_ruca_scoped=2 on iOS,
 *      zero duplicate keys, zero cross-OS contamination, zero DualSense/gamepad
 *      tokens, zero secret leaks, zero NUL truncation.
 *   7. F46 opt-in boot-arg resolution & explicit =0 override precedence.
 */

#include <stdio.h>
#include <string.h>
#include "vayu_f46_cmdline_budget.h"

static unsigned g_pass = 0U;
static unsigned g_fail = 0U;

#define CHECK(cond, msg) do {                                                \
	if (cond) {                                                          \
		g_pass++;                                                    \
	} else {                                                             \
		g_fail++;                                                    \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	}                                                                    \
} while (0)

static void
wr_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void
wr_le64(uint8_t *p, uint64_t v)
{
	wr_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
	wr_le32(p + 4, (uint32_t)(v >> 32));
}

static void
build_valid_hkboot(uint8_t blk[512], uint32_t os_kind, uint32_t payload_size,
    const char *label, const char *part_name, uint32_t flags)
{
	memset(blk, 0, 512);
	uint64_t blocks = ((uint64_t)payload_size + 4095ULL) / 4096ULL;
	wr_le64(blk + 0, VAYU_F46_HKBOOT_MAGIC);
	wr_le32(blk + 8, VAYU_F46_HKBOOT_VERSION);
	wr_le32(blk + 12, os_kind);
	wr_le32(blk + 16, payload_size);
	wr_le32(blk + 20, 0U);
	wr_le64(blk + 24, blocks);
	memcpy(blk + 64, label, strlen(label));
	memcpy(blk + 96, part_name, strlen(part_name));
	wr_le32(blk + 112, flags);
	uint32_t crc = vayu_f46_crc32_ieee(blk, 512);
	wr_le32(blk + 20, crc);
}

static void
build_valid_android(uint8_t hdr[2048], uint32_t k_sz, uint32_t page_sz, uint32_t ver)
{
	memset(hdr, 0, 2048);
	memcpy(hdr, "ANDROID!", 8);
	wr_le32(hdr + 8, k_sz);
	wr_le32(hdr + 36, page_sz);
	wr_le32(hdr + 40, ver);
}

/* Exact verified f45 + proposed f46 cmdlines */
static const char k_i16_f45[] =
    "ufs=2 root_apfs=ufs_darwin ufs_write=1 var_store=1 bootcpu=7 cpus=8 vtimer_intid=19 "
    "vayu_fp_f15=2 touchscreen=1 nvt_qup=1 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 battery=1 "
    "buttons=1 cpufreq=1 cpufreq_vayu=1 vayu_wled=2 usb_handover=1 usbnet_static=1 usbnet_cmd=1 "
    "bcb_reboot=1 sweetd=1 stop_deadline=10 var_hfs=1 vayu_audio_mi2s=1 vayu_audio=4 vayu_jack=3 "
    "vayu_jack_pins=1 vayu_sound=5 vayu_audio_amp=1 vayu_audio_xnu_tlmm=1 vayu_sound_keep=1 "
    "cam=5 vayu_cam_f15=2 vayu_camera=6 vayu_camera_af=1 vayu_camera_fps=30 "
    "vayu_camera_xnu_tlmm=1 vayu_cam_pins=1 motion_orient=2 fb_120=1 fb_early=1 t120=1 "
    "t120_vel=1 touch_hz=240 vayu_ddr=1 vayu_vsync=2 msgbuf=1048576 wlan.debug.generate-mac "
    "vayu_bt_loader=2 vayu_bt=9 vayu_bt_keep=1 vayu_bt_wait=8 vayu_bt_vsc=2 vayu_modem=3 "
    "vayu_modem_chan=1 vayu_wifi=2 vayu_rmtfs=2 vayu_cell_wait=60 vayu_cell_online=1 "
    "vayu_cell_provision=1 vayu_cell_register=1 vayu_wifi_qdss=1 vayu_wifi_wmi=8 vayu_wifi_mac=1 "
    "vayu_wifi_pmk_file=1 vayu_wifi_bdf_name=bd_j20s.bin vayu_sms=1 vayu_sms_routes=1 "
    "vayu_wifi_dhcp=2 vayu_nfc_pins=1 vayu_nfc_xnu_tlmm=1 vayu_nfc_ios=2 vayu_nfc_f15=1 "
    "ct_policy=1 vayu_cell_ntp=1 vayu_wifi_a80211=2 vayu_fp_gf_real=1 vayu_thermal_hot=80 "
    "vayu_cell_apn=internet vayu_bb=1 fw_part=1 vayu_modem_fw_wait=60 vayu_modem_keep=1 "
    "vayu_cam_uw=1 vayu_cam_uw_pin=1 cam_uw_dev=1 vayu_bt_vsc_dup=16 vayu_haptic=3 torch=3 "
    "torch_ma=125 var_fsck=1 vayu_hfs_clean_unmount=1 jb_prep=1 persona_lax=1 sapd=2 sapd_buy=1 "
    "appleid_compat=1 vayu_ui_f15=1 gnss_xtra=1 ufs_var_native=1 var_apfs=1 vayu_chg_enable=1 "
    "vayu_wifi_var_persist=1 vayu_ipa=1 vayu_ipa_qmi=4 vayu_ipa_seq=3 vayu_ipa_post_auth_ms=8000 "
    "vayu_ipa_data=1 vayu_wds=1 vayu_ipv4_only=1 vayu_ipa_qmi_vendor_acks=1 "
    "vayu_cell_start_retry=1 vayu_cell_start_timeout_ms=120000 vayu_ipa_filter_accept=1 "
    "vayu_ipa_excp_route=1 vayu_cell_wds_sub=1 vayu_ipa_ap_wan_route=1 vayu_ipa_dl_fix5=2 "
    "vayu_wds_default=1 vayu_call=2 vayu_call_dial=2 vayu_call_type=1 vayu_call_bind_sub=1 "
    "vayu_call_audio=1 vayu_voice_real=1 vayu_sms_real=1 vayu_fp_real=2 vayu_fp_tz_only=1 "
    "vayu_fp_bio_ta=1 vayu_cell_configd=1 vayu_fps_fix2=1 t120_scroll=3 ct_lte=1 vayu_cell_mg=1 "
    "vayu_ctshim=1 vayu_cell_data_ctl=1 vayu_bio_mg=1 vayu_bio=1 vayu_fp_biometrickit=2 fb_rf=1 "
    "vayu_fp_pwr=1 vayu_fp_rst=2 vayu_passcode=1 fb_strip=1 vayu_cell_lte_pref=1 cam_beauty=2 "
    "cam_nr=1 cam_still_settle=1 vayu_cam_rec_fix=1 vayu_mic=1 vayu_fp_gf_op_id=1 cam_merge=1 "
    "fb_off_quiet=1 fb_surface_wait_ms=12 fb_surface_wait_l0=1 vayu_bio_unlock=1 ct_rat_fix=1 "
    "vayu_bt_ble_pay=1 vayu_bt_dt=1 vayu_pay_dblclick=1 vayu_cam_photo_jpeg=1 fb_queue=3 "
    "vayu_l3_hyst=1 icons_fix=1 vayu_cam_rec_audio=1 vayu_modem_delay=15 vayu_cam_look=1 "
    "vayu_cam_05x=1 vayu_usb_recover=1 vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 vayu_replay_enc=1 "
    "vayu_fbstream=1 vayu_memfloor=128 vayu_gpu_fair_ms=30 t120_link=2 fb_threads=4 fb_120_idle=1 "
    "cpu_suspend=2 vayu_usb_stable=1 vayu_chg_sdp_cap=1 boot_menu=1 boot_menu_efi=1 "
    "boot_menu_multi=1 boot_menu29=1 vayu_store_f38=1 vayu_cam_05x_harden=1 vayu_gcam_hdrplus=1 "
    "vayu_replay_local_mux=2 vayu_replay_dcim_mirror=1 vayu_replay_fb_feed=1 vayu_sdp_below=10 "
    "vayu_f37=1 vayu_f38=1 vayu_f39_hw=1 vayu_f41_conn=1 vayu_bt_airpods=1 vayu_usb_mux=1 "
    "vayu_usb_apple_vid=1 vayu_lockdown_f39=1 vayu_fb_cap_sid=1 vayu_cam_05x_f41=1 "
    "vayu_cam_05x_f42=1 vayu_bio_unlock_f41=1 vayu_wifi_linkloss=1 vayu_cell_failover=1 "
    "vayu_voice_f41=1 vayu_i16_power_save=1 vayu_ruca_scoped=2 usbnet_log=1 vayu_f43=1 "
    "vayu_f20=1 vayu_fp_ta_no_assign=1 vayu_cam_flash=1 vayu_torch_fix=2 vayu_cam_torch_sync=1 "
    "vayu_fp_f45=1 vayu_en2_isolate=1";

static const char k_i27_f45[] =
    "xnu=12377 vayu_i27_f38=1 vayu_sleep_safe=1 nbdroot_launchd_merge=1 vayu_replay_local_mux=2 "
    "bootcpu=7 cpus=7 vayu_smp=1 vayu27=1 vayu_pacemu=1 rd=md0 sapd=2 sapd_buy=1 appleid_compat=1 "
    "cs_enforcement_disable=1 cs_integrity_skip=1 ignition_level=1 launchd_unsecure_cache=1 "
    "vayu_spawnattr=27 vayu_hide_ramdisk=1 vayu_usbnet=3 vayu_usbnet_early_dma=1 usb_handover=1 "
    "usbnet_static=1 usbnet_cmd=1 usbnet_log=1 nbdroot_rw=1 ufs=2 ufsroot=ios27 "
    "vayu_ufs_ramcow=1 vayu_ufs_ramcow_mb=768 nbdroot_dev=ufsroot0 vayu_vsync=2 fb_120=1 "
    "sweetfb_noconsole=1 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 vayu_surface_contig=1 "
    "vayu_gpu_irq=1 vayu_surface_ev27=1 vayu_gpu_perf27=1 touchscreen=1 nvt_qup=1 buttons=1 "
    "vayu_armbl=1 cpufreq=1 cpufreq_vayu=1 cpufreq_gov=1 cpufreq_gov_prop=1 cpufreq_l3=1 "
    "vayu_thermal_hot=80 noidle=1 vayu_sched_scan_fix=1 vayu_apps27_fix=1 vayu_irq_wdog_relax=1 "
    "vayu_irq_tmr_phase=1 vayu_spi=1 bcb_reboot=1 vayu_bcb_reboot27=1 vayu_chg_enable=1 fw_part=1 "
    "vayu_audio27=1 vayu_audio=4 vayu_audio_amp=1 vayu_audio_xnu_tlmm=1 vayu_jack=3 "
    "vayu_jack_pins=1 vayu_sound=5 vayu_sound_keep=1 vayu_modem27=1 vayu_modem_keep=1 "
    "vayu_modem_keep_wifi=1 vayu_rmtfs=2 vayu_radio27=1 vayu_wifi27=1 vayu_net27=1 vayu_wifi=2 "
    "vayu_wifi_qdss=1 vayu_wifi_bdf=1 vayu_wifi_bdf_name=bd_j20s.bin vayu_wifi_wlan=1 "
    "vayu_wifi_smp2p=1 vayu_wifi_smmu=1 vayu_wifi_ce=1 vayu_wifi_smmu_ttbrfix=1 "
    "vayu_wifi_ce_addrmask=1 vayu_wifi_ce_stock=1 vayu_wifi_htc_lenient=1 vayu_wifi_htc_connect=1 "
    "vayu_wifi_wmi=8 vayu_wifi_mac=1 vayu_wifi_scan=1 vayu_wifi_dhcp=2 vayu_wifi_a80211=2 "
    "vayu_wifi_recover=1 vayu_wlan_iokit=1 cpufreq_ui_floor=1 fb_surface_wait_ms=12 "
    "fb_surface_wait_l0=1 fb_off_quiet=1 "
    "sweetinject=/private/bootstrap/lib/libhakios.sb27.dylib,SpringBoard;"
    "/usr/lib/libhakios-mescal-full.dylib,AppStore,appstored,itunesstored,amsaccountsd,akd,accountsd;"
    "/usr/lib/libhakios-store.dylib,AppStore,appstored;"
    "/usr/lib/libhakios-fairplay.dylib,fairplayd.H2;"
    "/usr/lib/libhakios-appleid.dylib,akd,accountsd,AppStore;"
    "/usr/lib/libhakios-activation.dylib,mobileactivationd;"
    "/private/bootstrap/lib/libhakios-island.dylib,SpringBoard;"
    "/private/bootstrap/lib/libvayu-preboot.dylib,keybagd,backboardd,SpringBoard;"
    "/private/bootstrap/lib/libwall27.dylib,SpringBoard "
    "vayu_metal27_fix=1 vayu_metal27_shmem=1 vayu_metal27_desc=1 vayu_metal27_stamps=1 "
    "vayu_l3_hyst=1 vayu_fb_native_fix=1 vayu_wled=2 vayu_usb_recover=1 sweetd=1 fb_zero=1 "
    "vayu_mdp=2 cpufreq_touch_boost_fix=1 vayu_bt_loader=2 vayu_bt27=1 vayu_bt=9 vayu_bt_keep=1 "
    "vayu_bt_wait=8 vayu_bt_vsc=2 vayu_bt_lelegacy=1 vayu_bt_dt=1 vayu_battery27=1 "
    "vayu_battery27_pack=1 vayu_haptic27=3 vayu_memfloor=128 vayu_gpu_fair_ms=30 sweetspeed=4 "
    "vayu_preboot=1 metal=4 cpufreq_boot_hold=180 vayu_metal27_client=1 vayu_metal27_planar=1 "
    "cpufreq_touch_boost=1 sweetatpath=1 vayu_fb_contig_default=1 vayu_fb_flip_safe=1 "
    "vayu_calm27=2 vayu_surface_pool=3 cpufreq_busy_floor=1500 cpufreq_wake_boost=1 vayu_island=1 "
    "vayu_replay_enc=1 vayu_replay_dcim_mirror=1 vayu_prefs27=1 vayu_cell27=1 vayu_ir_clk=1 "
    "vayu_ir27=1 vayu_usb_stable=1 vayu_usb_mux=1 vayu_usb_apple_vid=1 vayu_lockdown_f39=1 "
    "vayu_chg_sdp_cap=1 vayu_eyes=1 vayu_airdrop_f38=1 vayu_i27_f43=1 vayu_cell27_data=1 "
    "vayu_torch27=3 vayu_torch_fix=1 vayu_cam27=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 "
    "vayu_cam_pins=1 vayu_bio27=1 vayu_cam_uw=1 vayu_cam_uw_pin=1 vayu_cam27_smmu_free=1 "
    "vayu_cam27_f39=1 vayu_ruca_scoped=2 vayu_mic=1 vayu_call_mic_share=1 vayu_wifi_ap=1 "
    "vayu_sms=2 vayu_sms_real=1 vayu_sdp_below=1 vayu_venus27=2 vayu_venus_pwr=4 vayu_venus_nc=1 "
    "vayu_venus_hfi=1 vayu_venus_vt=2 vayu_venus_memprot=2 vayu_fluency27=1 vayu_wifi_linkloss=1 "
    "vayu_cell27_outdoor=1 vayu_i27_power_save=1";

static const char k_i27_f46[] =
    "xnu=12377 vayu_i27_f38=1 vayu_sleep_safe=1 nbdroot_launchd_merge=1 "
    "bootcpu=7 cpus=7 vayu_smp=1 vayu27=1 vayu_pacemu=1 rd=md0 sapd=2 sapd_buy=1 appleid_compat=1 "
    "cs_enforcement_disable=1 cs_integrity_skip=1 ignition_level=1 launchd_unsecure_cache=1 "
    "vayu_spawnattr=27 vayu_hide_ramdisk=1 vayu_usbnet=3 vayu_usbnet_early_dma=1 usb_handover=1 "
    "usbnet_static=1 usbnet_cmd=1 usbnet_log=1 nbdroot_rw=1 ufs=2 ufsroot=ios27 "
    "vayu_ufs_ramcow=1 vayu_ufs_ramcow_mb=768 nbdroot_dev=ufsroot0 vayu_vsync=2 fb_120=1 "
    "sweetfb_noconsole=1 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 vayu_surface_contig=1 "
    "vayu_gpu_irq=1 vayu_surface_ev27=1 vayu_gpu_perf27=1 touchscreen=1 nvt_qup=1 buttons=1 "
    "vayu_armbl=1 cpufreq=1 cpufreq_vayu=1 cpufreq_gov=1 cpufreq_gov_prop=1 cpufreq_l3=1 "
    "vayu_thermal_hot=80 noidle=1 vayu_sched_scan_fix=1 vayu_apps27_fix=1 vayu_irq_wdog_relax=1 "
    "vayu_irq_tmr_phase=1 vayu_spi=1 bcb_reboot=1 vayu_bcb_reboot27=1 vayu_chg_enable=1 fw_part=1 "
    "vayu_audio27=1 vayu_audio=4 vayu_audio_amp=1 vayu_audio_xnu_tlmm=1 vayu_jack=3 "
    "vayu_jack_pins=1 vayu_sound=5 vayu_sound_keep=1 vayu_modem27=1 vayu_modem_keep=1 "
    "vayu_modem_keep_wifi=1 vayu_rmtfs=2 vayu_radio27=1 vayu_wifi27=1 vayu_net27=1 vayu_wifi=2 "
    "vayu_wifi_qdss=1 vayu_wifi_bdf_name=bd_j20s.bin "
    "vayu_wifi_smp2p=1 vayu_wifi_smmu=1 vayu_wifi_ce=1 vayu_wifi_smmu_ttbrfix=1 "
    "vayu_wifi_ce_addrmask=1 vayu_wifi_htc_lenient=1 vayu_wifi_htc_connect=1 "
    "vayu_wifi_wmi=8 vayu_wifi_mac=1 vayu_wifi_scan=1 vayu_wifi_dhcp=2 vayu_wifi_a80211=2 "
    "vayu_wlan_iokit=1 cpufreq_ui_floor=1 fb_surface_wait_ms=12 "
    "fb_surface_wait_l0=1 fb_off_quiet=1 "
    "sweetinject=/private/bootstrap/lib/libhakios.sb27.dylib,SpringBoard;"
    "/usr/lib/libhakios-mescal-full.dylib,AppStore,appstored,itunesstored,amsaccountsd,akd,accountsd;"
    "/usr/lib/libhakios-store.dylib,AppStore,appstored;"
    "/usr/lib/libhakios-fairplay.dylib,fairplayd.H2;"
    "/usr/lib/libhakios-appleid.dylib,akd,accountsd,AppStore;"
    "/usr/lib/libhakios-activation.dylib,mobileactivationd;"
    "/private/bootstrap/lib/libhakios-island.dylib,SpringBoard;"
    "/private/bootstrap/lib/libvayu-preboot.dylib,keybagd,backboardd,SpringBoard;"
    "/private/bootstrap/lib/libwall27.dylib,SpringBoard "
    "vayu_metal27_fix=1 vayu_metal27_shmem=1 vayu_metal27_desc=1 vayu_metal27_stamps=1 "
    "vayu_l3_hyst=1 vayu_fb_native_fix=1 vayu_wled=2 vayu_usb_recover=1 sweetd=1 fb_zero=1 "
    "vayu_mdp=2 cpufreq_touch_boost_fix=1 vayu_bt_loader=2 vayu_bt27=1 vayu_bt=9 vayu_bt_keep=1 "
    "vayu_bt_wait=8 vayu_bt_vsc=2 vayu_bt_lelegacy=1 vayu_bt_dt=1 vayu_battery27=1 "
    "vayu_battery27_pack=1 vayu_haptic27=3 vayu_memfloor=128 vayu_gpu_fair_ms=30 sweetspeed=4 "
    "vayu_preboot=1 metal=4 cpufreq_boot_hold=180 vayu_metal27_client=1 vayu_metal27_planar=1 "
    "cpufreq_touch_boost=1 sweetatpath=1 vayu_fb_contig_default=1 vayu_fb_flip_safe=1 "
    "vayu_calm27=2 vayu_surface_pool=3 cpufreq_busy_floor=1500 cpufreq_wake_boost=1 vayu_island=1 "
    "vayu_replay_enc=1 vayu_prefs27=1 vayu_cell27=1 vayu_ir_clk=1 "
    "vayu_ir27=1 vayu_usb_stable=1 vayu_usb_mux=1 vayu_usb_apple_vid=1 vayu_lockdown_f39=1 "
    "vayu_chg_sdp_cap=1 vayu_eyes=1 vayu_airdrop_f38=1 vayu_i27_f43=1 vayu_cell27_data=1 "
    "vayu_torch27=3 vayu_torch_fix=1 vayu_cam27=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 "
    "vayu_cam_pins=1 vayu_bio27=1 vayu_cam_uw=1 vayu_cam_uw_pin=1 vayu_cam27_smmu_free=1 "
    "vayu_cam27_f39=1 vayu_ruca_scoped=2 vayu_mic=1 vayu_call_mic_share=1 vayu_wifi_ap=1 "
    "vayu_sms=2 vayu_sms_real=1 vayu_sdp_below=1 vayu_venus27=2 vayu_venus_pwr=4 vayu_venus_nc=1 "
    "vayu_venus_hfi=1 vayu_venus_vt=2 vayu_venus_memprot=2 vayu_fluency27=1 vayu_wifi_linkloss=1 "
    "vayu_cell27_outdoor=1 vayu_i27_power_save=1 vayu_fp_bio_ta=1 vayu_fp_f45=1";

static const char k_mac13_f45[] =
    "bootcpu=7 cpus=8 vtimer_intid=19 fb_threads=6 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 "
    "battery=1 cpufreq=1 cpufreq_vayu=1 vayu_wled=2 usb_handover=1 usbnet_static=1 usbnet_cmd=1 "
    "usbnet_log=1 fb_crop=1 fb_120=1 fb_fit=1 fb_early=1 vayu_ddr=1 msgbuf=1048576 rd=md0 "
    "debug=0x8 macos_abi=1 macos_es=1 apfs_isc=md0:1 applog=2 usertrap=1 macos_gpu=1 "
    "macos_hid_params=1 macos_accel_device=1 "
    "macos_metal_clients=WindowServer,Dock,VTDecoderXPCService,Finder,SystemUIServer,loginwindow,"
    "ControlCenter,Safari,com.apple.WebKit.WebContent,com.apple.WebKit.WebContent.Safari,"
    "com.apple.WebKit.GPU,SecurityAgent,iconservicesagent stop_deadline=10 epoch=1795397787 "
    "metal_formats=1 metal_fps=1 fb_swap_stats=8 macos_profile=aqua-final buttons=1 qtn_proc=1 "
    "fb_swap_fence_ms=2000 macos_panel_native=1 touchscreen=1 nvt_qup=1 macos_hid=1 "
    "macos_hid_rel=0 macos_hid_shmem=2 nvt_wait_rek=1000 vayu_eyes=1 metal_rt_barrier=1 "
    "macos_display_area=1 metal_cc=255 vayu_emu84=1 ipc_control_port_options=10 macos_audio=1 "
    "vayu_audio=4 vayu_sound=5 vayu_audio_amp=1 vayu_audio_xnu_tlmm=1 vayu_sound_keep=1 "
    "vayu_sound_gain=96 vayu_sound_idle_ms=3000 vayu_audio_ear=1 macos_hid_rot=90 "
    "macos_hid_buttons_publish=1 ufs=2 macos_ufs=1 macos_ufs_cow=1 macos_root=ufs_macos_sys "
    "macos_data=ufs_macos_data macos_safari=1 macos_safari_fix=1 macos_app_compat=1 bcb_reboot=1 "
    "macos_ufs_cow_mb=1024 macos_wifi_native=1 vayu_wifi=2 vayu_chg_enable=1 vayu_chg_ma=900 "
    "macos_touch_ux=1 macos_audio_full=1 macos_bt_hci=2 macos_gpu_hw=1 vayu_hfs_clean_unmount=1 "
    "vayu_jack=3 vayu_jack_pins=1 vayu_jack_xnu_tlmm=1 vayu_mic=1 vayu_audio_swap_lr=2 "
    "vayu_bt_loader=2 vayu_bt=9 vayu_bt_keep=1 vayu_bt_wait=8 vayu_bt_vsc=2 vayu_bt_lelegacy=1 "
    "vayu_bt_randaddr=1 macos_bt_dt=1 fw_part=1 vayu_modem=3 vayu_modem_listen=3600 "
    "vayu_modem_chan=1 vayu_modem_keep_wifi=1 vayu_wifi_smp2p_abort=0 vayu_rmtfs=2 "
    "vayu_wifi_qdss=1 vayu_wifi_bdf=1 vayu_wifi_bdf_name=bd_j20s.bin vayu_wifi_wlan=1 "
    "vayu_wifi_smp2p=1 vayu_wifi_smmu=1 vayu_wifi_ce=1 vayu_wifi_smmu_ttbrfix=1 "
    "vayu_wifi_ce_addrmask=1 vayu_wifi_ce_stock=1 vayu_wifi_htc_lenient=1 vayu_wifi_htc_connect=1 "
    "vayu_wifi_wmi=8 vayu_wifi_mac=1 vayu_wifi_scan=1 vayu_wifi_dhcp=2 vayu_wifi_a80211=2 "
    "vayu_wifi_recover=1 macos_bt_iokit=1 vayu_wifi_ap=1 usbnet_resetfix=1 vayu_usb_idle_ms=5 "
    "cpufreq_gov=1 cpufreq_gov_prop=1 cpufreq_ui_floor=1 cpufreq_idle_tick_ms=500 fb_off_quiet=1 "
    "fb_surface_wait_ms=12 fb_surface_wait_l0=1 vayu_fps_fix2=1 macos_gpu_fast=1 "
    "fb_fps_fix2_nobeat=1 vayu_bt_ble_fix=1 vayu_bt_rx_big=1 vayu_wifi_awdl=1 "
    "macos_bt_addr=02:48:4b:42:54:01 macos_bt_kc=1 vayu_l3_hyst=1 vayu_usb_recover=1 "
    "vayu_wifi_htc_quiet=1 cpufreq_touch_boost_ms=1200 vayu_mac_f38=1 vayu_usb_stable=1 "
    "vayu_usb_unplugged_ms=200 vayu_mac_f39=1 vayu_gpu_idle=1 vayu_mac_airdrop=1 vayu_usb_mux=1 "
    "vayu_usb_apple_vid=1 vayu_mac_trackpad=1 macos_display_fix=1 fb_rf=1 fb_surface_fence_only=1 "
    "vayu_union_eof_fix=1 vayu_mac_f42=1 cpufreq_touch_boost_fix=1 cpufreq_busy_floor=1500 "
    "torch=3 vayu_torch_fix=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 "
    "vayu_cam_idle_fix=1 vayu_mac_cmio=1 macos_gpu_plugin=../../../redwood/lib/HakiosMetal "
    "macos_fb_fetch_null=1 vayu_sdp_below=1 vayu_bt_hb_fix=1 vayu_battery_health=1 "
    "macos_thermal=1 macos_pwr_btn=1 macos_hidpi=1 vayu_mac_trackpad_pinch_keys=1 "
    "macos_btn_chords=1 vayu_wled_level=1600 vayu_cam_pins=1 vayu_cam_uw_pin=1 sweetd=1 vayu_ir=1 "
    "vayu_sdp_icl_lift=1 macos_audio_f44=1 vayu_bt_hb_ms=10000 macos_syskc_init=1";

static const char k_mac13_f46[] =
    "bootcpu=7 cpus=8 vtimer_intid=19 fb_threads=6 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 "
    "battery=1 cpufreq=1 cpufreq_vayu=1 vayu_wled=2 usb_handover=1 usbnet_static=1 usbnet_cmd=1 "
    "usbnet_log=1 fb_crop=1 fb_120=1 fb_fit=1 fb_early=1 vayu_ddr=1 msgbuf=1048576 rd=md0 "
    "macos_abi=1 macos_es=1 apfs_isc=md0:1 applog=2 usertrap=1 macos_gpu=1 "
    "macos_hid_params=1 macos_accel_device=1 "
    "macos_metal_clients=WindowServer,Dock,VTDecoderXPCService,Finder,SystemUIServer,loginwindow,"
    "ControlCenter,Safari,com.apple.WebKit.WebContent,com.apple.WebKit.WebContent.Safari,"
    "com.apple.WebKit.GPU,SecurityAgent,iconservicesagent stop_deadline=10 epoch=1795397787 "
    "metal_formats=1 metal_fps=1 fb_swap_stats=8 macos_profile=aqua-final buttons=1 qtn_proc=1 "
    "fb_swap_fence_ms=2000 macos_panel_native=1 touchscreen=1 nvt_qup=1 macos_hid=1 "
    "macos_hid_rel=0 macos_hid_shmem=2 nvt_wait_rek=1000 vayu_eyes=1 metal_rt_barrier=1 "
    "macos_display_area=1 metal_cc=255 vayu_emu84=1 ipc_control_port_options=10 macos_audio=1 "
    "vayu_audio=4 vayu_sound=5 vayu_audio_amp=1 vayu_audio_xnu_tlmm=1 vayu_sound_keep=1 "
    "vayu_sound_gain=96 vayu_sound_idle_ms=3000 vayu_audio_ear=1 macos_hid_rot=90 "
    "macos_hid_buttons_publish=1 ufs=2 macos_ufs=1 macos_ufs_cow=1 macos_root=ufs_macos_sys "
    "macos_data=ufs_macos_data macos_safari=1 macos_safari_fix=1 macos_app_compat=1 bcb_reboot=1 "
    "macos_ufs_cow_mb=1024 macos_wifi_native=1 vayu_wifi=2 vayu_chg_enable=1 vayu_chg_ma=900 "
    "macos_touch_ux=1 macos_audio_full=1 macos_bt_hci=2 macos_gpu_hw=1 vayu_hfs_clean_unmount=1 "
    "vayu_jack=3 vayu_jack_pins=1 vayu_jack_xnu_tlmm=1 vayu_mic=1 vayu_audio_swap_lr=2 "
    "vayu_bt_loader=2 vayu_bt=9 vayu_bt_keep=1 vayu_bt_wait=8 vayu_bt_vsc=2 vayu_bt_lelegacy=1 "
    "vayu_bt_randaddr=1 macos_bt_dt=1 fw_part=1 vayu_modem=3 vayu_modem_listen=3600 "
    "vayu_modem_chan=1 vayu_modem_keep_wifi=1 vayu_wifi_smp2p_abort=0 vayu_rmtfs=2 "
    "vayu_wifi_qdss=1 vayu_wifi_bdf_name=bd_j20s.bin "
    "vayu_wifi_smp2p=1 vayu_wifi_smmu=1 vayu_wifi_ce=1 vayu_wifi_smmu_ttbrfix=1 "
    "vayu_wifi_ce_addrmask=1 vayu_wifi_htc_lenient=1 vayu_wifi_htc_connect=1 "
    "vayu_wifi_wmi=8 vayu_wifi_mac=1 vayu_wifi_scan=1 vayu_wifi_dhcp=2 vayu_wifi_a80211=2 "
    "macos_bt_iokit=1 vayu_wifi_ap=1 usbnet_resetfix=1 vayu_usb_idle_ms=5 "
    "cpufreq_gov=1 cpufreq_gov_prop=1 cpufreq_ui_floor=1 cpufreq_idle_tick_ms=500 fb_off_quiet=1 "
    "fb_surface_wait_ms=12 fb_surface_wait_l0=1 vayu_fps_fix2=1 macos_gpu_fast=1 "
    "fb_fps_fix2_nobeat=1 vayu_bt_ble_fix=1 vayu_bt_rx_big=1 vayu_wifi_awdl=1 "
    "macos_bt_addr=02:48:4b:42:54:01 macos_bt_kc=1 vayu_l3_hyst=1 vayu_usb_recover=1 "
    "vayu_wifi_htc_quiet=1 cpufreq_touch_boost_ms=1200 vayu_mac_f38=1 vayu_usb_stable=1 "
    "vayu_usb_unplugged_ms=200 vayu_mac_f39=1 vayu_gpu_idle=1 vayu_mac_airdrop=1 vayu_usb_mux=1 "
    "vayu_usb_apple_vid=1 vayu_mac_trackpad=1 macos_display_fix=1 fb_rf=1 fb_surface_fence_only=1 "
    "vayu_union_eof_fix=1 vayu_mac_f42=1 cpufreq_touch_boost_fix=1 cpufreq_busy_floor=1500 "
    "torch=3 vayu_torch_fix=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 "
    "vayu_cam_idle_fix=1 vayu_mac_cmio=1 macos_gpu_plugin=../../../redwood/lib/HakiosMetal "
    "macos_fb_fetch_null=1 vayu_sdp_below=1 vayu_bt_hb_fix=1 vayu_battery_health=1 "
    "macos_thermal=1 macos_pwr_btn=1 macos_hidpi=1 vayu_mac_trackpad_pinch_keys=1 "
    "macos_btn_chords=1 vayu_wled_level=1600 vayu_cam_pins=1 vayu_cam_uw_pin=1 sweetd=1 vayu_ir=1 "
    "vayu_sdp_icl_lift=1 macos_audio_f44=1 vayu_bt_hb_ms=10000 macos_syskc_init=1 "
    "vayu_modem_fw_wait=30 vayu_wifi_persist=1";

static void
test_loader_prefixes_and_f45_vs_f46(void)
{
	struct vayu_f46_cmdline_audit a;
	uint32_t rc;

	/* 1. i16-f45 / i16-f46 daily (identical daily line, Venus opt-in =0) */
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, k_i16_f45, sizeof(k_i16_f45), true, &a);
	CHECK(rc == VAYU_F46_OK, "i16-f46 daily passes 100%");
	CHECK(a.payload_len == 3549U, "i16-f46 payload_len == 3549");
	CHECK(a.loader_prefix_typical == 275U, "i16 typical prefix == 275 B");
	CHECK(a.loader_prefix_worst == 380U, "i16 worst prefix == 380 B");
	CHECK(a.live_len_worst == 3929U, "i16 live worst == 3929 <= 3950");
	CHECK(a.fits_safe_3950_worst && a.fits_hard_4095_worst, "i16 fits safe 3950 & hard 4095");
	CHECK(a.features.usb_stable && a.features.ruca_scoped_mode == 2U, "i16 safety flags");
	CHECK(a.features.fp_f45 && a.features.en2_isolate && !a.features.venus_enabled, "i16 f46 features");

	/* 2. i27-f45 historical audit: catches OVER_SAFE_3950 (3636 + 336 = 3972 > 3950)! */
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I27, k_i27_f45, sizeof(k_i27_f45), true, &a);
	CHECK(rc == VAYU_F46_ERR_OVER_SAFE_3950, "i27-f45 catches worst-case > 3950");
	CHECK(a.payload_len == 3636U, "i27-f45 payload_len == 3636");
	CHECK(a.loader_prefix_typical == 231U, "i27 typical prefix == 231 B");
	CHECK(a.loader_prefix_worst == 336U, "i27 worst prefix == 336 B");
	CHECK(a.live_len_worst == 3972U, "i27-f45 live worst == 3972");
	CHECK(a.fits_hard_4095_worst && !a.fits_safe_3950_worst, "i27-f45 fits 4095 but not 3950");

	/* 3. i27-f46 cleaned (-124 B) + Touch ID (vayu_fp_bio_ta=1 vayu_fp_f45=1, +31 B): strictly <= 3950! */
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I27, k_i27_f46, sizeof(k_i27_f46), true, &a);
	CHECK(rc == VAYU_F46_OK, "i27-f46 passes 100% with zero errors");
	CHECK(a.payload_len == 3543U, "i27-f46 payload_len == 3543");
	CHECK(a.live_len_worst == 3879U, "i27-f46 live worst == 3879 <= 3950");
	CHECK(a.features.fp_bio_ta && a.features.fp_f45 && a.features.ruca_scoped_mode == 2U, "i27-f46 TouchID + RUCA");
	CHECK(a.features.venus_enabled && a.features.venus_pwr == 4U && a.features.fluency27, "i27-f46 Venus+Fluency");

	/* 4. mac13-f45 historical audit: catches OVER_SAFE_3950 under real +565 B ufs_macos_* prefix! */
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_MAC13, k_mac13_f45, sizeof(k_mac13_f45), true, &a);
	CHECK(rc == VAYU_F46_ERR_OVER_SAFE_3950, "mac13-f45 catches real +565 B prefix > 3950");
	CHECK(a.payload_len == 3416U, "mac13-f45 payload_len == 3416");
	CHECK(a.loader_prefix_typical == 460U, "mac13 typical prefix == 460 B");
	CHECK(a.loader_prefix_worst == 565U, "mac13 worst prefix == 565 B");
	CHECK(a.live_len_worst == 3981U, "mac13-f45 live worst == 3981");

	/* 5. mac13-f46 cleaned (-84 B) + vayu_modem_fw_wait=30 vayu_wifi_persist=1 (+42 B): strictly <= 3950! */
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_MAC13, k_mac13_f46, sizeof(k_mac13_f46), true, &a);
	CHECK(rc == VAYU_F46_OK, "mac13-f46 passes 100% even under worst-case +565 B prefix");
	CHECK(a.payload_len == 3374U, "mac13-f46 payload_len == 3374");
	CHECK(a.live_len_typical == 3834U, "mac13-f46 live typical == 3834");
	CHECK(a.live_len_worst == 3939U, "mac13-f46 live worst == 3939 <= 3950");
	CHECK(a.features.wifi_persist && a.features.usb_stable && !a.features.venus_enabled, "mac13-f46 features");
}

static void
test_slot_and_header_guards(void)
{
	struct vayu_f46_slot_report sr;
	uint8_t blk[512];
	uint8_t ahdr[2048];
	uint32_t rc;

	/* macOS slot exact boundary: 16,382 payload blks = 16,383 total blks -> last LBA 3,686,398 < 3,686,399 */
	build_valid_hkboot(blk, VAYU_F46_OS_MAC13, 16382U * 4096U, "macOS 13.4 (f46)", "macos", VAYU_F46_HKBOOT_FLAG_MACOS_UFS);
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 16383ULL * 4096ULL, VAYU_F46_OS_MAC13, &sr);
	CHECK(rc == VAYU_F46_OK, "mac13 max safe slot (16382 payload blks) PASS");
	CHECK(sr.last_lba_inclusive == 3686398ULL, "mac13 max safe last_lba == 3686398");

	/* macOS slot +1 block -> COLLIDES with HKLAYOUT @ 3,686,399 -> MUST FAIL! */
	build_valid_hkboot(blk, VAYU_F46_OS_MAC13, 16383U * 4096U, "macOS 13.4 (bad)", "macos", VAYU_F46_HKBOOT_FLAG_MACOS_UFS);
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 16384ULL * 4096ULL, VAYU_F46_OS_MAC13, &sr);
	CHECK((rc & VAYU_F46_ERR_SLOT_OVERFLOW) != 0U, "mac13 16383 payload blks -> SLOT_OVERFLOW");
	CHECK((rc & VAYU_F46_ERR_LAYOUT_COLLISION) != 0U, "mac13 16383 payload blks -> LAYOUT_COLLISION @ 3686399");

	/* iOS 27 slot exact boundary: 16,383 payload blks = 16,384 total blks (64 MiB) -> PASS */
	build_valid_hkboot(blk, VAYU_F46_OS_I27, 16383U * 4096U, "iOS 27 (f46)", "ios27", VAYU_F46_HKBOOT_FLAG_XNU12377);
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 16384ULL * 4096ULL, VAYU_F46_OS_I27, &sr);
	CHECK(rc == VAYU_F46_OK, "i27 max safe slot (16383 payload blks) PASS");
	CHECK(sr.last_lba_inclusive == 6291455ULL, "i27 max safe last_lba == 6291455");

	/* iOS 27 slot +1 block -> SLOT_OVERFLOW */
	build_valid_hkboot(blk, VAYU_F46_OS_I27, 16384U * 4096U, "iOS 27 (bad)", "ios27", VAYU_F46_HKBOOT_FLAG_XNU12377);
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 16385ULL * 4096ULL, VAYU_F46_OS_I27, &sr);
	CHECK((rc & VAYU_F46_ERR_SLOT_OVERFLOW) != 0U, "i27 16384 payload blks -> SLOT_OVERFLOW");

	/* Corrupted CRC-32, wrong part_name, wrong flags, bad magic */
	build_valid_hkboot(blk, VAYU_F46_OS_I27, 52449048U, "iOS 27 (f46)", "ios27", VAYU_F46_HKBOOT_FLAG_XNU12377);
	blk[70] ^= 0x01U; /* flip label bit without recomputing CRC */
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 12806ULL * 4096ULL, VAYU_F46_OS_I27, &sr);
	CHECK((rc & VAYU_F46_ERR_BAD_CRC32) != 0U, "HKBOOT01 bitflip caught by CRC-32");

	build_valid_hkboot(blk, VAYU_F46_OS_I27, 52449048U, "iOS 27 (f46)", "macos", VAYU_F46_HKBOOT_FLAG_XNU12377);
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 12806ULL * 4096ULL, VAYU_F46_OS_I27, &sr);
	CHECK((rc & VAYU_F46_ERR_BAD_PART_NAME) != 0U, "HKBOOT01 wrong part_name caught");

	build_valid_hkboot(blk, VAYU_F46_OS_I27, 52449048U, "iOS 27 (f46)", "ios27", VAYU_F46_HKBOOT_FLAG_MACOS_UFS);
	rc = vayu_f46_verify_hkboot_header(blk, sizeof(blk), 12806ULL * 4096ULL, VAYU_F46_OS_I27, &sr);
	CHECK((rc & VAYU_F46_ERR_CROSS_OS_CONTAM) != 0U, "HKBOOT01 cross-OS flag caught");

	/* ANDROID! boot image checks */
	build_valid_android(ahdr, 27518976U, 2048U, 1U);
	CHECK(vayu_f46_verify_android_header(ahdr, sizeof(ahdr), 27523072ULL) == VAYU_F46_OK, "ANDROID! valid i16 PASS");
	CHECK(vayu_f46_verify_android_header(ahdr, sizeof(ahdr), 134217728ULL) == VAYU_F46_OK, "ANDROID! 128 MiB exact PASS");
	CHECK((vayu_f46_verify_android_header(ahdr, sizeof(ahdr), 134217728ULL + 2048ULL) & VAYU_F46_ERR_SLOT_OVERFLOW) != 0U,
	      "ANDROID! > 128 MiB -> SLOT_OVERFLOW");
	CHECK((vayu_f46_verify_android_header(ahdr, sizeof(ahdr), 27523073ULL) & VAYU_F46_ERR_BAD_SIZE_ALIGN) != 0U,
	      "ANDROID! unaligned size -> BAD_SIZE_ALIGN");

	/* Non-empty Android header cmdline -> rejected (xnuloader ignores header cmdline!) */
	memcpy(ahdr + 64, "vayu_fp_f45=1", 13);
	CHECK((vayu_f46_verify_android_header(ahdr, sizeof(ahdr), 27523072ULL) & VAYU_F46_ERR_ANDROID_HDR_CMDLINE) != 0U,
	      "ANDROID! non-empty header cmdline rejected");
}

static void
test_safety_and_hygiene_gates(void)
{
	struct vayu_f46_cmdline_audit a;
	uint32_t rc;

	/* 1. Missing vayu_usb_stable=1 */
	static const char no_usb[] = "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_ruca_scoped=2";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, no_usb, sizeof(no_usb), true, &a);
	CHECK((rc & VAYU_F46_ERR_MISSING_USB_STABLE) != 0U, "missing vayu_usb_stable=1 caught");

	/* 2. Strict RUCA mode=2 required on BOTH iOSes; mode=1 or missing REJECTED */
	static const char bad_ruca1[] = "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=1";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, bad_ruca1, sizeof(bad_ruca1), true, &a);
	CHECK((rc & VAYU_F46_ERR_BAD_RUCA_POLICY) != 0U, "i16 vayu_ruca_scoped=1 rejected");

	static const char no_ruca27[] = "xnu=12377 vayu27=1 ufsroot=ios27 cpus=7 vayu_usb_stable=1";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I27, no_ruca27, sizeof(no_ruca27), true, &a);
	CHECK((rc & VAYU_F46_ERR_BAD_RUCA_POLICY) != 0U, "i27 missing vayu_ruca_scoped=2 rejected");

	/* 3. Duplicate key */
	static const char dup_key[] = "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 vayu_fp_f45=1 vayu_fp_f45=0";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, dup_key, sizeof(dup_key), true, &a);
	CHECK((rc & VAYU_F46_ERR_DUPLICATE_KEY) != 0U, "duplicate key caught");

	/* 4. Cross-OS contamination */
	static const char cross_os[] = "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 macos_ufs=1";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, cross_os, sizeof(cross_os), true, &a);
	CHECK((rc & VAYU_F46_ERR_CROSS_OS_CONTAM) != 0U, "cross-OS macos_ufs=1 in i16 caught");

	/* 5. Zero NUL truncation */
	static const char no_nul[20] = "ufs=2 vayu_usb=12345";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, no_nul, sizeof(no_nul), true, &a);
	CHECK((rc & VAYU_F46_ERR_NUL_TRUNCATED) != 0U, "missing NUL terminator caught");

	/* 6. Forbidden gamepad token rejected */
	static const char bad_gp[] = "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 vayu_dualsense=1";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, bad_gp, sizeof(bad_gp), true, &a);
	CHECK((rc & VAYU_F46_ERR_FORBIDDEN_GAMEPAD) != 0U, "forbidden gamepad flag rejected");

	/* 7. Secret leak tests (synthetic dummy values ONLY!) */
	static const char leak_pmk[] =
	    "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 "
	    "k=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, leak_pmk, sizeof(leak_pmk), true, &a);
	CHECK((rc & VAYU_F46_ERR_SECRET_LEAK) != 0U, "64-hex PMK leak rejected");

	static const char leak_key[] =
	    "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 wifi_psk=synthetic";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, leak_key, sizeof(leak_key), true, &a);
	CHECK((rc & VAYU_F46_ERR_SECRET_LEAK) != 0U, "wifi_psk= leak rejected");

	static const char leak_tok[] =
	    "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 x=glpat-00000000000000000000";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, leak_tok, sizeof(leak_tok), true, &a);
	CHECK((rc & VAYU_F46_ERR_SECRET_LEAK) != 0U, "glpat- token leak rejected");

	static const char leak_phone[] =
	    "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 num=+79000000000";
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, leak_phone, sizeof(leak_phone), true, &a);
	CHECK((rc & VAYU_F46_ERR_SECRET_LEAK) != 0U, "phone number leak rejected");

	/* 8. Hard 4095 overflow test */
	char huge[4096];
	memset(huge, 'a', 3900);
	memcpy(huge, "ufs=2 root_apfs=ufs_darwin cpus=8 vayu_usb_stable=1 vayu_ruca_scoped=2 pad=", 75);
	huge[3900] = '\0';
	rc = vayu_f46_audit_cmdline(VAYU_F46_OS_I16, huge, sizeof(huge), true, &a);
	CHECK((rc & VAYU_F46_ERR_OVER_HARD_4095) != 0U, "hard > 4095 overflow rejected");

	/* 9. Default-OFF & explicit =0 feature resolution */
	struct vayu_f46_feature_flags ff = vayu_f46_resolve_features(VAYU_F46_OS_MAC13, "macos_ufs=1");
	CHECK(!ff.wifi_persist && !ff.venus_enabled && !ff.fp_bio_ta && !ff.fp_f45, "all f46 features default OFF");

	ff = vayu_f46_resolve_features(VAYU_F46_OS_MAC13, "macos_ufs=1 vayu_wifi_persist=0 vayu_venus=0");
	CHECK(!ff.wifi_persist && !ff.venus_enabled, "explicit =0 stays OFF");
}

int
main(void)
{
	test_loader_prefixes_and_f45_vs_f46();
	test_slot_and_header_guards();
	test_safety_and_hygiene_gates();
	printf("[test_f46_12] checks=%u fails=%u\n", g_pass, g_fail);
	return (g_fail == 0U) ? 0 : 1;
}
