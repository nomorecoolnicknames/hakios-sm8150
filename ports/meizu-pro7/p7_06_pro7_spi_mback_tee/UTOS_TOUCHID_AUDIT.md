# Microtrust `uTOS` (`TEEI`) & Touch ID Forensic Audit — Meizu PRO 7 (`MT6757CD`)

> **Scope & Clean-Room Rule:** Read-only forensic audit of the real stock PRO 7 device tree ([pro7s-stock-boot-dtb.dts](file:///home/vlad/brawl2/meizu-ios-research/pro7s-stock-boot-dtb.dts)) and the Meizu PRO 7 Linux 4.4 vendor kernel source tree on `n8n` (`/srv/forge/android/pro7s-kernel-lts44/`). **Zero vendor TEE binaries, TA blobs, or cryptographic keys are extracted, stored, or touched.**

---

## 1. Confirmed TEE Stack on Meizu PRO 7 (`pro7s`)

Unlike earlier Meizu flagships (MX4 Pro / MX5) that shipped Trustonic Kinibi (`t-base`), the Meizu PRO 7 (`MT6757CD`, `pro7s_defconfig`) runs **Microtrust `uTOS` / `iSEE` (`TEEI`, Soter OS)** version **`BS.mt6755.D.2.2.1`**:

- **Kernel Config (`arch/arm64/configs/pro7s_defconfig:637-642`):**
  - `CONFIG_GOODIX_FINGERPRINT=y`
  - `CONFIG_MICROTRUST_TEE_SUPPORT=y`
  - `CONFIG_MICROTRUST_TZ_DRIVER=y`
  - `CONFIG_MICROTRUST_VFS_DRIVER=y`
  - `CONFIG_MICROTRUST_FP_DRIVER=y`
  - `CONFIG_MICROTRUST_KEYMASTER_DRIVER=y`
- **uTOS Version String (`drivers/misc/mediatek/teei/V1.0/tz_driver/utos_version.h:3`):**
  - `#define UTOS_VERSION "BS.mt6755.D.2.2.1"`
- **Stock DTB Node (`pro7s-stock-boot-dtb.dts:126-129`):**
  ```dts
  utos {
      compatible = "microtrust,utos";
      interrupts = <0x00 0x125 0x01 0x00 0x126 0x01>;
  };
  ```
  - **IRQ 0 (`0x125` = GIC SPI 293, INTID 325, rising edge):** Bound by `register_ut_irq_handler()` (`tz_driver/irq_register.c:647-677`) to `ut_drv_irq_handler()` (`irq_register.c:601-644`). On every interrupt, the handler invokes SMC `N_GET_NON_IRQ_NUM` (`0xF4000009`) to read the virtual secure IRQ number and demultiplexes it into:
    - `SOTER_ERROR_IRQ (276)` → fatal secure-world error (`nt_error_irq_handler`)
    - `TEEI_LOG_IRQ (277)` → secure world log buffer (`tlog_handler`)
    - `BDRV_IRQ (278)` → backward driver callback (`nt_bdrv_handler` -> `vfs` / `rpmb` / `socket`)
    - `SWITCH_IRQ (282)` → CAPI response queue (`nt_switch_irq_handler`)
    - `BOOT_IRQ (283)` → boot/fast-call ACK (`nt_boot_irq_handler`)
    - `SCHED_IRQ (284)` → Soter scheduling request (`nt_sched_irq_handler`)
    - `FP_ACK_IRQ (287)` → fingerprint forward-driver completion (`nt_fp_ack_handler`, `irq_register.c:209-215`)
  - **IRQ 1 (`0x126` = GIC SPI 294, INTID 326, rising edge):** Bound by `register_soter_irq_handler()` (`irq_register.c:133-163`) to `nt_soter_irq_handler()` (`irq_register.c:119-130`), which releases `smc_lock` and wakes `global_down_lock`.

---

## 2. Exact ARM64 SMC Function IDs (`nt_smc_call.h`)

Macro from `drivers/misc/mediatek/teei/V1.0/tz_driver/include/nt_smc_call.h:19-39`:
```c
#define MAKE_SMC_CALL_ID(F, W, T, FN) (((F)<<31)|((W)<<30)|((T)<<24)|(FN))
```
- `F`: `1` = Fast SMC, `0` = Standard SMC
- `W`: `1` = SMC64 (`CONFIG_ARM64`), `0` = SMC32
- `T`: `50` (`0x32`) = T-side Fast, `51` (`0x33`) = T-side Std, `52` (`0x34`) = NT-side Fast, `53` (`0x35`) = NT-side Std, `1` = CPU Service

### 2.1 Non-Secure (XNU/Linux) → Secure (`uTOS`) Fast Calls (`F=1, W=1, T=52` → `0xF400000x`)

| Symbol | Exact SMC64 FID | Source Citation (`nt_smc_call.h`) | Role |
| :--- | :---: | :--- | :--- |
| `N_SWITCH_TO_T_OS_STAGE2` | **`0xF4000000`** | `L88-89` | Transition Soter from Stage 1 bootloader to Stage 2 runtime |
| `N_GET_PARAM_IN` | **`0xF4000001`** | `L98-99` | Fetch boot parameter block |
| `N_INIT_T_FC_BUF` | **`0xF4000002`** | `L100-101` | Register 4 physical command buffers (`message`, `fdrv`, `bdrv`, `tlog`) |
| `N_INVOKE_T_FAST_CALL` | **`0xF4000003`** | `L102-103` | Execute fast-call command in `message_buff` (`FAST_CREAT_NQ/VDRV/FDRV`) |
| `NT_DUMP_STATE` | **`0xF4000004`** | `L104-105` | Dump Soter internal state |
| `N_ACK_T_FOREGROUND` | **`0xF4000005`** | `L106-107` | Acknowledge secure OS foreground transition |
| `N_ACK_T_BACKSTAGE` | **`0xF4000006`** | `L108-109` | Acknowledge secure OS background transition |
| `N_INIT_T_BOOT_STAGE1` | **`0xF4000007`** | `L110-111` | Pass `(pa(boot_vfs_addr), pa(tlog_buff))` to boot Soter Stage 1 |
| `N_SWITCH_CORE` | **`0xF4000008`** | `L112-113` | Migrate Soter execution core (`teei_cpu_id[to]`, `teei_cpu_id[from]`) |
| `N_GET_NON_IRQ_NUM` | **`0xF4000009`** | `L114-115` | Query virtual secure IRQ number inside `ut_drv_irq_handler()` |

### 2.2 Non-Secure → Secure Standard Calls (`F=0, W=1, T=53` → `0x7500000x`)

| Symbol | Exact SMC64 FID | Source Citation (`nt_smc_call.h`) | Role |
| :--- | :---: | :--- | :--- |
| `NT_SCHED_T` | **`0x75000000`** | `L119-120` | Yield/resume preempted Soter thread (looped while `smc_type == 0x54`) |
| `N_INVOKE_T_SYS_CTL` | **`0x75000001`** | `L121-122` | Invoke Soter system control |
| `N_INVOKE_T_NQ` | **`0x75000002`** | `L123-124` | Notify Soter of new GlobalPlatform CAPI entry in `nt_t_buffer` NQ ring |
| `N_INVOKE_T_DRV` | **`0x75000003`** | `L125-126` | Invoke forward driver (`FP_SYS_NO=100`, `KEYMASTER=101`, `GK=120`) |
| `N_RAISE_T_EVENT` | **`0x75000004`** | `L127-128` | Raise async event in Soter |
| `N_ACK_T_INVOKE_DRV` | **`0x75000005`** | `L129-130` | Acknowledge backward driver completion (`bdrv` / `vfs`) |
| `N_INVOKE_T_LOAD_TEE` | **`0x75000006`** | `L131-132` | Trigger TA image loading (`t_os_load_image()` -> `tz_vfs` / `teei_daemon`) |
| `N_ACK_T_LOAD_IMG` | **`0x75000007`** | `L133-134` | Acknowledge image chunk loaded into `boot_vfs_addr` |
| `NT_SCHED_T_FIQ` | **`0x75000008`** | `L135-136` | Schedule Soter after FIQ preemption |

*(32-bit SMC32 equivalents clear bit 30: `0xB4000000..0xB4000009` and `0x35000000..0x35000008`, `nt_smc_call.h:143-191`. Return status codes: `0x0` OK, `0xFFFFFFFE` monitor not ready, `0xFFFFFFFF` unknown function, `0x54` preempted -> call `NT_SCHED_T`.)*

---

## 3. Shared-Memory Rings, Buffers & ARM64 Cache Coherency Quirk

1. **4 Boot Control Buffers (`teei_client_main.c:580-623`):**
   - `message_buff` (4 KiB): `struct message_head` (16 B: `invalid_flag`, `message_type`, `child_type`, `param_length`) + body.
   - `fdrv_message_buff` (4 KiB): `struct fdrv_message_head` (`driver_type`, `fdrv_param_length`) for forward drivers (`FP_SYS_NO=100`, `KEYMASTER_SYS_NO=101`).
   - `bdrv_message_buff` (4 KiB): backward-driver (`vfs`, `rpmb`, `socket`) RPC requests from Soter.
   - `tlog_message_buff` (256 KiB = `64 * 4096`): Soter kernel/TA log ring.
   - Physical addresses handed to EL3/Soter via `init_cmdbuf()` (`N_INIT_T_FC_BUF`).
2. **Bidirectional Notify Queue (`NQ`) Ring (`tz_driver/include/notify_queue.h:17-51`, `tz_driver/notify_queue.c:38-124`):**
   - Two 4 KiB physically contiguous buffers: `nt_t_buffer` (REE→TEE) and `t_nt_buffer` (TEE→REE), registered via `FAST_CREAT_NQ (0x40)` / `FAST_ACK_CREAT_NQ (0x41)`.
   - Layout: 32-byte `struct NQ_head` (`start_index`, `end_index`, `Max_count = 127`) followed by `127` × 32-byte `struct NQ_entry` (`valid_flag`, `length`, `buffer_addr` = 32-bit PA of `struct teei_smc_cmd`!).
   - **32-bit PA constraint:** Notice `NQ_entry.buffer_addr` and `create_NQ_struct.{n_t,t_n}_nq_phy_addr` are **`unsigned int` (32-bit physical addresses)** (`notify_queue.h:27, 32-35`). All shared memory MUST be allocated below 4 GiB (`GFP_DMA` / 32-bit DMA zone)!
3. **Fingerprint Forward Driver (`FDRV`) Buffer (`tz_driver/teei_fp.c:70-225`, `teei_fp/fp_func.c:38-190`):**
   - Dedicated **512 KiB** buffer (`FP_BUFF_SIZE = 0x80000`, `FP_SYS_NO = 100`) registered via `FAST_CREAT_FDRV (0x46)` / `FAST_ACK_CREAT_FDRV (0x47)`.
   - Exposed to Android userspace as `/dev/teei_fp` (major `254`), ioctl `CMD_FP_CMD = _IO(0x775A777E, 0x2)`:
     - Copies 16-byte header (`[0..3]=fp_cid`, `[4..7]=fp_fid`, `[12..15]=args_len`) + `args_len` payload into `fp_buff_addr`.
     - Calls `send_fp_command(FP_DRIVER_ID)` → sets `fdrv_message_buff` (`driver_type = 100`) → `N_INVOKE_T_DRV` (`0x75000003`) → loops `NT_SCHED_T` while `smc_type == 0x54` → waits on `fdrv_sema` woken by `FP_ACK_IRQ (287)`.
4. **CRITICAL ARM64 Cache-Coherency Quirk (`tz_driver/include/teei_id.h:95-143`):**
   - Directly verified from stock `pro7s` kernel disassembly comment in `teei_id.h:97-103`:
     - During **Stage 1 (`boot_soter_flag == 0`)**, Soter runs non-coherent / MMU-off, so REE MUST clean/invalidate cache (`__flush_dcache_area` / `dc ivac`).
     - After **Stage 1 completes (`boot_soter_flag == 1`)**, Soter runs **cacheable-coherent**; calling `dc ivac` (`Invalidate_Dcache_By_Area`) **destroys Soter's dirty ACK cache lines** and hangs the TEE!

---

## 4. Two-Stage Boot & TA Loading Flow (Does Goodix TA Run Inside `uTOS`?)

**YES — 100% confirmed.** The Goodix fingerprint TA runs inside Microtrust `uTOS`, NOT in normal world:

1. `teei_daemon` (Android userspace daemon) opens `/dev/teei_vfs` (`tz_vfs/vfsFun.c:82-95` — explicitly enforces `strcmp("teei_daemon", current->comm) == 0`!) and issues `TEEI_CONFIG_IOCTL_INIT_TEEI` (`_IOWR(0x775B777E, 3, int)`) on `/dev/teei_config` (`teei_client_main.c:910-945`).
2. `init_teei_framework()` (`teei_client_main.c:782-898`) executes:
   - Registers GIC SPI `293` (`ut_drv_irq_handler`) and `294` (`nt_soter_irq_handler`).
   - Allocates `tlog_buff` and `boot_vfs_addr` (512 KiB), invokes `N_INIT_T_BOOT_STAGE1` (`0xF4000007`), waits on `boot_sema`, sets `boot_soter_flag = 1`.
   - Allocates 4 command buffers (`create_cmd_buff()` → `N_INIT_T_FC_BUF`), calls `switch_to_t_os_stages2()` (`N_SWITCH_TO_T_OS_STAGE2`).
   - Runs `teei_service_init_first()`: creates `NQ` ring, cancel, Keymaster (`512 KiB`), Gatekeeper (`4 KiB`).
   - Blocks on `boot_decryto_lock` until Android `/data` is decrypted (`teei_client_main.c:876`).
   - Runs `teei_service_init_second()` (`teei_client_main.c:701-734`): allocates the 512 KiB **`fp_buff_addr`** via `create_fp_fdrv(FP_BUFF_SIZE)`.
   - Calls `t_os_load_image()` (`N_INVOKE_T_LOAD_TEE`, `0x75000006`): Soter sends backward-driver VFS read requests (`BDRV_IRQ 278` -> `/dev/teei_vfs`) to `teei_daemon`, which streams the encrypted/signed TA images (including the Goodix fingerprint TA) from Android storage into secure RAM.
   - Sets `teei_config_flag = 1` and wakes `__fp_open_wq`, unblocking `/dev/teei_fp` (`fp_func.c:84`).
3. Meanwhile, Linux `gf_spi_tee.c` (`drivers/input/fingerprint/goodix/gf_spi_tee.c:633-949`) is ONLY a thin REE helper: it toggles reset (`GPIO115`), clocks (`INFRACFG_AO_SPI0_CG`), IRQ (`GPIO10` → netlink protocol 29 `GF_NETLINK_IRQ` to `libgf_hal.so`), and translates `GF_IOC_INPUT_KEY_EVENT` (`GF_KEY_ID_BACK = 1` → `KEY_BACK`) and `GF_IOC_NAV_EVENT` (`GF_NAV_CLICK = 7`, etc.) back into Linux input events. **All real biometric capture, template matching, and SPI secure-world image DMA happen inside the Goodix TA via `/dev/teei_fp` (`CMD_FP_CMD`).**

---

## 5. Honest Engineering Effort: Real Touch ID via `uTOS` vs Day-1 `MiniAppleKeyStore` + `mBack`

| Dimension | Option A: Real Touch ID via `uTOS` (`vayu_biod` → XNU `teei_fp`) | Option B (Recommended Day-1): `MiniAppleKeyStore` Passcode + P7-06 `mBack` Gestures |
| :--- | :--- | :--- |
| **Engineering Effort** | **HIGH (4–8 weeks, high risk)** | **LOW (Complete in P7-06 — ready Day 1)** |
| **Kernel Code Required** | Full XNU `uTOS` driver (~2,000–3,000 LOC): Stage 1/2 SMC boot, dual GIC SPI 293/294 + virtual IRQ demux, 32-bit PA allocator, NQ ring, `bdrv`/`vfs` RPC bridge, `FDRV` `FP_SYS_NO=100`, single-core CPU affinity (`N_SWITCH_CORE`), DAPC/SPI0 secure clock handoff, Stage-1 vs Stage-2 cache coherency | ~600 LOC total (`mtk_pro7_spi_mback_logic.h` + `mtk_pro7_spi.c` + `mtk_pro7_mback_goodix.c`), zero SMC/EL3 risk |
| **Userspace Dependency** | Must port/emulate `teei_daemon` (`comm == "teei_daemon"` check!) serving stock encrypted TA files & secure storage without Android Bionic + reverse-engineer `libgf_hal.so`'s proprietary 16-byte header + command payload over `/dev/teei_fp` | **ZERO** proprietary daemons; uses existing `/dev/hakios-touch` (`HAKIOS_BUTTON_HOME=4`, `HAKIOS_BUTTON_LOCK=1`, synthetic touch swipes) + existing `MiniAppleKeyStore` passcode |
| **Physical `mBack` UX** | Same | **100% Native iOS**: Physical Click = Home, Double Click = App Switcher, Long Press (`>= 600 ms`) = Siri/Lock (all 100% TEE-free via PMIC `HOMEKEY`!), plus optional capacitive Light Tap = Back / Double Light Tap = Reachability (gated by `meizu_mback_cap=1`) |
| **Failure Blast Radius** | Wrong SMC/cache invalidate (`dc ivac` post-Stage 1) hangs EL3/Soter and requires hard battery/PMIC reboot | Zero EL3 interaction; default boot-args `0` = zero hardware writes |

### Verdict & Recommendation
1. **Day-1 Bring-Up (Ship Now):** Use `MiniAppleKeyStore` passcode unlock + P7-06 `mtk_pro7_spi` + `mtk_pro7_mback_goodix`. Physical `mBack` click (Home / App Switcher / Siri / Lock via MT6355 PMIC `HOMEKEY`) works with **zero TEE** and **zero risk**, while capacitive `mBack` tap/Reachability is cleanly opt-in via `meizu_mback_cap=1` with `F45-01`-grade `WAIT_LIFT` anti-phantom-air protection.
2. **Phase-2 Optional Follow-Up (Real Touch ID):** Re-use `vayu_biod` (already XPC-ready) ONLY after core PRO 7 iOS display, touch, storage, and USB are rock-solid. The exact SMC FIDs (`0xF4000000..0xF4000009`, `0x75000000..0x75000008`), dual GIC SPIs (`293`/`294`), 32-bit PA NQ/FDRV layouts, and Stage-1 cache-flush rule documented above provide the complete blueprint when Phase 2 begins.
