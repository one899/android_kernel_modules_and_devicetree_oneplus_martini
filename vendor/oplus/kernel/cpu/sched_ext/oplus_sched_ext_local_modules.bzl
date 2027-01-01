load("//build/kernel/oplus:oplus_modules_define.bzl", "define_oplus_ddk_module", "oplus_ddk_get_kernel_version", "oplus_ddk_get_target", "oplus_ddk_get_variant", "bazel_support_platform")
load("//build/kernel/oplus:oplus_modules_dist.bzl", "ddk_copy_to_dist_dir")
load("//build/kernel/kleaf:kernel.bzl", "ddk_headers")


def define_oplus_sched_ext_local_modules():
    target = oplus_ddk_get_target()
    variant  = oplus_ddk_get_variant()
    kernel_build_variant = "{}_{}".format(target, variant)
    kernel_version = oplus_ddk_get_kernel_version()
    device_modules = "kernel_device_modules-{}".format(kernel_version)
    sched_ext_header_deps = [
        "//vendor/oplus/kernel/cpu:sched_assist_headers",
    ]

    kconfig = None
    defconfig = None
    if bazel_support_platform == "qcom" :
        sched_ext_ko_deps = [
            "//vendor/oplus/kernel/cpu:oplus_bsp_sched_assist",
            "//vendor/oplus/kernel/synchronize:oplus_locking_strategy",
            "//soc-repo:{}/drivers/cpuidle/governors/qcom_lpm".format(kernel_build_variant),
            "//soc-repo:{}/drivers/soc/qcom/minidump".format(kernel_build_variant),
        ]

    define_oplus_ddk_module(
        name = "oplus_bsp_sched_ext",
        srcs = [],
        kconfig = kconfig,
        defconfig = defconfig,
        conditional_srcs = {
            "CONFIG_HMBIRD_SCHED_BPF": {
                True: native.glob([
                    "sched_ext/*.c",
                    "sched_ext/*.h",
                    "sched_ext/hmbird_II/*.c",
                    "sched_ext/hmbird_II/*.h",
                    "sched_ext/hmbird_CameraScene/*.c",
                    "sched_ext/hmbird_CameraScene/*.h",
                ]),
            },
        },
        includes = ["sched_ext"],
        copts = [
            "-mno-outline-atomics",
            "-Wno-error=missing-prototypes",
        ],
        conditional_defines = {
            "qcom": ["CONFIG_OPLUS_SYSTEM_KERNEL_QCOM"],
        },
        ko_deps = sched_ext_ko_deps,
        header_deps = sched_ext_header_deps,
        generate_btf = True,
    )

    ddk_headers(
        name = "sched_ext_headers",
        hdrs  = native.glob([
            "**/*.h",
        ]),
        includes = ["."],
    )
