// SPDX-License-Identifier: GPL-2.0-only
/* OnePlus 9RT SSC board configuration, sensor rails and slow timer. */
#include <clocksource/arm_arch_timer.h>
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/math64.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <linux/remoteproc.h>
#include <linux/soc/qcom/smem.h>
#include <linux/uaccess.h>

#define DSPS_READ_SLOW_TIMER _IOR('d', 3, unsigned int *)
#define DSPS_READ_SLOW_TIMER32 _IOR('d', 3, u32)

static struct regulator *sensor_vdd;
static struct regulator *sensor_vddio;

/* SM8350 Oplus sensor_info ABI shared with the SLPI firmware. */
#define SMEM_SENSOR 130
#define SSC_USE_REGISTRY 0xff

struct martini_sensor_hw {
	u8 name, bus, direction, irq;
	s32 reg[10];
	s32 parameter[25];
	s32 feature[10];
};

struct martini_sensor_info {
	s32 magic;
	struct {
		s32 id;
		struct martini_sensor_hw hw[3];
	} sensor[11];
	struct {
		s32 id;
		s32 parameter[15];
		s32 feature[5];
	} algorithm[8];
};

static_assert(sizeof(struct martini_sensor_hw) == 184);
static_assert(offsetof(struct martini_sensor_info, sensor[0].hw[0]) == 8);
static_assert(offsetof(struct martini_sensor_info, algorithm) == 6120);
static_assert(sizeof(struct martini_sensor_info) == 6792);

/* Thresholds in the order used by parse_proximity_sensor_dts(). */
#define MARTINI_PROX_THRESHOLDS { \
	300, 400, 650, 1050, 300, 400, 1800, 2000, 0, 1850, 5, \
	400, 100, 2000, 70, 5000, 1000, 60000, 0, 65535, 2000, 20, 3000 \
}

/* Project 20820, martini-common.dtsi oplus,sensor-devinfo. */
static const struct martini_sensor_info martini_board = {
	.sensor[0].hw[0] = {
		.name = 0x20, /* ICM4X6XX */
		.bus = SSC_USE_REGISTRY,
		.direction = 4,
		.irq = SSC_USE_REGISTRY,
		.feature[0] = 1, /* use-sois */
	},
	.sensor[2] = {
		.id = 2,
		/* Soft iron matrices contain alternating magnitude and sign. */
		.hw[0] = {
			.name = 2, /* MMC5603 */
			.bus = SSC_USE_REGISTRY,
			.direction = 2,
			.irq = SSC_USE_REGISTRY,
			.parameter = { 9998, 0, 15, 1, 138, 1, 310, 0, 8586, 0,
				       63, 0, 277, 0, 295, 1, 10062, 0 },
		},
		.hw[1] = {
			.name = 1, /* AK09918 */
			.bus = SSC_USE_REGISTRY,
			.direction = 2,
			.irq = SSC_USE_REGISTRY,
			.parameter = { 10566, 0, 125, 0, 50, 1, 444, 0, 9173, 0,
				       274, 1, 17, 0, 172, 0, 10089, 0 },
		},
	},
	.sensor[3] = {
		.id = 3,
		.hw[0] = {
			.name = 0x10, /* MN78911 */
			.bus = 5, .direction = SSC_USE_REGISTRY, .irq = 89,
			.parameter[6] = 1001,
			.feature = { 1, 1, 0, 145, 0, 10, 1057 },
		},
		.hw[1] = {
			.name = 1, /* STK33502 */
			.bus = 5, .direction = SSC_USE_REGISTRY, .irq = 89,
			.parameter[6] = 1001,
			.feature = { 1, 1, 0, 160, 0, 10, 1057, 0, 0, 3 },
		},
	},
	.sensor[4] = {
		.id = 4,
		.hw[0] = {
			.name = 0x10,
			.bus = 5, .direction = SSC_USE_REGISTRY, .irq = 89,
			.parameter = MARTINI_PROX_THRESHOLDS,
			.feature[0] = 1,
		},
		.hw[1] = {
			.name = 1,
			.bus = 5, .direction = SSC_USE_REGISTRY, .irq = 89,
			.reg = { 8, 0x01, 0x31, 0x03, 0x60, 0x05, 0x4d, 0xdb, 0x00 },
			.parameter = MARTINI_PROX_THRESHOLDS,
			.feature = { 1, 5000, 1 },
		},
	},
	.sensor[5] = {
		.id = 5,
		.hw[0] = {
			.name = 2, /* SX9331 */
			.bus = SSC_USE_REGISTRY, .direction = SSC_USE_REGISTRY, .irq = 80,
			.reg = { 1, 2, 3, 4, 5, 30001, 30002, 30003, 30004, 30005 },
			.feature[0] = 3, /* channel count */
		},
	},
	.sensor[7] = {
		.id = 7,
		.hw[0] = {
			.name = 1, /* TCS3408 rear ALS, RGB and flicker */
			.bus = 1, .direction = SSC_USE_REGISTRY, .irq = SSC_USE_REGISTRY,
			.parameter[0] = 3, /* rear color matrix */
			.feature = { 1, 0x7, 0, 25, 2 },
		},
	},
	.algorithm[1] = {
		.id = 1, /* lux_aod */
		.parameter = { 12, 50, 0 }, /* low, high, front ambient light */
	},
};

static int martini_ssc_board_info(void)
{
	struct martini_sensor_info *info;
	struct device_node *node;
	struct rproc *slpi;
	size_t size;
	int ret = 0;

	node = of_find_compatible_node(NULL, NULL, "qcom,sm8350-slpi-pas");
	if (!node)
		return -ENODEV;
	slpi = rproc_get_by_phandle(node->phandle);
	of_node_put(node);
	if (!slpi)
		return -EPROBE_DEFER;

	/* Serialize against the Android boot request and never update a live DSP. */
	mutex_lock(&slpi->lock);
	if (slpi->state != RPROC_OFFLINE) {
		ret = -EBUSY;
		goto out;
	}
	info = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_SENSOR, &size);
	if (IS_ERR(info)) {
		ret = PTR_ERR(info);
		goto out;
	}
	if (size != sizeof(*info)) {
		ret = -EMSGSIZE;
		goto out;
	}
	if (memchr_inv(info, 0, size) && memcmp(info, &martini_board, size)) {
		ret = -EEXIST;
		goto out;
	}
	memcpy(info, &martini_board, size);
	wmb();
	pr_info("martini_ssc: SMEM board info ready before SLPI boot (%zu bytes)\n", size);
out:
	mutex_unlock(&slpi->lock);
	rproc_put(slpi);
	return ret;
}

static long martini_ssc_ioctl(struct file *file, unsigned int cmd,
			      unsigned long arg)
{
	if (cmd != DSPS_READ_SLOW_TIMER && cmd != DSPS_READ_SLOW_TIMER32)
		return -ENOTTY;

	return put_user((u32)div_u64(arch_timer_read_counter() << 4, 0x249f),
			(u32 __user *)arg);
}

static const struct file_operations martini_ssc_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = martini_ssc_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static struct miscdevice martini_ssc_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "sensors",
	.mode = 0660,
	.fops = &martini_ssc_fops,
};

static int __init martini_ssc_init(void)
{
	int ret;

	if (!of_machine_is_compatible("oneplus,martini"))
		return -ENODEV;

	/* Same PM8350C rails as the stock martini-common.dtsi. Use the
	 * board's configured voltages, shared with the touch/NFC consumers.
	 */
	sensor_vdd = regulator_get_optional(NULL, "pm8350c_l7");
	if (IS_ERR(sensor_vdd))
		return PTR_ERR(sensor_vdd);
	sensor_vddio = regulator_get_optional(NULL, "pm8350c_l8");
	if (IS_ERR(sensor_vddio)) {
		ret = PTR_ERR(sensor_vddio);
		goto put_vdd;
	}
	ret = regulator_enable(sensor_vdd);
	if (ret)
		goto put_vddio;
	msleep(10);
	ret = regulator_enable(sensor_vddio);
	if (ret)
		goto disable_vdd;
	ret = misc_register(&martini_ssc_dev);
	if (ret)
		goto disable_vddio;
	ret = martini_ssc_board_info();
	if (ret)
		pr_warn("martini_ssc: sensor board info skipped: %d\n", ret);
	pr_info("martini_ssc: sensor rails enabled, VDD=%d uV, VDDIO=%d uV\n",
		regulator_get_voltage(sensor_vdd),
		regulator_get_voltage(sensor_vddio));
	return 0;

disable_vddio:
	regulator_disable(sensor_vddio);
disable_vdd:
	regulator_disable(sensor_vdd);
put_vddio:
	regulator_put(sensor_vddio);
put_vdd:
	regulator_put(sensor_vdd);
	return ret;
}

static void __exit martini_ssc_exit(void)
{
	misc_deregister(&martini_ssc_dev);
	regulator_disable(sensor_vddio);
	regulator_disable(sensor_vdd);
	regulator_put(sensor_vddio);
	regulator_put(sensor_vdd);
}

module_init(martini_ssc_init);
module_exit(martini_ssc_exit);
MODULE_DESCRIPTION("OnePlus 9RT SSC sensor supply and timer compatibility");
MODULE_LICENSE("GPL");
