# Martini SSC sensor module

This module targets the OnePlus 9RT (martini / MT2110) 6.18.32 Android 17 kernel.

The current module provides the following verified behavior.

- Enables the PM8350C L7 and L8 sensor rails at 3.008 V and 1.8 V.
- Registers `/dev/sensors` and implements the Qualcomm SSC slow-timer ioctl, including the 32-bit compatibility form.
- Applies ownership, mode, and SELinux labeling to the sensor and SDSP FastRPC device nodes.
- Initializes the vendor sensor script directory and restarts the vendor sensor services once the nodes exist.

The v1.2 runtime package is `prebuilt/6.18.32-android17-0-martini/martini-ssc-module-v1.2.zip`.

The device currently boots SLPI and exposes the expected FastRPC nodes. The vendor `sscrpcd` process still fails while initializing FastRPC domain 2 with `apps_dev_init ... ENOENT`, so the Android Sensor HAL does not yet enumerate the physical accelerometer, gyroscope, magnetometer, proximity, or light sensors. That remaining issue belongs to the 6.18 FastRPC domain compatibility layer and is tracked separately from this KernelSU module.

Installation is reversible through KernelSU. The package does not flash partitions.
