# r407 DLKM integration

The r407 boot image uses the r346 system and ODM module images and the r403 vendor module image. The kernel output used for validation has `vmlinux.symvers` SHA-256 `265052fac30f0ae091a5df3aa263e0a573795fafce86bb053fcf448e62a51e6c`.

| Image | Partition size in bytes | Imported symbol CRCs |
|---|---:|---:|
| system_dlkm.img | 6,770,688 | 4,131 |
| vendor_dlkm.img | 1,191,936 | 362 |
| odm_dlkm.img | 151,552 | 25 |

The 70 generic modules are listed by kernel output path in [system.modules](system.modules). Their boot list is empty. The r407 artifacts carry SHA-1 module signatures for the generic modules and VIDC, and a SHA-256 signature for Fengchi. The charger and SSC in these images are unsigned. Use the signing keys and policy for your target kernel when generating a new set.

## Mounts and init

Use [fstab.martini](fstab.martini) for the three logical first-stage mounts. The existing V3 vendor ramdisk already has a vendor_dlkm entry. Merge each mount once in the first-stage fstab and the vendor fstab. The active module links are `/system/lib/modules`, `/vendor/lib/modules` and `/odm/lib/modules`, each targeting its corresponding `/<partition>_dlkm/lib/modules`.

The system uses [martini-vendor-dlkm.rc](init/martini-vendor-dlkm.rc) under `/system/etc/init`. The two [vendor init fragments](init) belong in the corresponding service files under `/vendor/etc/init`. These are the existing load actions. Keep legacy 5.4 module probing away from the new links.

## Validation and packaging

Run `python3 dlkm/verify.py "$KERNEL_OUT"` against the unmodified trees. It checks SHA-256, vermagic, imported symbol versions, partition ownership, dependencies and boot lists. Compare rebuilt external modules against the originals before integrating them. Refresh dependency files with depmod and update the manifest after intentional changes.

Run `bash dlkm/pack.sh ./repack` on a native Linux filesystem. The script reads the tracked trees, applies the [SELinux file contexts](file_contexts), builds EROFS images, checks partition limits and runs fsck. It writes the results under `./repack/images`. The original partition image hashes are in the [prebuilt directory](../prebuilt/6.18.32-android17-0-martini/r407/SHA256SUMS). A repack can differ in filesystem metadata. Verification covered the file contents, modes, ownership and SELinux labels of all three trees.
