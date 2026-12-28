// SPDX-License-Identifier: GPL-2.0-only
/*
 * FocalTech FT3518 I2C Multi-Touch Controller Driver for Linux 6.18 GKI 2.0
 * Target: Realme GT 5G (RMX2202 / cupid20627, SM8350)
 *
 * Designed for universal SM8350 DLKM coexistence: uses module_i2c_driver()
 * so module_init() always returns 0 on devices without a matching DT node
 * (e.g., OnePlus 9RT, OPPO Find X3 Pro).
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/regulator/consumer.h>

#define FT3518_MAX_POINTS	10
#define FT3518_POINT_LEN	6
#define FT3518_TOUCH_BUF_LEN	(3 + FT3518_MAX_POINTS * FT3518_POINT_LEN)

#define FT3518_REG_TD_STATUS	0x02
#define FT3518_REG_CHIP_ID_L	0x9F
#define FT3518_REG_CHIP_ID_H	0xA3
#define FT3518_REG_POWER_MODE	0xA5
#define FT3518_POWER_SLEEP	0x03

#define FT3518_EVENT_DOWN	0x00
#define FT3518_EVENT_UP		0x01
#define FT3518_EVENT_CONTACT	0x02

struct ft3518_data {
	struct i2c_client *client;
	struct input_dev *input;
	struct gpio_desc *reset_gpio;
	struct regulator *vdd;
	struct regulator *vio;
	struct touchscreen_properties prop;
	u32 max_x;
	u32 max_y;
};

static int ft3518_i2c_read(struct i2c_client *client, u8 reg, u8 *buf, int len)
{
	struct i2c_msg msgs[2] = {
		{
			.addr = client->addr,
			.flags = 0,
			.len = 1,
			.buf = &reg,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = len,
			.buf = buf,
		},
	};
	int ret;

	ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
	if (ret < 0)
		return ret;
	return (ret == ARRAY_SIZE(msgs)) ? 0 : -EIO;
}

static int ft3518_i2c_write_reg(struct i2c_client *client, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msg = {
		.addr = client->addr,
		.flags = 0,
		.len = sizeof(buf),
		.buf = buf,
	};
	int ret;

	ret = i2c_transfer(client->adapter, &msg, 1);
	if (ret < 0)
		return ret;
	return (ret == 1) ? 0 : -EIO;
}

static void ft3518_hw_reset(struct ft3518_data *ts)
{
	if (!ts->reset_gpio)
		return;

	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	msleep(20);
	gpiod_set_value_cansleep(ts->reset_gpio, 0);
	msleep(200);
}

static irqreturn_t ft3518_irq_handler(int irq, void *dev_id)
{
	struct ft3518_data *ts = dev_id;
	u8 buf[FT3518_TOUCH_BUF_LEN];
	int ret, i, num_points;

	ret = ft3518_i2c_read(ts->client, 0x00, buf, sizeof(buf));
	if (ret < 0) {
		dev_err_ratelimited(&ts->client->dev,
				    "failed to read touch data: %d\n", ret);
		return IRQ_HANDLED;
	}

	num_points = buf[FT3518_REG_TD_STATUS] & 0x0F;
	if (num_points > FT3518_MAX_POINTS)
		num_points = FT3518_MAX_POINTS;

	for (i = 0; i < FT3518_MAX_POINTS; i++) {
		u8 *p = &buf[3 + i * FT3518_POINT_LEN];
		u8 event = (p[0] >> 6) & 0x03;
		u8 id = (p[2] >> 4) & 0x0F;
		u16 x = ((p[0] & 0x0F) << 8) | p[1];
		u16 y = ((p[2] & 0x0F) << 8) | p[3];
		u8 weight = p[4];
		u8 area = (p[5] >> 4) & 0x0F;

		if (id >= FT3518_MAX_POINTS)
			continue;

		if (event == FT3518_EVENT_DOWN || event == FT3518_EVENT_CONTACT) {
			input_mt_slot(ts->input, id);
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
			touchscreen_report_pos(ts->input, &ts->prop, x, y, true);
			input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, area ? area : 1);
			input_report_abs(ts->input, ABS_MT_PRESSURE, weight ? weight : 0x3F);
		} else if (event == FT3518_EVENT_UP) {
			input_mt_slot(ts->input, id);
			input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);

	return IRQ_HANDLED;
}

static void ft3518_regulators_disable(void *data)
{
	struct ft3518_data *ts = data;

	if (ts->vio)
		regulator_disable(ts->vio);
	if (ts->vdd)
		regulator_disable(ts->vdd);
}

static int ft3518_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct ft3518_data *ts;
	u8 chip_id_h = 0, chip_id_l = 0;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->client = client;
	i2c_set_clientdata(client, ts);

	ts->vdd = devm_regulator_get_optional(dev, "vdd");
	if (IS_ERR(ts->vdd)) {
		if (PTR_ERR(ts->vdd) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		ts->vdd = NULL;
	}

	ts->vio = devm_regulator_get_optional(dev, "vio");
	if (IS_ERR(ts->vio)) {
		if (PTR_ERR(ts->vio) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		ts->vio = NULL;
	}

	if (ts->vdd) {
		ret = regulator_enable(ts->vdd);
		if (ret)
			return dev_err_probe(dev, ret, "failed to enable vdd\n");
	}
	if (ts->vio) {
		ret = regulator_enable(ts->vio);
		if (ret) {
			if (ts->vdd)
				regulator_disable(ts->vdd);
			return dev_err_probe(dev, ret, "failed to enable vio\n");
		}
	}

	ret = devm_add_action_or_reset(dev, ft3518_regulators_disable, ts);
	if (ret)
		return ret;

	ts->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ts->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ts->reset_gpio),
				     "failed to get reset gpio\n");

	ft3518_hw_reset(ts);

	ret = ft3518_i2c_read(client, FT3518_REG_CHIP_ID_H, &chip_id_h, 1);
	if (ret < 0)
		return dev_err_probe(dev, ret, "FT3518 I2C probe failed\n");

	ft3518_i2c_read(client, FT3518_REG_CHIP_ID_L, &chip_id_l, 1);
	dev_info(dev, "FocalTech touch controller detected: chip_id=0x%02x%02x\n",
		 chip_id_h, chip_id_l);

	ts->max_x = 1080;
	ts->max_y = 2400;
	device_property_read_u32(dev, "touchscreen-size-x", &ts->max_x);
	device_property_read_u32(dev, "touchscreen-size-y", &ts->max_y);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;

	ts->input->name = "focaltech_ft3518";
	ts->input->id.bustype = BUS_I2C;
	ts->input->dev.parent = dev;

	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, ts->max_x - 1, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, ts->max_y - 1, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_PRESSURE, 0, 255, 0, 0);

	touchscreen_parse_properties(ts->input, true, &ts->prop);

	ret = input_mt_init_slots(ts->input, FT3518_MAX_POINTS,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return dev_err_probe(dev, ret, "failed to init MT slots\n");

	ret = input_register_device(ts->input);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register input device\n");

	if (client->irq <= 0)
		return dev_err_probe(dev, -EINVAL, "missing touchscreen IRQ\n");

	ret = devm_request_threaded_irq(dev, client->irq, NULL, ft3518_irq_handler,
					IRQF_ONESHOT | IRQF_TRIGGER_FALLING,
					dev_name(dev), ts);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request IRQ %d\n",
				     client->irq);

	return 0;
}

static int ft3518_suspend(struct device *dev)
{
	struct ft3518_data *ts = dev_get_drvdata(dev);

	disable_irq(ts->client->irq);
	ft3518_i2c_write_reg(ts->client, FT3518_REG_POWER_MODE, FT3518_POWER_SLEEP);
	return 0;
}

static int ft3518_resume(struct device *dev)
{
	struct ft3518_data *ts = dev_get_drvdata(dev);

	ft3518_hw_reset(ts);
	enable_irq(ts->client->irq);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(ft3518_pm_ops, ft3518_suspend, ft3518_resume);

static const struct i2c_device_id ft3518_id[] = {
	{ "ft3518" },
	{ "focaltech-ft3518" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ft3518_id);

static const struct of_device_id ft3518_of_match[] = {
	{ .compatible = "focaltech,ft3518" },
	{ .compatible = "focaltech,fts" },
	{ }
};
MODULE_DEVICE_TABLE(of, ft3518_of_match);

static struct i2c_driver ft3518_i2c_driver = {
	.driver = {
		.name = "focaltech_ft3518",
		.of_match_table = ft3518_of_match,
		.pm = pm_sleep_ptr(&ft3518_pm_ops),
	},
	.probe = ft3518_probe,
	.id_table = ft3518_id,
};

module_i2c_driver(ft3518_i2c_driver);

MODULE_AUTHOR("ColorArchive");
MODULE_DESCRIPTION("FocalTech FT3518 I2C Multi-Touch Driver (SM8350 6.18 GKI)");
MODULE_LICENSE("GPL");
