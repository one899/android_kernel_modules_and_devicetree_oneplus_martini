# android_kernel_modules_and_devicetree_oneplus_martini

Source-only external kernel modules, device tree sources, and universal DLKM build/integration scripts for **OPLUS SM8350** devices on Linux **6.18 GKI 2.0**, organized in the standard OnePlus/OPLUS `device/`, `kernel/`, and `vendor/` tree layout.

## Unified Multi-Device SM8350 Architecture

All supported SM8350 devices share **1 single 6.18 GKI 2.0 kernel `Image`** and **1 single universal DLKM set** (`system_dlkm`, `vendor_dlkm`, `odm_dlkm`), differentiated only by each device's **DTB** (`compatible` auto-matching):

| Device | Project / DTSI | DTB Source | Panel (in-tree) | Touch IC | Smart PA |
| --- | --- | --- | --- | --- | --- |
| **OnePlus 9RT** (`martini` / `MT2110`) | `20820` (`0x5154`) | `sm8350-oneplus-martini-r485.dts` | Samsung `AMS662ZS01` (1080×2400, 120Hz) | Synaptics `S3908` (`0x4b`) | Dual `tfa98xx` (`0x34`/`0x35`) |
| **Realme GT 5G** (`cupid20627` / `RMX2202`) | `20627` (`0x5093`) | `sm8350-realme-gt.dts` | Samsung `AMS643YE01` (1080×2400, 120Hz) | FocalTech `FT3518` (`0x38`) | `wcd938x` + dual `wsa883x` + 3.5mm |
| **OPPO Find X3 Pro** (`PEEM00`) | `20031` (`0x4e3f`) | `sm8350-oppo-findx3pro.dts` | Samsung `AMB670YF01` (1440×3216, 10bpc 120Hz) | Synaptics `S3908` (`0x4b`) | Dual `tfa98xx` (`0x34`/`0x35`, swapped reset GPIOs) |

All device-specific external modules (including `focaltech_ft3518.ko`) use standard `module_i2c_driver` / `module_platform_driver` registration so `module_init()` always returns `0` and coexists safely in a single shared `modules.load` across all 3 devices.

## Directory Layout

- `device/oneplus/martini/`
  - `build.sh`: Out-of-tree module build helper
  - `dlkm/`: `fstab.martini`, `file_contexts`, init `.rc` fragments, module load/dep lists, and EROFS packing/verification scripts
- `kernel/msm-6.18/techpack/video/`
  - `msm/vidc/`: Lahaina/SM8350 VIDC video codec external module source
- `vendor/oplus/kernel/`
  - `charger/`: Martini v2 charger external module (`martini_chg_v2`)
  - `cpu/`: `martini_fengchi`, `martini_sched_opt`, `game_opt`, `sched/sched_assist`, `sched_ext`, and shared headers (`include/`)
  - `hans/`, `ipc/`, `synchronize/`: OPLUS freezer, IPC, and locking modules
  - `network/`: `linkpower_module`, `oplus_game_first`
  - `mm/`: `dynamic_readahead`, `kshrink_slabd`, `kswapd_opt`, `mglru_opt`, `mm_misc`, `mm_osvelte`, `pcppages_opt`, `proactive_compact`, `uxmem_opt`, `zram_opt`
  - `touchpanel/focaltech_ft3518/`: Universal-DLKM-safe FocalTech `FT3518` I2C touch driver (Realme GT 5G)
- `vendor/oplus/secure/biometrics/fingerprints/goodix_optical_fp/`: Goodix optical fingerprint driver source (shared `G_OPTICAL_G3S`)
- `vendor/oplus/sensor/kernel/martini_ssc/`: Martini SSC sensor board module and integration scripts
- `vendor/qcom/opensource/securemsm/`: `smcinvoke` and `qseecom` external module sources
- `vendor/qcom/proprietary/devicetree/`:
  - `bindings/`: SM8350/LPASS/QDSP6 `dt-bindings` headers
  - `oplus/`: SM8350 board `.dts` (`sm8350-oneplus-martini-r485.dts`, `sm8350-realme-gt.dts`, `sm8350-oppo-findx3pro.dts`, plus `r341`/`r407`/`securemsm`) and subsystem `.dtsi` overlays

## Related Kernel Tree

- Kernel source: https://github.com/one899/android_kernel_oneplus_martini
