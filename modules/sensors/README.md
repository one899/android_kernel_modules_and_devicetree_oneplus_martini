# Martini SSC sensors compatibility module

`martini_ssc.c` provides the OnePlus 9RT sensor rail enablement and Qualcomm SSC slow-timer ioctl expected by the sensor stack.

The module uses the PM8350C L7/L8 supplies and registers `/dev/sensors`. `post-fs-data.sh` loads the module from its packaged module directory and applies the device-node ownership, mode, and SELinux label. The source is GPL-2.0-only.

Run the repository-level `build.sh` to compile it. `pack.sh` can package an already-built `martini_ssc.ko` as a module ZIP. The build and packaging scripts do not flash or install anything on a device.
