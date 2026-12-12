# Linux 6.18 out-of-tree modules

The modules in this directory target the OnePlus 9RT (martini / MT2110) Linux 6.18.32 kernel.

- `charger/` contains the GPL-2.0 `martini_chg_v2` module for ColorOS charger and SuperVOOC compatibility.
- `sensors/` contains the GPL-2.0 `martini_ssc` module, its installer files, and a ZIP packer.

The module sources are kept separate from the kernel repository. Build them against the exact configured kernel output used by the target image. Kernel release, configuration, compiler, and symbol versions must match the target kernel.

## Build

Install Clang 19 and GNU make. Set `KERNEL_SRC`, `KERNEL_OUT`, and `TOOLCHAIN_ROOT`, then run from the repository root.

```sh
export KERNEL_SRC=/path/to/linux-6.18
export KERNEL_OUT=/path/to/configured/output
export TOOLCHAIN_ROOT=/path/to/clang-19/toolchain
./build.sh ./out
```

The output directory receives `martini_chg_v2.ko`, `martini_ssc.ko`, and `martini-ssc-module.zip`. The build script does not install modules or write to device partitions.

The `prebuilt/6.18.32-android17-0-martini/` directory contains the modules and sensor ZIP compiled against the matching local kernel output tree. `BUILD.txt` records build provenance, and `SHA256SUMS` covers every artifact. Runtime installation is not claimed.
