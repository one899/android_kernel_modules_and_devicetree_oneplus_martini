# External modules for Martini

Use the [repository build command](../README.md#build-and-verify) with a complete kernel output tree. The VIDC module uses the matching kernel's `techpack/video` compatibility headers and `drivers/devfreq` headers.

| Source | Output | Partition |
|---|---|---|
| [charger](charger) | `martini_chg_v2.ko` | vendor_dlkm |
| [vidc](vidc) | `msm-vidc.ko` | vendor_dlkm |
| [fengchi](fengchi) | `martini_fengchi.ko` | vendor_dlkm |
| [sensors](sensors) | `martini_ssc.ko` | odm_dlkm |

The build sets `CONFIG_MODULE_SIG_ALL=n` for external modules. Apply the target kernel's signing policy when integrating rebuilt modules. The sensor ZIP is for stand-alone testing. The partition layout already loads SSC once from ODM.

The [r407 partition manifest](../dlkm/SHA256SUMS) describes the shipped module files. The older `modules/prebuilt` files document the original two-module build.
