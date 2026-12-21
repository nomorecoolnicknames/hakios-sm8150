#!/usr/bin/env python3
"""test_f44_08_pack.py — Automated unit tests for F44-08 macOS 13.4 packer & shader harvester.

Covers:
  1. `mac13_f44_cmdline.txt` length (<= 3950 B with +355 loader margin), zero duplicates,
     exact required F44 flags, updated `macos_metal_clients`, removed imbalanced audio DVC
     flags, zero forbidden gamepad tokens, zero secrets.
  2. `pack_mac13_f44.py` cmdline builder/validator guards, `--max-payload-blocks 16382`
     HKBOOT/HKLAYOUT off-by-one safety guard, `mkapfs.py -z --plain fw` invocation,
     4 MiB `apfs_isc` tail preservation check, and `resident` staging layout + shader guard.
  3. `harvest_mac13_f44_cache.py` `sweetd` `ls`/`sha256` parsers, path-traversal blocking,
     end-to-end mocked `eyes.sweet()` harvest with SHA-256 & magic validation, cache-build
     filtering, `eyes.py` loader smoke test, and corruption/failure modes.
"""

import hashlib
import json
import os
import re
import stat
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import harvest_mac13_f44_cache as hmc
import pack_mac13_f44 as pmf

# Base mac13_f43_cmdline.txt snapshot (verified from build:/mnt/rb3/hakios-spill/f43-work/...)
SAMPLE_F43_CMDLINE = (
    "bootcpu=7 cpus=8 vtimer_intid=19 fb_threads=6 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 "
    "battery=1 cpufreq=1 cpufreq_vayu=1 vayu_wled=2 usb_handover=1 usbnet_static=1 "
    "usbnet_cmd=1 usbnet_log=1 fb_crop=1 fb_120=1 fb_fit=1 fb_early=1 vayu_ddr=1 "
    "msgbuf=1048576 rd=md0 debug=0x8 macos_abi=1 macos_es=1 apfs_isc=md0:1 applog=2 "
    "usertrap=1 exception_log_max_pid=99999 macos_gpu=1 macos_hid_params=1 "
    "macos_accel_device=1 "
    "macos_metal_clients=WindowServer,Dock,VTDecoderXPCService,Finder,SystemUIServer,"
    "loginwindow,ControlCenter,macos_wintest,Safari,com.apple.WebKit.WebContent,"
    "com.apple.WebKit.WebContent.Safari,com.apple.WebKit.GPU "
    "stop_deadline=10 epoch=1795397787 metal_formats=1 metal_fps=1 fb_swap_stats=8 "
    "macos_profile=aqua-final buttons=1 qtn_proc=1 fb_swap_fence_ms=2000 surftrace_of=Dock "
    "vayu_fbthumb=60 vayu_fbthumb_delay=120 macos_panel_native=1 touchscreen=1 nvt_qup=1 "
    "macos_hid=1 macos_hid_rel=0 macos_hid_shmem=2 nvt_wait_rek=1000 vayu_eyes=1 "
    "metal_rt_barrier=1 macos_display_area=1 metal_cc=220 vayu_emu84=1 "
    "ipc_control_port_options=10 macos_audio=1 macos_audio_test=1 macos_audio_login=1 "
    "macos_audio_diag=1 vayu_audio_mi2s=1 vayu_audio=4 vayu_sound=5 vayu_audio_amp=1 "
    "vayu_audio_xnu_tlmm=1 vayu_sound_keep=1 vayu_audio_dvc=52 vayu_audio_dvc_max=52 "
    "vayu_sound_gain=96 vayu_sound_idle_ms=3000 vayu_audio_ear=1 vayu_audio_ear_dvc=46 "
    "macos_hid_rot=270 macos_hid_buttons_publish=1 macos_task_policy_diag=1 "
    "macos_task_policy=1 ufs=2 macos_ufs=1 macos_ufs_cow=1 macos_root=ufs_macos_sys "
    "macos_data=ufs_macos_data macos_safari=1 macos_safari_fix=1 macos_app_compat=1 "
    "bcb_reboot=1 macos_ufs_cow_mb=1024 macos_wifi_native=1 vayu_wifi=2 vayu_chg_enable=1 "
    "vayu_chg_ma=900 macos_touch_ux=1 macos_audio_full=1 macos_bt_hci=2 macos_gpu_hw=1 "
    "vayu_hfs_clean_unmount=1 vayu_jack=3 vayu_jack_pins=1 vayu_jack_xnu_tlmm=1 vayu_mic=1 "
    "vayu_audio_swap_lr=2 vayu_bt_loader=2 vayu_bt=9 vayu_bt_keep=1 vayu_bt_wait=8 "
    "vayu_bt_vsc=2 vayu_bt_lelegacy=1 vayu_bt_randaddr=1 macos_bt_dt=1 fw_part=1 "
    "vayu_modem=3 vayu_modem_listen=3600 vayu_modem_chan=1 vayu_modem_keep_wifi=1 "
    "vayu_modem_fw_wait=30 vayu_wifi_smp2p_abort=0 vayu_rmtfs=2 vayu_wifi_qdss=1 "
    "vayu_wifi_bdf=1 vayu_wifi_bdf_name=bd_j20s.bin vayu_wifi_hostcap_bits=0x2 "
    "vayu_wifi_wlan=1 vayu_wifi_smp2p=1 vayu_wifi_smmu=1 vayu_wifi_ce=1 "
    "vayu_wifi_smmu_ttbrfix=1 vayu_wifi_ce_addrmask=1 vayu_wifi_ce_stock=1 "
    "vayu_wifi_htc_lenient=1 vayu_wifi_htc_connect=1 vayu_wifi_wmi=8 vayu_wifi_mac=1 "
    "vayu_wifi_scan=1 vayu_wifi_dhcp=2 vayu_wifi_a80211=2 vayu_wifi_recover=1 "
    "macos_bt_iokit=1 vayu_wifi_ap=1 usbnet_resetfix=1 vayu_usb_idle_ms=5 cpufreq_gov=1 "
    "cpufreq_gov_prop=1 cpufreq_ui_floor=1 cpufreq_idle_tick_ms=500 fb_off_quiet=1 "
    "fb_surface_wait_ms=12 fb_surface_wait_l0=1 vayu_fps_fix2=1 macos_gpu_fast=1 "
    "fb_fps_fix2_nobeat=1 vayu_bt_ble_fix=1 vayu_bt_rx_big=1 vayu_wifi_awdl=1 "
    "macos_bt_addr=02:48:4b:42:54:01 macos_bt_kc=1 vayu_l3_hyst=1 vayu_usb_recover=1 "
    "vayu_wifi_htc_quiet=1 cpufreq_touch_boost_ms=1200 vayu_mac_f38=1 cpu_suspend=2 "
    "vayu_usb_stable=1 vayu_usb_unplugged_ms=200 vayu_mac_f39=1 vayu_gpu_idle=1 "
    "vayu_mac_airdrop=1 vayu_usb_mux=1 vayu_usb_apple_vid=1 vayu_mac_trackpad=1 "
    "macos_display_fix=1 fb_rf=1 fb_surface_fence_only=1 vayu_union_eof_fix=1 "
    "vayu_mac_f42=1 cpufreq_touch_boost_fix=1 cpufreq_busy_floor=1500"
)


def _read_text(path, encoding="utf-8"):
    with open(path, "r", encoding=encoding) as f:
        return f.read()


def _read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


def _write_bytes(path, data):
    with open(path, "wb") as f:
        f.write(data)


class TestCmdline(unittest.TestCase):
    def test_checked_in_cmdline_matches_builder_and_validates(self):
        path = os.path.join(HERE, "mac13_f44_cmdline.txt")
        self.assertTrue(os.path.isfile(path))
        actual = _read_text(path, encoding="ascii").strip()
        built = pmf.build_f44_cmdline(SAMPLE_F43_CMDLINE)
        self.assertEqual(actual, built)

        info = pmf.validate_f44_cmdline(actual)
        self.assertLessEqual(info["with_margin"], 3950)
        self.assertLess(info["with_margin"], 4095)
        self.assertGreater(info["margin_to_safe"], 0)

    def test_required_flags_and_removals(self):
        path = os.path.join(HERE, "mac13_f44_cmdline.txt")
        words = _read_text(path, encoding="ascii").strip().split()
        keys = [w.split("=", 1)[0] for w in words]
        self.assertEqual(len(keys), len(set(keys)), "duplicate keys found in cmdline")

        kv = {w.split("=", 1)[0]: w for w in words}
        for req in pmf.F44_REQUIRED_ARGS:
            rk = req.split("=", 1)[0]
            self.assertEqual(kv.get(rk), req)

        # Imbalanced audio DVC caps removed so macos_audio_full=1 uses balanced 55/52
        self.assertNotIn("vayu_audio_dvc", kv)
        self.assertNotIn("vayu_audio_ear_dvc", kv)
        self.assertNotIn("vayu_audio_dvc_max", kv)
        self.assertEqual(kv.get("macos_audio_full"), "macos_audio_full=1")
        # Rotation updated from 270 -> 90
        self.assertEqual(kv.get("macos_hid_rot"), "macos_hid_rot=90")
        # Metal clients updated
        clients = kv["macos_metal_clients"].split("=", 1)[1].split(",")
        self.assertIn("SecurityAgent", clients)
        self.assertIn("iconservicesagent", clients)
        self.assertIn("WindowServer", clients)
        self.assertEqual(len(clients), len(set(clients)))

    def test_cmdline_guards_reject_overflow_dups_forbidden_and_secrets(self):
        good = pmf.build_f44_cmdline(SAMPLE_F43_CMDLINE)
        with self.assertRaises(pmf.PackError):
            pmf.validate_f44_cmdline(good + " " + "x=1 " * 200)
        with self.assertRaises(pmf.PackError):
            pmf.validate_f44_cmdline(good + " sweetd=1")
        with self.assertRaises(pmf.PackError):
            pmf.validate_f44_cmdline(good + " dualsense=1")
        with self.assertRaises(pmf.PackError):
            pmf.validate_f44_cmdline(good + " wifi_psk=dummy")
        with self.assertRaises(pmf.PackError):
            pmf.validate_f44_cmdline(good + " vayu_audio_dvc=52")

    def test_no_dualsense_or_secrets_in_deliverables(self):
        forbidden = re.compile(r"dualsense|dualshock|054c:0ce6|wifi_pmk=|iccid=|imsi=", re.IGNORECASE)
        for fname in ("mac13_f44_cmdline.txt", "pack_mac13_f44.py", "harvest_mac13_f44_cache.py"):
            content = _read_text(os.path.join(HERE, fname))
            if fname == "pack_mac13_f44.py":
                content = "\n".join(
                    line for line in content.splitlines()
                    if "re.compile(" not in line
                )
            self.assertIsNone(forbidden.search(content), f"forbidden match in {fname}")


class TestSlotAndApfsGuards(unittest.TestCase):
    def test_slot_max_payload_blocks_16382_prevents_hklayout_collision(self):
        self.assertEqual(pmf.HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS, 16382)
        self.assertEqual(pmf.HKBOOT_SLOT_MACOS_LBA + 1 + 16382, pmf.HKLAYOUT_LBA)

        # Typical f43 size (14573 payload blocks -> 14574 total blocks) passes
        ok = pmf.validate_slot_bounds(14574 * 4096, payload_blocks=14573)
        self.assertEqual(ok["payload_blocks"], 14573)
        self.assertEqual(ok["free_payload_blocks"], 1809)
        self.assertLess(ok["last_lba"], pmf.HKLAYOUT_LBA)

        # Exact max (16382 payload blocks -> 16383 total blocks) ends at LBA 3686398 (< 3686399)
        edge = pmf.validate_slot_bounds(16383 * 4096, payload_blocks=16382)
        self.assertEqual(edge["last_lba"], 3686398)
        self.assertEqual(edge["free_payload_blocks"], 0)

        # Off-by-one from pack_mac13_f43.py (16383 payload blocks) MUST FAIL!
        with self.assertRaises(pmf.PackError):
            pmf.validate_slot_bounds(16384 * 4096, payload_blocks=16383)
        with self.assertRaises(pmf.PackError):
            pmf.validate_slot_bounds(16383 * 4096 + 1)
        with self.assertRaises(pmf.PackError):
            pmf.validate_slot_bounds(4096)

    def test_mkboot_slot_verify_cmd_enforces_16382(self):
        cmd = pmf.mkboot_slot_verify_cmd("/tmp/mkboot_slot.py", "/tmp/macos.slot")
        self.assertIn("--part-name", cmd)
        self.assertIn("macos", cmd)
        idx = cmd.index("--max-payload-blocks")
        self.assertEqual(cmd[idx + 1], "16382")

    def test_mkapfs_cmd_uses_z_plain_fw(self):
        cmd = pmf.build_mkapfs_cmd("/tmp/mkapfs.py", "Boot", "/tmp/tree", "/tmp/manifest", "/tmp/out.apfs")
        self.assertIn("-z", cmd)
        idx = cmd.index("--plain")
        self.assertEqual(cmd[idx + 1], "fw")
        self.assertIn("Boot=/tmp/tree,manifest=/tmp/manifest", cmd)

    def test_apfs_isc_tail_validation(self):
        good_tail = bytearray(4 * 1024 * 1024)
        good_tail[32:36] = b"NXSB"
        self.assertTrue(pmf.validate_apfs_isc_tail(bytes(good_tail)))

        with self.assertRaises(pmf.PackError):
            pmf.validate_apfs_isc_tail(bytes(good_tail[:-4096]))
        bad_magic = bytearray(4 * 1024 * 1024)
        with self.assertRaises(pmf.PackError):
            pmf.validate_apfs_isc_tail(bytes(bad_magic))

    def test_stage_resident_overlay_layout_and_shader_validation(self):
        with tempfile.TemporaryDirectory() as tmp:
            metal_b = os.path.join(tmp, "in", "HakiosMetal.bundle")
            os.makedirs(os.path.join(metal_b, "Contents", "MacOS"))
            _write_bytes(os.path.join(metal_b, "Contents", "Info.plist"), b"<plist/>")
            _write_bytes(os.path.join(metal_b, "Contents", "MacOS", "HakiosMetal"), b"\xcf\xfa\xed\xfe" + b"\x00" * 64)

            cam_p = os.path.join(tmp, "in", "HakiosCamera.plugin")
            os.makedirs(os.path.join(cam_p, "Contents", "MacOS"))
            _write_bytes(os.path.join(cam_p, "Contents", "Info.plist"), b"<plist/>")
            _write_bytes(os.path.join(cam_p, "Contents", "MacOS", "HakiosCamera"), b"\xcf\xfa\xed\xfe" + b"\x00" * 32)

            bins = {}
            for bname in ("sweetd", "mac13_cam_photo", "vayu-wifi-up"):
                bp = os.path.join(tmp, "in", bname)
                _write_bytes(bp, b"\xcf\xfa\xed\xfe" + b"\x00" * 32)
                bins[bname] = bp

            fw_tabs = {}
            for tname in pmf.CAMERA_TAB_FILES:
                tp = os.path.join(tmp, "in", tname)
                _write_bytes(tp, b"VYCTAB01" + b"\x01" * 16)
                fw_tabs[tname] = tp

            sweetd_pl = os.path.join(tmp, "in", "com.hakios.sweetd.plist")
            wifi_pl = os.path.join(tmp, "in", "com.hakios.wifi-native.plist")
            _write_bytes(sweetd_pl, b"<plist/>")
            _write_bytes(wifi_pl, b"<plist/>")

            cache_in = os.path.join(tmp, "in", "cache")
            os.makedirs(cache_in)
            _write_bytes(os.path.join(cache_in, "1f6f31ed14d979eb6889ce44_a.stage"), b"HMCS" + b"\xAA" * 64)
            _write_bytes(os.path.join(cache_in, "1f6f31ed14d979eb6889ce44_b.kernel"), b"HMCK" + b"\xBB" * 64)
            _write_bytes(os.path.join(cache_in, "manifest.json"), b"{}")  # ignored cleanly

            stage_out = os.path.join(tmp, "stage")
            summary = pmf.stage_resident_overlay(
                stage_out,
                metal_bundle=metal_b,
                sweetd_bin=bins["sweetd"],
                cam_photo_bin=bins["mac13_cam_photo"],
                wifi_up_bin=bins["vayu-wifi-up"],
                fw_tabs=fw_tabs,
                camera_plugin=cam_p,
                sweetd_plist=sweetd_pl,
                wifi_plist=wifi_pl,
                shader_cache_dir=cache_in,
                expected_cache_build="1f6f31ed14d979eb6889ce44",
            )
            self.assertEqual(summary["shaders"], 2)
            self.assertEqual(len(summary["fw_tabs"]), 3)

            expected_files = [
                ("redwood/lib/HakiosMetal.bundle/Contents/MacOS/HakiosMetal", 0o755),
                ("redwood/lib/HakiosMetal.bundle/Contents/Info.plist", 0o644),
                ("redwood/bin/sweetd", 0o755),
                ("redwood/bin/mac13_cam_photo", 0o755),
                ("redwood/bin/vayu-wifi-up", 0o755),
                ("fw/camera-imx582.tab", 0o644),
                ("fw/camera-s5k3t2.tab", 0o644),
                ("fw/camera-ov8856.tab", 0o644),
                ("redwood/share/HakiosCamera.plugin/Contents/MacOS/HakiosCamera", 0o755),
                ("redwood/share/macos-jobs/com.hakios.sweetd.plist", 0o644),
                ("redwood/share/macos-jobs/com.hakios.wifi-native.plist", 0o644),
                ("share/macos-jobs/sweetd/LaunchDaemons/com.hakios.sweetd.plist", 0o644),
                ("share/macos-jobs/wifi/LaunchDaemons/com.hakios.wifi-native.plist", 0o644),
                ("redwood/share/hakios-metal-cache/1f6f31ed14d979eb6889ce44_a.stage", 0o644),
                ("redwood/share/hakios-metal-cache/1f6f31ed14d979eb6889ce44_b.kernel", 0o644),
            ]
            for rel, want_mode in expected_files:
                fp = os.path.join(stage_out, rel)
                self.assertTrue(os.path.isfile(fp), f"missing staged file {rel}")
                self.assertEqual(stat.S_IMODE(os.lstat(fp).st_mode), want_mode, f"bad mode on {rel}")
            self.assertFalse(os.path.exists(os.path.join(stage_out, "redwood/share/hakios-metal-cache/manifest.json")))

            # Bad shader magic MUST fail
            _write_bytes(os.path.join(cache_in, "1f6f31ed14d979eb6889ce44_bad.stage"), b"NOPE1234")
            with self.assertRaises(pmf.PackError):
                pmf.stage_resident_overlay(
                    os.path.join(tmp, "stage_bad"),
                    metal_bundle=metal_b,
                    sweetd_bin=bins["sweetd"],
                    cam_photo_bin=bins["mac13_cam_photo"],
                    wifi_up_bin=bins["vayu-wifi-up"],
                    fw_tabs=fw_tabs,
                    camera_plugin=cam_p,
                    sweetd_plist=sweetd_pl,
                    wifi_plist=wifi_pl,
                    shader_cache_dir=cache_in,
                )


class TestShaderHarvester(unittest.TestCase):
    def test_load_eyes_module_finds_sweet_callable(self):
        mod = hmc.load_eyes_module()
        self.assertTrue(callable(getattr(mod, "sweet", None)))

    def test_parse_sweetd_ls_filters_regular_shaders_and_blocks_traversal(self):
        sample = "\n".join([
            "040755     0     0        128 .",
            "040755     0     0        128 ..",
            "040755     0     0         64 subdir.stage",
            "120755     0     0         18 link.stage -> /etc/passwd",
            "100644    88     0       4096 1f6f_shader1.stage",
            "100644    88     0       2048 1f6f_compute1.kernel",
            "100644    88     0        512 1f6f_shader1.stage.tmp",
            "100644    88     0        128 notes.txt",
            "100644    88     0        128 ../escape.stage",
        ])
        entries = hmc.parse_sweetd_ls(sample)
        self.assertEqual(
            [(e["name"], e["size"]) for e in entries],
            [("1f6f_shader1.stage", 4096), ("1f6f_compute1.kernel", 2048)],
        )

    def test_parse_sweetd_sha256(self):
        h = "a" * 64
        digest, size = hmc.parse_sweetd_sha256(f"{h}  12345 /private/var/db/hakios-metal-cache/x.stage\n")
        self.assertEqual(digest, h)
        self.assertEqual(size, 12345)
        with self.assertRaises(hmc.HarvestError):
            hmc.parse_sweetd_sha256("sha256: /foo: No such file or directory\n")

    def test_harvest_cache_end_to_end_mocked_sweet(self):
        stage_blob = b"HMCS" + b"\x11\x22\x33\x44" * 256
        kern_blob = b"HMCK" + b"\x55\x66\x77\x88" * 128
        dup_tmp_blob = b"HMCS" + b"\x99" * 64  # shadowed by /private/var/db copy
        extra_tmp_blob = b"HMCS" + b"\xAB" * 96

        files = {
            "/private/var/db/hakios-metal-cache/abc_v1.stage": stage_blob,
            "/private/var/db/hakios-metal-cache/abc_k1.kernel": kern_blob,
            "/private/var/tmp/hakios-metal-cache/abc_v1.stage": dup_tmp_blob,
            "/private/var/tmp/hakios-metal-cache/abc_tmp.stage": extra_tmp_blob,
        }

        def fake_sweet(args, timeout=60):
            cmd = args[0]
            if cmd == "ls":
                d = args[1].rstrip("/")
                lines = []
                for p, data in sorted(files.items()):
                    if os.path.dirname(p) == d:
                        lines.append(f"100644    88     0 {len(data):10d} {os.path.basename(p)}")
                if not lines:
                    return f"ls: {d}: No such file or directory\n".encode(), 1
                return ("\n".join(lines) + "\n").encode(), 0
            if cmd == "sha256":
                p = args[1]
                data = files[p]
                return f"{hashlib.sha256(data).hexdigest()}  {len(data)} {p}\n".encode(), 0
            if cmd == "cat":
                p = args[1]
                return files[p], 0
            raise AssertionError(f"unexpected sweet command {args}")

        with tempfile.TemporaryDirectory() as tmp:
            out_dir = os.path.join(tmp, "harvested")
            manifest = os.path.join(tmp, "manifest.json")
            res = hmc.harvest_cache(out_dir, sweet_fn=fake_sweet, manifest_path=manifest)

            self.assertEqual(res["error_count"], 0)
            self.assertEqual(res["saved_count"], 3)
            self.assertEqual(res["stage_count"], 2)
            self.assertEqual(res["kernel_count"], 1)
            # Confirm /private/var/db/hakios-metal-cache took precedence over /private/var/tmp
            self.assertEqual(_read_bytes(os.path.join(out_dir, "abc_v1.stage")), stage_blob)
            self.assertEqual(_read_bytes(os.path.join(out_dir, "abc_k1.kernel")), kern_blob)
            self.assertEqual(_read_bytes(os.path.join(out_dir, "abc_tmp.stage")), extra_tmp_blob)
            mdata = json.loads(_read_text(manifest))
            self.assertEqual(mdata["saved_count"], 3)

    def test_harvest_cache_expected_cache_build_filter(self):
        good_blob = b"HMCS" + b"\x42" * 32
        old_blob = b"HMCS" + b"\x43" * 32
        files = {
            "/private/var/db/hakios-metal-cache/1f6f31ed14d979eb6889ce44_1.stage": good_blob,
            "/private/var/db/hakios-metal-cache/e3c879ece65d8b89f3a3623e_2.stage": old_blob,
        }

        def fake_sweet(args, timeout=60):
            if args[0] == "ls":
                if args[1] == "/private/var/db/hakios-metal-cache":
                    lines = [f"100644 88 0 {len(d):10d} {os.path.basename(p)}" for p, d in sorted(files.items())]
                    return ("\n".join(lines) + "\n").encode(), 0
                return b"ls: missing\n", 1
            if args[0] == "sha256":
                d = files[args[1]]
                return f"{hashlib.sha256(d).hexdigest()}  {len(d)} {args[1]}\n".encode(), 0
            if args[0] == "cat":
                return files[args[1]], 0
            return b"", 1

        with tempfile.TemporaryDirectory() as tmp:
            res = hmc.harvest_cache(tmp, sweet_fn=fake_sweet, expected_cache_build="1f6f31ed14d979eb6889ce44")
            self.assertEqual(res["saved_count"], 1)
            self.assertEqual(res["skipped_count"], 1)
            self.assertEqual(res["error_count"], 0)
            self.assertEqual(os.listdir(tmp), ["1f6f31ed14d979eb6889ce44_1.stage"])

    def test_harvest_cache_detects_corrupt_sha_empty_and_bad_magic(self):
        good_blob = b"HMCS" + b"\x01" * 64
        bad_magic = b"NOPE" + b"\x02" * 64
        tampered = b"HMCS" + b"\x03" * 64

        def fake_sweet(args, timeout=60):
            cmd = args[0]
            if cmd == "ls":
                if args[1] == "/private/var/db/hakios-metal-cache":
                    return (
                        f"100644    88     0 {len(good_blob):10d} ok.stage\n"
                        f"100644    88     0 {len(bad_magic):10d} badmagic.stage\n"
                        f"100644    88     0 {len(tampered):10d} badsha.stage\n"
                        "100644    88     0          0 empty.stage\n"
                    ).encode(), 0
                return b"ls: missing\n", 1
            if cmd == "sha256":
                p = args[1]
                if p.endswith("ok.stage"):
                    return f"{hashlib.sha256(good_blob).hexdigest()}  {len(good_blob)} {p}\n".encode(), 0
                if p.endswith("badmagic.stage"):
                    return f"{hashlib.sha256(bad_magic).hexdigest()}  {len(bad_magic)} {p}\n".encode(), 0
                if p.endswith("badsha.stage"):
                    return f"{'0' * 64}  {len(tampered)} {p}\n".encode(), 0
            if cmd == "cat":
                p = args[1]
                if p.endswith("ok.stage"):
                    return good_blob, 0
                if p.endswith("badmagic.stage"):
                    return bad_magic, 0
                if p.endswith("badsha.stage"):
                    return tampered, 0
            return b"", 1

        with tempfile.TemporaryDirectory() as tmp:
            out_dir = os.path.join(tmp, "out")
            res = hmc.harvest_cache(out_dir, sweet_fn=fake_sweet)
            self.assertEqual(res["saved_count"], 1)
            self.assertEqual(res["error_count"], 3)
            self.assertEqual(sorted(os.listdir(out_dir)), ["ok.stage"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
