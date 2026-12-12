// SPDX-License-Identifier: GPL-2.0-only
/* OnePlus 9RT sensor rails and the Qualcomm SSC slow-timer ABI. */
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
#include <linux/uaccess.h>

#define DSPS_READ_SLOW_TIMER _IOR('d', 3, unsigned int *)
#define DSPS_READ_SLOW_TIMER32 _IOR('d', 3, u32)

static struct regulator *sensor_vdd;
static struct regulator *sensor_vddio;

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
