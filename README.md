# OnePlus 9RT Linux 6.18 modules and device tree

The r407 development snapshot targets OnePlus 9RT (MT2110, martini, SM8350) on Android 17 with kernel release `6.18.32-android17-0-martini`. Use the [matching kernel commit](https://github.com/one899/android_kernel_oneplus_martini/commit/7cf69c84c724d55cf0bb0a0713cbd7daba6962eb) for the board interfaces and in-tree headers.

| Partition | Contents | Loaded by |
|---|---|---|
| [system_dlkm](dlkm/system_dlkm) | 70 generic kernel modules | On demand |
| [vendor_dlkm](dlkm/vendor_dlkm) | Charger, Lahaina video codec and Fengchi | Android init at post-fs |
| [odm_dlkm](dlkm/odm_dlkm) | SSC board data, sensor supplies and slow timer | Android init at post-fs-data before SLPI |

The [r407 artifacts](prebuilt/6.18.32-android17-0-martini/r407) include all three EROFS images, the effective DTB and SHA-256 checksums. The [board sources](device-tree) include the effective r407 DTS. The r407 boot path still embeds its DTB. Standby drain and unexpected resets remain under investigation.

## Build and verify

Use a Linux host with the matching configured ARM64 kernel output, Clang and LLVM 19, GNU make, Python 3, kmod, erofs-utils and the kernel build dependencies. Use a new output directory for each build.

```sh
export KERNEL_SRC=/path/to/kernel
export KERNEL_OUT=/path/to/kernel-output
export TOOLCHAIN_ROOT=/path/to/toolchain
./build.sh ./out
python3 dlkm/verify.py "$KERNEL_OUT"
bash dlkm/pack.sh ./repack
```

The [external module build](modules) writes four kernel modules and a sensor test ZIP. The [DLKM tools](dlkm) check and repack the tracked partition trees. See the integration notes there for dependencies, signing and load order.

The original GPL-2.0 license and per-file SPDX notices apply. The historical module builds remain in their versioned paths.
