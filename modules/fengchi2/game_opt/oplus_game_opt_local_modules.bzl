load("//build/kernel/kleaf:kernel.bzl", "ddk_headers")
load("//build/kernel/oplus:oplus_modules_define.bzl", "define_oplus_ddk_module", "get_all_variants", "oplus_ddk_get_kernel_version", "oplus_ddk_get_target", "bazel_support_platform")
load("//build/kernel/oplus:oplus_modules_dist.bzl", "ddk_copy_to_dist_dir")

def define_oplus_game_opt_local_modules():
    platform_target = oplus_ddk_get_target()
    kernel_version = oplus_ddk_get_kernel_version()
    build_variants = get_all_variants() if bazel_support_platform == "qcom" else [(None, None)]

    for build_target, build_variant in build_variants:
        srcs = [
            "game_opt/cpu_load.c",
            "game_opt/cpufreq_limits.c",
            "game_opt/debug.c",
            "game_opt/early_detect.c",
            "game_opt/game_ctrl.c",
            "game_opt/rt_info.c",
            "game_opt/task_load_track.c",
            "game_opt/task_util.c",
            "game_opt/multi_task_util.c",
            "game_opt/multi_rt_info.c",
            "game_opt/yield_opt.c",
            "game_opt/frame_load.c",
            "game_opt/frame_sync.c",
            "game_opt/task_boost/heavy_task_boost.c",
            "game_opt/task_boost/boost_proc.c",
            "game_opt/oem_data/game_oem_data.c",
            "game_opt/critical_task_boost.c",
            "game_opt/hybrid_frame_sync.c",
            "game_opt/game_sysctl.c",
            "game_opt/rwsem_opt.c",
            "game_opt/gpu_ctrl/gpu_ctrl.c",
            "game_opt/gpu_ctrl/gpu_ctrl_policy.c",
        ] + native.glob(["game_opt/**/*.h"])

        if bazel_support_platform == "qcom":
            target_variant = "{}_{}".format(build_target, build_variant)
            module_name = "{}_oplus_bsp_game_opt".format(target_variant)
            ddk_config = "//vendor/qcom/opensource/graphics-kernel:{}_msm_kgsl_config".format(target_variant)
            copts = ["-Wno-error=missing-prototypes"]
            header_deps = [
                "//vendor/qcom/opensource/graphics-kernel:kgsl_gameopt_headers",
            ]
            ko_deps = [
                "//vendor/qcom/opensource/graphics-kernel:{}_msm_kgsl".format(target_variant),
                "//soc-repo:{}/drivers/soc/qcom/mpam/cpu_mpam".format(target_variant),
            ]
            srcs.append("game_opt/gpu_ctrl/gpu_ctrl_qcom.c")
            if build_target == "art":
                copts.append("-DUTIL_CYCLE_CAL")
                srcs.append("game_opt/cpu_cycle_qcom.c")

        define_oplus_ddk_module(
            name = module_name,
            out = "oplus_bsp_game_opt.ko",
            srcs = srcs,
            includes = ["."],
            config = ddk_config,
            copts = copts,
            ko_deps = ko_deps,
            header_deps = header_deps + [
                "//vendor/oplus/kernel/cpu:sched_assist_headers",
            ],
            conditional_defines = {
                "qcom": ["CONFIG_OPLUS_SYSTEM_KERNEL_QCOM"],
            },
            target = build_target,
            variant = build_variant,
        )
