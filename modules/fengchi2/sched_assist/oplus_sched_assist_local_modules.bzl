load("//build/kernel/oplus:oplus_modules_define.bzl", "define_oplus_ddk_module", "oplus_ddk_get_kernel_version", "oplus_ddk_get_target", "oplus_ddk_get_variant", "bazel_support_platform")
load("//build/kernel/oplus:oplus_modules_dist.bzl", "ddk_copy_to_dist_dir")
load("//build/kernel/kleaf:kernel.bzl", "ddk_headers")

def define_oplus_sched_assist_local_modules():
    target = oplus_ddk_get_target()
    variant  = oplus_ddk_get_variant()
    kernel_build_variant = "{}_{}".format(target, variant)
    kernel_version = oplus_ddk_get_kernel_version()

    if bazel_support_platform == "qcom" :
        ko_deps = [
        ]
        copts = ["-Wno-error=missing-prototypes",
        ]
        kconfig = None
        defconfig = None
        ddk_config = "//soc-repo:{}_config".format(kernel_build_variant)

    define_oplus_ddk_module(
        name = "oplus_bsp_sched_assist",
        srcs = native.glob([
            "**/**/*.h",
            "sched/sched_assist/sa_common.c",
        ]),
        local_defines = ["CONFIG_OPLUS_FEATURE_BAN_APP_SET_AFFINITY"],
        ko_deps = ko_deps,
        copts = copts,
        includes = ["."],
        kconfig = kconfig,
        defconfig = defconfig,
        config = ddk_config,
        header_deps = [":sched_assist_headers"],
    )
