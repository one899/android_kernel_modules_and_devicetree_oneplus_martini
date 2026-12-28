#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the r407 partition inventory and symbol versions against KERNEL_OUT."""
from pathlib import Path
import argparse
import subprocess

ROOT = Path(__file__).resolve().parent
SIZES = {"system_dlkm": 70, "vendor_dlkm": 3, "odm_dlkm": 1}


def read(*args):
    return subprocess.check_output(args, text=True).strip()


def check_tree(partition, expected, release, symbols):
    root = ROOT / partition / "lib/modules"
    modules = {module.name for module in root.glob("*.ko")}
    deps = (root / "modules.dep").read_text().splitlines()
    if len(modules) != expected or {row.partition(":")[0] for row in deps} != modules:
        raise ValueError(f"Unexpected inventory in {partition}")
    for line in deps:
        name, sep, required = line.partition(":")
        if not sep or set(required.split()) - modules:
            raise ValueError(f"Broken dependency entry for {name}")
    load = (root / "modules.load").read_text().splitlines()
    if set(load) != (set() if partition == "system_dlkm" else modules) or len(load) != len(set(load)):
        raise ValueError(f"Unexpected boot list in {partition}")

    count = 0
    for name in sorted(modules):
        path = root / name
        if read("modinfo", "-F", "vermagic", path).split()[0] != release:
            raise ValueError(f"Kernel release mismatch for {name}")
        versions = read("modprobe", "--show-modversions", path).splitlines()
        if not versions:
            raise ValueError(f"Missing symbol versions for {name}")
        for row in versions:
            crc, symbol = row.split()
            if symbols.get(symbol) != int(crc, 16):
                raise ValueError(f"{name} needs {symbol} at {crc}")
        count += len(versions)
    print(f"{partition}: {len(modules)} modules, {count} matching imports")
    return modules


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel_out", type=Path)
    args = parser.parse_args()
    subprocess.run(["sha256sum", "--quiet", "-c", "SHA256SUMS"], cwd=ROOT, check=True)
    release = (args.kernel_out / "include/config/kernel.release").read_text().strip()
    symbols = {}
    for row in (args.kernel_out / "Module.symvers").read_text().splitlines():
        crc, symbol, *_ = row.split()
        symbols[symbol] = int(crc, 16)
    seen = set()
    for partition, expected in SIZES.items():
        names = check_tree(partition, expected, release, symbols)
        if seen & names:
            raise ValueError(f"Duplicate module owners: {sorted(seen & names)}")
        seen.update(names)


if __name__ == "__main__":
    main()
