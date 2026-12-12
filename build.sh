#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "$0")" && pwd)
output_dir=${1:?Usage: ./build.sh OUTPUT_DIR}
kernel_src=${KERNEL_SRC:?Set KERNEL_SRC to the matching Linux kernel source tree}
kernel_out=${KERNEL_OUT:?Set KERNEL_OUT to the matching configured kernel output tree}
toolchain_root=${TOOLCHAIN_ROOT:?Set TOOLCHAIN_ROOT to the Clang 19 toolchain root}

toolchain_bin="$toolchain_root/usr/bin"
if [[ ! -x $toolchain_bin/clang-19 ]]; then
    toolchain_bin="$toolchain_root/bin"
fi
if [[ ! -x $toolchain_bin/clang-19 ]]; then
    clang_path=$(command -v clang-19)
    toolchain_bin=$(dirname -- "$clang_path")
fi
toolchain_aux_bin="$toolchain_root/usr/bin"
[[ -f $kernel_out/include/config/kernel.release ]]
mkdir -p -- "$output_dir"
output_dir=$(cd -- "$output_dir" && pwd)

export PATH="$toolchain_bin:$toolchain_aux_bin:$PATH"
toolchain_lib="$toolchain_root/usr/lib/x86_64-linux-gnu"
if [[ ! -d $toolchain_lib ]]; then
    toolchain_lib="$toolchain_root/lib/x86_64-linux-gnu"
fi
toolchain_lib="$toolchain_lib:$toolchain_root/usr/lib/llvm-19/lib"
export LD_LIBRARY_PATH="$toolchain_lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LLVM=1
export LLVM_IAS=1

build_module() {
    local name=$1
    local source_dir="$repo_root/modules/$name"
    local build_dir="$output_dir/.build/$name"

    mkdir -p -- "$build_dir"
    cp -- "$source_dir"/*.c "$source_dir"/Makefile "$build_dir"/
    make -C "$kernel_src" O="$kernel_out" M="$build_dir" \
        ARCH=arm64 LLVM=-19 CC=clang-19 CONFIG_MODULE_SIG_ALL=n modules
    cp -- "$build_dir"/*.ko "$output_dir/"
}

build_module charger
build_module sensors
bash "$repo_root/modules/sensors/pack.sh" \
    "$output_dir/martini_ssc.ko" "$output_dir/martini-ssc-module.zip"

printf 'Kernel release: %s\n' "$(cat "$kernel_out/include/config/kernel.release")"
sha256sum "$output_dir/martini_chg_v2.ko" "$output_dir/martini_ssc.ko" \
    "$output_dir/martini-ssc-module.zip"
