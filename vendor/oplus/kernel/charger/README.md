# Martini charger compatibility module

`martini_chg_v2.c` implements the OnePlus 9RT PMIC GLINK and ADSP VOOCPHY compatibility path for the Linux 6.18 port.

The module exposes the Martini charger and SuperVOOC interfaces consumed by the ColorOS 17 vendor stack. Its source is GPL-2.0-only. Build it with the repository-level `build.sh` against the matching kernel source and configured output tree.

`martini_chg_v2.ko` is produced at build time and intentionally is not committed as a portable binary.
