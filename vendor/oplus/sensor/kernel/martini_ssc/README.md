# Martini SSC

Version 1.4.1 publishes the SM8350 sensor board table in shared memory, enables the sensor supplies and registers the slow-timer interface at `/dev/sensors`. It supports native and 32-bit callers.

The r407 firmware enables the FastRPC SDSP route at post-fs. The system init fragment loads SSC from `/odm/lib/modules` at post-fs-data and waits for the sensor node. The SLPI firmware starts after the board data and supplies are ready. The display event driver remains in the kernel tree.

The optional KernelSU package uses `post-fs-data.sh` and `service.sh` for testing on a layout without the integrated init triggers. Use one loader per module.
