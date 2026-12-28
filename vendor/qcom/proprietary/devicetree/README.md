# OnePlus 9RT Martini board DTS

This directory contains the authored Linux 6.18 board description and the Martini-specific vendor DTS fragments used during the MT2110 bring-up.

- `sm8350-oneplus-martini.dts` is the minimal board DTS entry point.
- `sm8350-oneplus-martini-securemsm.dts` includes the broader board fragments behind the `MARTINI_SHARED_RECOVERY` build define.
- `vendor-dts/` contains Martini peripheral, display, audio, USB, touch-adjacent, camera-power, NFC, fingerprint, and haptics descriptions adapted for the 6.18 tree.
- `dt-bindings/` contains local board binding headers used by those fragments.

The board identifiers in the sample DTS describe the 20820 Lahaina v2.1 / PCB 12–34 configuration. Confirm the target bootloader's board selection before using the sample on a different board revision.

## r407 effective board tree

The [effective DTS](sm8350-oneplus-martini-r407.dts) includes the video, voice, CPU, interconnect, IPA and UART wake changes. The [exact DTB](../prebuilt/6.18.32-android17-0-martini/r407/sm8350-oneplus-martini-r407.dtb) matches the embedded kernel bytes. Recompilation with dtc reproduces the board description and can change the binary layout.

## Compile the minimal board DTS

Use the matching Android Common Kernel 6.18 source tree and its device-tree compiler.

```sh
KERNEL_SRC=/path/to/linux-6.18
OUTPUT=/path/to/output/martini.dtb
WORK=$(mktemp -d)

cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
    -I "$KERNEL_SRC/include" \
    -I "$KERNEL_SRC/arch/arm64/boot/dts/qcom" \
    -I "$KERNEL_SRC/scripts/dtc/include-prefixes" \
    -I "$(pwd)/device-tree" \
    -I "$(pwd)/device-tree/vendor-dts" \
    "$(pwd)/device-tree/sm8350-oneplus-martini.dts" \
    > "$WORK/martini.pp.dts"

dtc -@ -I dts -O dtb -o "$OUTPUT" "$WORK/martini.pp.dts"
```

The minimal sample has been preprocessed and compiled locally against ACK 6.18 with binding and DTB readback checks. `sm8350-oneplus-martini-securemsm.dts` is an input fragment for the associated 6.18 build flow. That flow stages `sm8350-oneplus-martini-soc.dtsi` from the pinned OnePlus source, selects a recovery/device profile, and supplies the corresponding kernel binding headers before preprocessing.

Per-file SPDX identifiers state the license for each DTS fragment and binding header. The board DTS files use BSD-3-Clause. Several imported Qualcomm binding headers use GPL-2.0-only.
