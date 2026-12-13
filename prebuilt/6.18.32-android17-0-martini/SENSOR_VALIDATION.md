# Sensor module validation

Date: 2026-12-13
Device: OnePlus 9RT / MT2110 / serial 4647b81e
Kernel: 6.18.32-android17-0-martini
Module: martini_ssc v1.2

Observed on the device:

- `/dev/sensors` exists with `sensors_device` labeling.
- `martini_ssc` loads and enables VDD 3008000 uV and VDDIO 1800000 uV.
- `/dev/fastrpc-sdsp` and `/dev/sdsprpc-smd` are present after the module service runs.
- SLPI reports `running`.
- `dumpsys sensorservice` still reports only `sensor_logger`.
- `sscrpcd` reports `apps_dev_init failed for domain 2, errno No such file or directory`.

The module package and source are synchronized with these findings. No physical sensor data is claimed until the FastRPC domain 2 kernel fix is built and tested.
