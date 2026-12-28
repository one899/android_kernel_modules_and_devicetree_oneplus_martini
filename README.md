# android_kernel_modules_and_devicetree_oneplus_martini

Source-only external kernel modules, device tree sources, and DLKM build/integration scripts for **OnePlus 9RT (`martini` / `MT2110`, SM8350)** on Linux **6.18 GKI 2.0**, organized in the standard OnePlus/OPLUS `device/`, `kernel/`, and `vendor/` tree layout.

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
- `vendor/oplus/secure/biometrics/fingerprints/goodix_optical_fp/`: Goodix optical fingerprint driver source
- `vendor/oplus/sensor/kernel/martini_ssc/`: Martini SSC sensor board module and integration scripts
- `vendor/qcom/opensource/securemsm/`: `smcinvoke` and `qseecom` external module sources
- `vendor/qcom/proprietary/devicetree/`:
  - `bindings/`: SM8350/LPASS/QDSP6 `dt-bindings` headers
  - `oplus/`: Martini board `.dts` (`r341`, `r407`, `r485`, `securemsm`) and subsystem `.dtsi` overlays

## Related Kernel Tree

- Kernel source: https://github.com/one899/android_kernel_oneplus_martini
