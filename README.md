# OnePlus 9RT Linux 6.18 modules and device tree

Public source repository for the OnePlus 9RT (martini / MT2110, Qualcomm SM8350) Linux 6.18 bring-up.

The repository tracks out-of-tree modules and board device-tree sources separately from the kernel source at [one899/android_kernel_oneplus_martini](https://github.com/one899/android_kernel_oneplus_martini).

## Contents

- `modules/charger/` contains the Martini SuperVOOC and charger compatibility module sources.
- `modules/sensors/` contains the SSC sensor power and timer compatibility module source, service installer, and packaging script.
- `device-tree/` contains the authored Martini board DTS, vendor DTS fragments, binding headers, and build notes.

The initial source publication was built locally against the `6.18.32-android17-0-martini` kernel output tree. The matching module build completed for both modules. Its output hashes are recorded in `modules/sensors/module.prop`. The initial matching module outputs are published under `modules/prebuilt/6.18.32-android17-0-martini/` with build provenance and SHA-256 digests. Runtime installation is not implied.

## Building modules

A Linux host with the matching ARM64 kernel source, configured kernel output tree, Clang 19 toolchain, GNU make, Python 3, and zip support is required.

```sh
export KERNEL_SRC=/path/to/kernel/source
export KERNEL_OUT=/path/to/configured/kernel/output
export TOOLCHAIN_ROOT=/path/to/toolchain/root
./build.sh ./out
```

The command writes the two `.ko` files and sensor module ZIP to the requested output directory. See [modules/README.md](modules/README.md) for build details and compatibility requirements.

## Kernel source and build state

The kernel implementation and subsystem commit history live in [android_kernel_oneplus_martini](https://github.com/one899/android_kernel_oneplus_martini). The source is licensed under GPL-2.0. Martini board and vendor DTS fragments retain their per-file SPDX declarations, primarily BSD-3-Clause.
