// SPDX-License-Identifier: GPL-2.0-only
/*
 * Martini (OnePlus 9RT / SM8350) GKI 2.0 vendor_dlkm SVOOC / oplus_chg_v2
 * driver for ColorOS 17 on Linux 6.18.
 *
 * Implements the exact OnePlus 9RT ADSP VOOCPHY PMIC-GLINK handshake:
 *  - BATT_SET(29, match_temp)     : oplus_adsp_voocphy_set_match_temp
 *  - BATT_SET(28, current_level)  : oplus_adsp_voocphy_set_current_level
 *  - USB_SET(13, 1)               : oplus_adsp_voocphy_enable
 *  - BATT_SET(25, 5000)           : oplus_chg_set_pdo_5v (fallback if needed)
 *  - BATT_SET(39, chg_en)         : oplus_chg_status_send_adsp_work (0x59)
 *  - USB_GET(12) / USB_GET(22)    : voocphy_status & fast_type (0x47)
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/kernfs.h>
#include <linux/mutex.h>
#include <linux/completion.h>
#include <linux/workqueue.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include <linux/rpmsg.h>
#include <linux/slab.h>
#include <linux/kmod.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/i2c.h>
#include <linux/phy/phy.h>
#include <linux/soc/qcom/pdr.h>
#include <linux/soc/qcom/pmic_glink.h>

#define GET_CHG_ULOG_REQ		0x18
#define MAX_ULOG_SIZE			8192

struct ulog_req_msg {
	struct pmic_glink_hdr hdr;
	__le32 log_size;
};

struct ulog_resp_msg {
	struct pmic_glink_hdr hdr;
	char buf[MAX_ULOG_SIZE];
};

#define BATTMGR_NOTIFICATION		0x07
#define BATTMGR_BAT_PROPERTY_GET	0x30
#define BATTMGR_BAT_PROPERTY_SET	0x31
#define BATTMGR_USB_PROPERTY_GET	0x32
#define BATTMGR_USB_PROPERTY_SET	0x33

/* Verified OnePlus 9RT ADSP BATTMGR property IDs */
#define MARTINI_BATT_VOLT_MAX		8
#define MARTINI_BATT_CHG_EN		24
#define MARTINI_BATT_SET_PDO		25
#define MARTINI_BATT_SET_QC		26
#define MARTINI_BATT_SET_CURRENT_LEVEL	28
#define MARTINI_BATT_SET_MATCH_TEMP	29
#define MARTINI_BATT_SET_FULL_PARA_QBG	37
#define MARTINI_BATT_SEND_CHG_STATUS	39

#define MARTINI_USB_ONLINE		0
#define MARTINI_USB_VOLT_NOW		1
#define MARTINI_USB_CURR_NOW		3
#define MARTINI_USB_VOOCPHY_STATUS	12
#define MARTINI_USB_VOOCPHY_ENABLE	13
#define MARTINI_USB_OTG_SWITCH		14
#define MARTINI_USB_OTG_ONLINE		15
#define MARTINI_USB_FAST_TYPE		22
#define MARTINI_USB_VOOCPHY_RESET_AGAIN	24

#define FAST_NOTIFY_PRESENT		1
#define FAST_NOTIFY_ONGOING		2

struct battmgr_prop_req {
	struct pmic_glink_hdr hdr;
	__le32 battery;
	__le32 property;
	__le32 value;
};

struct battmgr_prop_resp {
	struct pmic_glink_hdr hdr;
	__le32 property;
	__le32 value;
	__le32 result;
};

struct battmgr_notif_msg {
	struct pmic_glink_hdr hdr;
	__le32 notification;
};

struct martini_chg_v2 {
	struct device *dev;
	struct pmic_glink_client *client;
	struct mutex lock;
	struct completion ack;
	u32 wait_opcode;
	u32 wait_prop;
	u32 last_val;
	u32 last_res;
	bool waiting;
	bool pd_svooc_detected;
	u32 last_vooc_status;
	u32 last_fast_type;
	struct delayed_work init_work;
	struct work_struct pd_svooc_work;
	struct delayed_work pd_svooc_fallback_work;
	struct work_struct vooc_status_work;
	struct work_struct chg_status_work;
	struct work_struct cable_work;
	struct notifier_block psy_nb;
	struct workqueue_struct *wq;
	int online;
	u32 float_voltage_mv;
	struct power_supply *usb_psy;
	enum power_supply_type original_usb_type;
};

static struct platform_device *g_child_pdev;
static struct martini_chg_v2 *g_chg;
static struct rpmsg_device *g_ulog_rpdev;
static struct completion g_ulog_done;
static char *g_ulog_buf;
static size_t g_ulog_len;
static struct kobject *chg_v2_kobj;
static struct power_supply *g_bat_psy;
static struct power_supply *g_usb_psy;
static bool g_volt_min_created;
static bool g_batt_ext_created;
static bool g_usb_ext_created;
static int mmi_charging_enable = 1;
static int cool_down;
static int otg_switch;
static struct kobject *chg_common_kobj;
static struct kobject *chg_class_kobj;
static struct kobject *chg_virtual_kobj;
static const struct device_attribute *original_fast_charge_attr;
static bool chg_common_link_created;

struct martini_shell_tz {
	const char *name;
	const char *aux_tz_name;
	int batt_weight;
	int aux_weight;
	int cached_temp;
	struct thermal_zone_device *tzd;
};

static struct martini_shell_tz g_shell_tzs[] = {
	{ "shell_back",  "pm8350b-thermal", 7, 3, 30000, NULL },
	{ "shell_front", "pm8350c-thermal", 6, 4, 30000, NULL },
	{ "shell_frame", "pm8350-thermal",  5, 5, 30000, NULL },
};

static int g_pm8350b_temp_mc = 30000;
static struct delayed_work g_shell_tz_work;
static atomic_t g_shell_tz_active = ATOMIC_INIT(0);

static const struct thermal_trip g_shell_trips[] = {
	{ .temperature = 40000, .hysteresis = 1000, .type = THERMAL_TRIP_PASSIVE },
	{ .temperature = 44000, .hysteresis = 1000, .type = THERMAL_TRIP_PASSIVE },
	{ .temperature = 48000, .hysteresis = 1000, .type = THERMAL_TRIP_HOT },
	{ .temperature = 55000, .hysteresis = 1000, .type = THERMAL_TRIP_CRITICAL },
};

struct martini_adapter {
	u8 first;
	u8 last;
	u8 protocol;
	u8 watts;
};

/* 5.4 oplus_warp.c adapter_id_table, capped by the 9RT's 65 W rating.
 * ColorOS common/protocol_type uses 1 for VOOC and 2 for SuperVOOC.
 * Wattage describes the identified adapter capability, not measured input.
 */
static const struct martini_adapter martini_adapters[] = {
	{ 0x11, 0x12, 2, 50 },
	{ 0x13, 0x13, 1, 20 },
	{ 0x14, 0x14, 2, 65 },
	{ 0x19, 0x19, 1, 30 },
	{ 0x21, 0x21, 2, 50 },
	{ 0x29, 0x29, 1, 30 },
	{ 0x31, 0x31, 2, 50 },
	{ 0x33, 0x33, 2, 50 },
	{ 0x41, 0x41, 1, 30 },
	{ 0x42, 0x46, 1, 0 },
	{ 0x49, 0x4e, 1, 0 },
	{ 0x61, 0x61, 2, 65 },
	{ 0x62, 0x66, 2, 0 },
	{ 0x69, 0x6e, 2, 0 },
};

static int chg_v2_attach_ui_attrs(void);
static void chg_v2_detach_ui_attrs(void);

static int chg_v2_req_prop(struct martini_chg_v2 *chg, u32 opcode, u32 prop,
			   u32 value, u32 *out_val, u32 *out_res)
{
	struct battmgr_prop_req req = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(opcode),
		.battery = cpu_to_le32(0),
		.property = cpu_to_le32(prop),
		.value = cpu_to_le32(value),
	};
	unsigned long left;
	int ret;

	if (!chg || !chg->client)
		return -ENODEV;

	mutex_lock(&chg->lock);
	chg->wait_opcode = opcode;
	chg->wait_prop = prop;
	chg->last_val = 0;
	chg->last_res = 0xffffffff;
	chg->waiting = true;
	reinit_completion(&chg->ack);

	ret = pmic_glink_send(chg->client, &req, sizeof(req));
	if (ret < 0) {
		chg->waiting = false;
		mutex_unlock(&chg->lock);
		return ret;
	}

	left = wait_for_completion_timeout(&chg->ack, msecs_to_jiffies(1000));
	chg->waiting = false;
	if (!left) {
		mutex_unlock(&chg->lock);
		return -ETIMEDOUT;
	}

	if (out_val)
		*out_val = chg->last_val;
	if (out_res)
		*out_res = chg->last_res;
	ret = chg->last_res ? -EREMOTEIO : 0;
	mutex_unlock(&chg->lock);
	return ret;
}

static int chg_v2_get_batt_temp(void)
{
	struct power_supply *psy;
	union power_supply_propval pval;
	int temp = 280;

	psy = power_supply_get_by_name("battery");
	if (psy) {
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &pval) == 0)
			temp = pval.intval;
		power_supply_put(psy);
	}
	return temp;
}

static void chg_v2_notify_psy_changed(void)
{
	struct power_supply *psy;

	psy = power_supply_get_by_name("battery");
	if (psy) {
		power_supply_changed(psy);
		power_supply_put(psy);
	}
	psy = power_supply_get_by_name("usb");
	if (psy) {
		power_supply_changed(psy);
		power_supply_put(psy);
	}
}

static void chg_v2_update_usb_type(struct martini_chg_v2 *chg)
{
	struct power_supply_desc *desc;
	union power_supply_propval usb_type;
	enum power_supply_type type;
	int ret;

	if (!chg->usb_psy) {
		chg->usb_psy = power_supply_get_by_name("usb");
		if (!chg->usb_psy)
			return;
		chg->original_usb_type = chg->usb_psy->desc->type;
	}
	ret = power_supply_get_property(chg->usb_psy,
					POWER_SUPPLY_PROP_USB_TYPE, &usb_type);
	if (ret)
		return;

	switch (usb_type.intval) {
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_ACA:
	case POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID:
		type = POWER_SUPPLY_TYPE_USB_DCP;
		break;
	case POWER_SUPPLY_USB_TYPE_CDP:
		type = POWER_SUPPLY_TYPE_USB_CDP;
		break;
	case POWER_SUPPLY_USB_TYPE_PD:
	case POWER_SUPPLY_USB_TYPE_PD_DRP:
	case POWER_SUPPLY_USB_TYPE_PD_PPS:
		type = POWER_SUPPLY_TYPE_USB_PD;
		break;
	default:
		type = POWER_SUPPLY_TYPE_USB;
		break;
	}
	/* Martini qcom_battmgr allocates its stock_descs with devm_kmalloc_array.
	 * Match the stock charger's mutable type so legacy Health sees USB_DCP.
	 */
	desc = (struct power_supply_desc *)chg->usb_psy->desc;
	if (READ_ONCE(desc->type) == type)
		return;
	WRITE_ONCE(desc->type, type);
	pr_info("martini_chg_v2: USB subtype=%d supply type=%d\n",
		usb_type.intval, type);
	power_supply_changed(chg->usb_psy);
}

static void chg_v2_restore_charge_limits(struct martini_chg_v2 *chg)
{
	struct power_supply *psy;
	union power_supply_propval limit, temp, online;
	u32 float_voltage_mv, val, res;
	int ret;

	if (!mmi_charging_enable)
		return;
	psy = power_supply_get_by_name("usb");
	if (!psy)
		return;
	ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &online);
	power_supply_put(psy);
	if (ret || !online.intval)
		return;

	psy = power_supply_get_by_name("battery");
	if (!psy)
		return;
	ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &temp);
	if (ret)
		goto put_battery;
	/* Stock 9RT DT specifies 4435 mV/cell in the normal band and
	 * 4130 mV/cell in the warm band. ADSP retains VOOC thermal control.
	 * A failed temperature read must never select the normal-band target.
	 */
	if (temp.intval >= 160 && temp.intval < 450)
		float_voltage_mv = 8870;
	else if (temp.intval >= 450 && temp.intval < 530)
		float_voltage_mv = 8260;
	else
		goto put_battery;
	if (chg->float_voltage_mv == float_voltage_mv)
		goto put_battery;

	/* Restore the current cooling vote once after attachment/reset.
	 * Temperature transitions must not replace a more recent FCC vote.
	 */
	if (!chg->float_voltage_mv) {
		ret = power_supply_get_property(psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT, &limit);
		if (!ret)
			ret = power_supply_set_property(psy,
					POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT, &limit);
		if (ret)
			goto put_battery;
	}
	power_supply_put(psy);
	/* GET reports the maximum capability, not the programmed FV vote.
	 * Stock smbchg_float_voltage_set sends the two-cell target in mV.
	 */
	ret = chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			      MARTINI_BATT_VOLT_MAX, float_voltage_mv, &val, &res);
	if (!ret)
		chg->float_voltage_mv = float_voltage_mv;
	pr_info("martini_chg_v2: two-cell FV=%umV temp=%d ret=%d\n",
		float_voltage_mv, temp.intval, ret);
	return;

put_battery:
	power_supply_put(psy);
}

static int chg_v2_adsp_cool_down(int lv)
{
	int temp = chg_v2_get_batt_temp();

	if (lv <= 0)
		return 0;
	/* On 9RT ADSP VOOCPHY, cool_down=0 is unlimited and cool_down=1 maps to
	 * ap_curr=10 (1.0A lowest floor). Let ADSP's native temp_range curve
	 * [0-50-120-160-250-430-520] govern smoothly below 45C, and cap at
	 * 1.0A (level 1) at >=45C for thermal safety.
	 */
	if (temp < 450)
		return 0;
	return 1;
}

static void chg_v2_sync_adsp_voocphy(struct martini_chg_v2 *chg, const char *reason)
{
	int temp = chg_v2_get_batt_temp();
	int adsp_cd = chg_v2_adsp_cool_down(READ_ONCE(cool_down));
	u32 val = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0;
	u32 full_para = (4450U << 16) | 300U;
	int e1, e2, e3, e4;

	chg_v2_restore_charge_limits(chg);
	e4 = chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			     MARTINI_BATT_SET_FULL_PARA_QBG, full_para, &val, &r4);
	e1 = chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			     MARTINI_BATT_SET_MATCH_TEMP, (u32)temp, &val, &r1);
	e2 = chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			     MARTINI_BATT_SET_CURRENT_LEVEL, (u32)adsp_cd, &val, &r2);
	e3 = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_SET,
			     MARTINI_USB_VOOCPHY_ENABLE, 1, &val, &r3);

	pr_info("martini_chg_v2: sync(%s) temp=%d cool=%d(adsp=%d) -> qbg(%d/%#x) match(%d/%#x) curr(%d/%#x) en(%d/%#x)\n",
		reason, temp, READ_ONCE(cool_down), adsp_cd, e4, r4, e1, r1, e2, r2, e3, r3);
}

static ssize_t voltage_min_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct power_supply *psy;
	union power_supply_propval pval;
	int ret;

	/* Stock SM8350 gauge operations use this reading for both cell nodes. */
	psy = power_supply_get_by_name("battery");
	if (!psy)
		return -ENODEV;
	ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pval);
	power_supply_put(psy);
	if (ret)
		return ret;
	if (pval.intval <= 0)
		return -ENODATA;
	return sysfs_emit(buf, "%d\n", pval.intval);
}

static DEVICE_ATTR_RO(voltage_min);

static int chg_v2_ui_state(unsigned int *protocol, unsigned int *watts)
{
	struct martini_chg_v2 *chg = READ_ONCE(g_chg);
	union power_supply_propval battery_status, health;
	u32 online, status, adapter, result;
	unsigned int i;
	int ret;

	*protocol = 0;
	*watts = 0;
	if (!chg || !g_bat_psy)
		return -ENODEV;
	ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
			      MARTINI_USB_ONLINE, 0, &online, &result);
	if (ret || !online)
		return ret;
	ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
			      MARTINI_USB_VOOCPHY_STATUS, 0, &status, &result);
	if (ret)
		return ret;
	adapter = (status >> 8) & 0x7f;
	status &= 0xff;
	/* Stock keeps its logo for fast-to-normal, warm and dummy states. */
	switch (status) {
	case FAST_NOTIFY_PRESENT:
	case FAST_NOTIFY_ONGOING:
	case 4: /* FAST_NOTIFY_FULL: fast charging falls back to normal. */
	case 6: /* FAST_NOTIFY_BATT_TEMP_OVER: thermal fallback. */
	case 8: /* FAST_NOTIFY_DUMMY_START. */
		break;
	default:
		return 0;
	}
	ret = power_supply_get_property(g_bat_psy, POWER_SUPPLY_PROP_STATUS,
					&battery_status);
	if (ret)
		return ret;
	ret = power_supply_get_property(g_bat_psy, POWER_SUPPLY_PROP_HEALTH, &health);
	if (ret)
		return ret;
	if (!READ_ONCE(mmi_charging_enable) ||
	    battery_status.intval != POWER_SUPPLY_STATUS_CHARGING ||
	    health.intval != POWER_SUPPLY_HEALTH_GOOD)
		return 0;
	if (!adapter) {
		ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
				      MARTINI_USB_FAST_TYPE, 0, &adapter, &result);
		if (ret)
			return ret;
	}
	for (i = 0; i < ARRAY_SIZE(martini_adapters); i++) {
		if (adapter >= martini_adapters[i].first &&
		    adapter <= martini_adapters[i].last) {
			*protocol = martini_adapters[i].protocol;
			*watts = martini_adapters[i].watts;
			break;
		}
	}
	return 0;
}

/*
 * Update shell thermal caches from system_freezable_wq where NO thermal zone
 * lock is held. Calling thermal_zone_get_zone_by_name() inside .get_temp()
 * acquires thermal_list_lock while holding tz->lock, inverting lock order
 * against thermal_pm_notify_prepare/complete() (thermal_list_lock -> tz->lock)
 * and causing a deterministic AB-BA deadlock on PM_SUSPEND_PREPARE.
 */
static void martini_shell_tz_refresh_once(void)
{
	int bat_t = chg_v2_get_batt_temp() * 100;
	int i;

	for (i = 0; i < ARRAY_SIZE(g_shell_tzs); i++) {
		struct martini_shell_tz *stz = &g_shell_tzs[i];
		struct thermal_zone_device *aux_tz;
		int aux_t = 0, val = bat_t;

		if (stz->aux_tz_name) {
			aux_tz = thermal_zone_get_zone_by_name(stz->aux_tz_name);
			if (!IS_ERR(aux_tz) &&
			    thermal_zone_get_temp(aux_tz, &aux_t) == 0) {
				if (!strcmp(stz->aux_tz_name, "pm8350b-thermal"))
					WRITE_ONCE(g_pm8350b_temp_mc, aux_t);
				if ((stz->batt_weight + stz->aux_weight) > 0)
					val = (bat_t * stz->batt_weight +
					       aux_t * stz->aux_weight) /
					      (stz->batt_weight + stz->aux_weight);
			}
		}
		WRITE_ONCE(stz->cached_temp, val);
	}
}

static void martini_shell_tz_worker(struct work_struct *work)
{
	if (!atomic_read(&g_shell_tz_active))
		return;
	martini_shell_tz_refresh_once();
	if (atomic_read(&g_shell_tz_active))
		queue_delayed_work(system_freezable_wq, &g_shell_tz_work,
				   msecs_to_jiffies(2000));
}

static int martini_shell_get_temp(struct thermal_zone_device *tzd, int *temp)
{
	struct martini_shell_tz *stz = thermal_zone_device_priv(tzd);

	*temp = stz ? READ_ONCE(stz->cached_temp) : 30000;
	return 0;
}

static const struct thermal_zone_device_ops martini_shell_tz_ops = {
	.get_temp = martini_shell_get_temp,
};

static void martini_register_shell_tzs(void)
{
	int i;

	martini_shell_tz_refresh_once();
	for (i = 0; i < ARRAY_SIZE(g_shell_tzs); i++) {
		struct thermal_zone_device *tzd;

		if (g_shell_tzs[i].tzd)
			continue;
		tzd = thermal_zone_device_register_with_trips(
				g_shell_tzs[i].name,
				g_shell_trips,
				ARRAY_SIZE(g_shell_trips),
				&g_shell_tzs[i],
				&martini_shell_tz_ops,
				NULL, 0, 0);
		if (IS_ERR(tzd)) {
			pr_err("martini_chg_v2: register thermal zone %s failed: %ld\n",
			       g_shell_tzs[i].name, PTR_ERR(tzd));
			continue;
		}
		thermal_zone_device_enable(tzd);
		g_shell_tzs[i].tzd = tzd;
	}
	INIT_DELAYED_WORK(&g_shell_tz_work, martini_shell_tz_worker);
	atomic_set(&g_shell_tz_active, 1);
	queue_delayed_work(system_freezable_wq, &g_shell_tz_work,
			   msecs_to_jiffies(2000));
	pr_info("martini_chg_v2: shell thermal zones (shell_back/front/frame) registered (lock-free cache)\n");
}

static void martini_unregister_shell_tzs(void)
{
	int i;

	atomic_set(&g_shell_tz_active, 0);
	cancel_delayed_work_sync(&g_shell_tz_work);
	for (i = 0; i < ARRAY_SIZE(g_shell_tzs); i++) {
		if (g_shell_tzs[i].tzd) {
			thermal_zone_device_unregister(g_shell_tzs[i].tzd);
			g_shell_tzs[i].tzd = NULL;
		}
	}
}

static ssize_t ui_common_show(struct kobject *kobj,
			     struct kobj_attribute *attr, char *buf)
{
	unsigned int protocol, watts;
	int ret;

	if (!strcmp(attr->attr.name, "device_power"))
		return sysfs_emit(buf, "65000\n");
	ret = chg_v2_ui_state(&protocol, &watts);
	if (ret)
		return ret;
	/* Charger AIDL divides ui_power (mW) by 1000 for its wattage result. */
	if (!strcmp(attr->attr.name, "protocol_type"))
		return sysfs_emit(buf, "%u\n", protocol);
	return sysfs_emit(buf, "%u\n", watts * 1000);
}

static ssize_t fast_charge_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	unsigned int protocol, watts;
	int ret = chg_v2_ui_state(&protocol, &watts);

	if (ret)
		return ret;
	return sysfs_emit(buf, "%u\n", protocol != 0);
}

static ssize_t oplus_batt_ext_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct power_supply *psy = g_bat_psy;
	union power_supply_propval pval;
	int ret;

	if (!psy)
		return -ENODEV;
	if (!strcmp(attr->attr.name, "short_c_hw_feature"))
		return sysfs_emit(buf, "0\n");
	if (!strcmp(attr->attr.name, "short_c_hw_status")) {
		int ok = 1;

		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_PRESENT, &pval) == 0 && !pval.intval)
			ok = 0;
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_HEALTH, &pval) == 0 &&
		    pval.intval != POWER_SUPPLY_HEALTH_GOOD)
			ok = 0;
		return sysfs_emit(buf, "%d\n", ok);
	}
	if (!strcmp(attr->attr.name, "short_ic_otp_status")) {
		int ok = 1;

		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &pval) == 0 &&
		    pval.intval >= 550)
			ok = 0;
		return sysfs_emit(buf, "%d\n", ok);
	}
	if (!strcmp(attr->attr.name, "battery_notify_code") ||
	    !strcmp(attr->attr.name, "notify_code")) {
		unsigned int code = 0;

		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_TEMP, &pval) == 0) {
			if (pval.intval >= 550)
				code |= BIT(3); /* NOTIFY_BAT_OVER_TEMP */
			else if (pval.intval <= 0)
				code |= BIT(4); /* NOTIFY_BAT_LOW_TEMP */
		}
		if (power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pval) == 0 &&
		    pval.intval >= 4550000)
			code |= BIT(5); /* NOTIFY_BAT_OVER_VOL */
		return sysfs_emit(buf, "%u\n", code);
	}
	if (!strcmp(attr->attr.name, "battery_rm") ||
	    !strcmp(attr->attr.name, "batt_rm")) {
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_CHARGE_COUNTER, &pval);
		if (ret)
			return ret;
		return sysfs_emit(buf, "%d\n", pval.intval / 1000);
	}
	if (!strcmp(attr->attr.name, "battery_ui_cc")) {
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_CYCLE_COUNT, &pval);
		if (ret)
			return ret;
		return sysfs_emit(buf, "%d\n", pval.intval);
	}
	if (!strcmp(attr->attr.name, "chip_soc")) {
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_CAPACITY, &pval);
		if (ret)
			return ret;
		return sysfs_emit(buf, "%d\n", pval.intval);
	}
	if (!strcmp(attr->attr.name, "gauge_vbat")) {
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &pval);
		if (ret)
			return ret;
		return sysfs_emit(buf, "%d\n", pval.intval / 1000);
	}
	if (!strcmp(attr->attr.name, "time_to_full_now")) {
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_TIME_TO_FULL_AVG, &pval);
		if (ret)
			return sysfs_emit(buf, "0\n");
		return sysfs_emit(buf, "%d\n", pval.intval);
	}
	if (!strcmp(attr->attr.name, "cool_down"))
		return sysfs_emit(buf, "%d\n", READ_ONCE(cool_down));
	if (!strcmp(attr->attr.name, "mmi_charging_enable"))
		return sysfs_emit(buf, "%d\n", READ_ONCE(mmi_charging_enable));
	return -EINVAL;
}

static ssize_t oplus_batt_ext_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	u32 val = 0, res = 0;
	int v;

	if (kstrtoint(buf, 10, &v))
		return -EINVAL;
	if (!strcmp(attr->attr.name, "cool_down")) {
		int adsp_cd = chg_v2_adsp_cool_down(v);

		WRITE_ONCE(cool_down, v);
		if (g_chg)
			chg_v2_req_prop(g_chg, BATTMGR_BAT_PROPERTY_SET,
					MARTINI_BATT_SET_CURRENT_LEVEL, (u32)adsp_cd, &val, &res);
		return count;
	}
	if (!strcmp(attr->attr.name, "mmi_charging_enable")) {
		WRITE_ONCE(mmi_charging_enable, !!v);
		if (g_chg)
			chg_v2_req_prop(g_chg, BATTMGR_BAT_PROPERTY_SET,
					MARTINI_BATT_CHG_EN, !!v, &val, &res);
		return count;
	}
	return -EINVAL;
}

static ssize_t oplus_usb_ext_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct power_supply *psy = g_usb_psy;
	union power_supply_propval pval;
	int ret;

	if (!strcmp(attr->attr.name, "usb_status")) {
		if (READ_ONCE(g_pm8350b_temp_mc) >= 70000)
			return sysfs_emit(buf, "1\n");
		return sysfs_emit(buf, "0\n");
	}
	if (!strcmp(attr->attr.name, "otg_online")) {
		u32 oval = 0, ores = 0;

		if (g_chg && chg_v2_req_prop(g_chg, BATTMGR_USB_PROPERTY_GET,
					     MARTINI_USB_OTG_ONLINE, 0, &oval, &ores) == 0 &&
		    ores == 0)
			return sysfs_emit(buf, "%u\n", !!oval);
		return sysfs_emit(buf, "0\n");
	}
	if (!strcmp(attr->attr.name, "otg_switch"))
		return sysfs_emit(buf, "%d\n", READ_ONCE(otg_switch));
	if (!strcmp(attr->attr.name, "input_current_now")) {
		if (!psy)
			return -ENODEV;
		ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_CURRENT_NOW, &pval);
		if (ret)
			return ret;
		return sysfs_emit(buf, "%d\n", pval.intval / 1000);
	}
	return -EINVAL;
}

static ssize_t oplus_usb_ext_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	u32 val = 0, res = 0;
	int v, ret;

	if (kstrtoint(buf, 10, &v))
		return -EINVAL;
	if (!strcmp(attr->attr.name, "otg_switch")) {
		WRITE_ONCE(otg_switch, !!v);
		if (g_chg) {
			ret = chg_v2_req_prop(g_chg, BATTMGR_USB_PROPERTY_SET,
					      MARTINI_USB_OTG_SWITCH, !!v, &val, &res);
			pr_info("martini_chg_v2: otg_switch=%d USB_SET(%d) ret=%d res=%#x\n",
				!!v, MARTINI_USB_OTG_SWITCH, ret, res);
		}
		return count;
	}
	return -EINVAL;
}

static DEVICE_ATTR_RO(fast_charge);
static struct device_attribute dev_attr_short_c_hw_status =
	__ATTR(short_c_hw_status, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_short_c_hw_feature =
	__ATTR(short_c_hw_feature, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_short_ic_otp_status =
	__ATTR(short_ic_otp_status, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_battery_notify_code =
	__ATTR(battery_notify_code, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_notify_code =
	__ATTR(notify_code, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_battery_rm =
	__ATTR(battery_rm, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_batt_rm =
	__ATTR(batt_rm, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_battery_ui_cc =
	__ATTR(battery_ui_cc, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_chip_soc =
	__ATTR(chip_soc, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_gauge_vbat =
	__ATTR(gauge_vbat, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_time_to_full_now =
	__ATTR(time_to_full_now, 0444, oplus_batt_ext_show, NULL);
static struct device_attribute dev_attr_batt_cool_down =
	__ATTR(cool_down, 0644, oplus_batt_ext_show, oplus_batt_ext_store);
static struct device_attribute dev_attr_batt_mmi_charging_enable =
	__ATTR(mmi_charging_enable, 0644, oplus_batt_ext_show, oplus_batt_ext_store);

static struct attribute *oplus_batt_ext_attrs[] = {
	&dev_attr_short_c_hw_status.attr,
	&dev_attr_short_c_hw_feature.attr,
	&dev_attr_short_ic_otp_status.attr,
	&dev_attr_battery_notify_code.attr,
	&dev_attr_notify_code.attr,
	&dev_attr_battery_rm.attr,
	&dev_attr_batt_rm.attr,
	&dev_attr_battery_ui_cc.attr,
	&dev_attr_chip_soc.attr,
	&dev_attr_gauge_vbat.attr,
	&dev_attr_time_to_full_now.attr,
	&dev_attr_batt_cool_down.attr,
	&dev_attr_batt_mmi_charging_enable.attr,
	NULL,
};
static const struct attribute_group oplus_batt_ext_group = {
	.attrs = oplus_batt_ext_attrs,
};

static struct device_attribute dev_attr_usb_status =
	__ATTR(usb_status, 0444, oplus_usb_ext_show, NULL);
static struct device_attribute dev_attr_usb_input_current_now =
	__ATTR(input_current_now, 0444, oplus_usb_ext_show, NULL);
static struct device_attribute dev_attr_usb_otg_online =
	__ATTR(otg_online, 0444, oplus_usb_ext_show, NULL);
static struct device_attribute dev_attr_usb_otg_switch =
	__ATTR(otg_switch, 0644, oplus_usb_ext_show, oplus_usb_ext_store);

static struct attribute *oplus_usb_ext_attrs[] = {
	&dev_attr_usb_status.attr,
	&dev_attr_usb_input_current_now.attr,
	&dev_attr_usb_otg_online.attr,
	&dev_attr_usb_otg_switch.attr,
	NULL,
};
static const struct attribute_group oplus_usb_ext_group = {
	.attrs = oplus_usb_ext_attrs,
};

static struct kobj_attribute attr_protocol_type =
	__ATTR(protocol_type, 0444, ui_common_show, NULL);
static struct kobj_attribute attr_ui_power =
	__ATTR(ui_power, 0444, ui_common_show, NULL);
static struct kobj_attribute attr_device_power =
	__ATTR(device_power, 0444, ui_common_show, NULL);
static struct kobj_attribute attr_adapter_power =
	__ATTR(adapter_power, 0444, ui_common_show, NULL);
static struct attribute *chg_common_attrs[] = {
	&attr_protocol_type.attr,
	&attr_ui_power.attr,
	&attr_device_power.attr,
	&attr_adapter_power.attr,
	NULL,
};
static const struct attribute_group chg_common_group = {
	.attrs = chg_common_attrs,
};

/* qcom_battmgr owns these compatibility directories for the battery's
 * lifetime. Retain the battery and directory kobjects while extending them.
 */
static struct kobject *chg_v2_find_child(struct kobject *parent, const char *name)
{
	struct kernfs_node *node;
	struct kobject *child = NULL;

	node = kernfs_find_and_get(parent->sd, name);
	if (!node)
		return NULL;
	if (kernfs_type(node) == KERNFS_DIR)
		child = kobject_get_unless_zero(node->priv);
	kernfs_put(node);
	return child;
}

static int chg_v2_attach_ui_attrs(void)
{
	struct kobject *root;
	struct kobject *class_root, *virtual_root;
	struct kernfs_node *node;
	int ret;

	/* /sys/kernel has no kobject parent. Walk from the retained battery. */
	root = &g_bat_psy->dev.kobj;
	while (root->parent)
		root = root->parent;
	/* The top devices directory never moves. Its parent is the sysfs root. */
	node = kernfs_find_and_get(rcu_dereference_raw(root->sd->__parent), "class");
	if (!node)
		return -ENOENT;
	class_root = kobject_get_unless_zero(node->priv);
	kernfs_put(node);
	if (!class_root)
		return -ENOENT;
	chg_class_kobj = chg_v2_find_child(class_root, "oplus_chg");
	kobject_put(class_root);
	virtual_root = chg_v2_find_child(root, "virtual");
	if (virtual_root) {
		chg_virtual_kobj = chg_v2_find_child(virtual_root, "oplus_chg");
		kobject_put(virtual_root);
	}
	if (!chg_class_kobj || !chg_virtual_kobj) {
		ret = -ENOENT;
		goto err;
	}
	chg_common_kobj = kobject_create_and_add("common", chg_virtual_kobj);
	if (!chg_common_kobj) {
		ret = -ENOMEM;
		goto err;
	}
	ret = sysfs_create_group(chg_common_kobj, &chg_common_group);
	if (ret)
		goto err;
	ret = sysfs_create_link(chg_class_kobj, chg_common_kobj, "common");
	if (ret)
		goto err;
	chg_common_link_created = true;

	/* The built-in driver's static attribute survives module removal.
	 * Save it and restore it on every failure or unload path.
	 */
	node = kernfs_find_and_get(g_bat_psy->dev.kobj.sd, "fast_charge");
	if (!node || kernfs_type(node) != KERNFS_FILE || !node->priv) {
		kernfs_put(node);
		ret = -ENOENT;
		goto err;
	}
	original_fast_charge_attr = container_of(node->priv,
					struct device_attribute, attr);
	kernfs_put(node);
	device_remove_file(&g_bat_psy->dev, original_fast_charge_attr);
	ret = device_create_file(&g_bat_psy->dev, &dev_attr_fast_charge);
	if (ret)
		goto err;
	pr_info("martini_chg_v2: ColorOS common protocol and stock fast-charge logo ABI ready\n");
	return 0;
err:
	chg_v2_detach_ui_attrs();
	return ret;
}

static void chg_v2_detach_ui_attrs(void)
{
	if (original_fast_charge_attr) {
		device_remove_file(&g_bat_psy->dev, &dev_attr_fast_charge);
		if (device_create_file(&g_bat_psy->dev, original_fast_charge_attr))
			pr_err("martini_chg_v2: failed to restore fast_charge attribute\n");
		original_fast_charge_attr = NULL;
	}
	if (chg_common_kobj) {
		if (chg_common_link_created)
			sysfs_remove_link(chg_class_kobj, "common");
		chg_common_link_created = false;
		sysfs_remove_group(chg_common_kobj, &chg_common_group);
		kobject_put(chg_common_kobj);
		chg_common_kobj = NULL;
	}
	kobject_put(chg_class_kobj);
	kobject_put(chg_virtual_kobj);
	chg_class_kobj = NULL;
	chg_virtual_kobj = NULL;
}

static void chg_v2_attach_battery_attrs(void)
{
	if (g_volt_min_created)
		return;
	g_bat_psy = power_supply_get_by_name("battery");
	if (!g_bat_psy)
		return;
	if (device_create_file(&g_bat_psy->dev, &dev_attr_voltage_min) == 0) {
		g_volt_min_created = true;
		pr_info("martini_chg_v2: attached /sys/class/power_supply/battery/voltage_min\n");
		if (sysfs_create_group(&g_bat_psy->dev.kobj, &oplus_batt_ext_group) == 0) {
			g_batt_ext_created = true;
			pr_info("martini_chg_v2: attached Oplus battery extended sysfs ABI\n");
		}
		if (chg_v2_attach_ui_attrs())
			pr_err("martini_chg_v2: could not attach ColorOS charging UI ABI\n");
	} else {
		power_supply_put(g_bat_psy);
		g_bat_psy = NULL;
	}
	if (!g_usb_ext_created) {
		g_usb_psy = power_supply_get_by_name("usb");
		if (g_usb_psy) {
			if (sysfs_create_group(&g_usb_psy->dev.kobj, &oplus_usb_ext_group) == 0) {
				g_usb_ext_created = true;
				pr_info("martini_chg_v2: attached Oplus usb extended sysfs ABI\n");
			} else {
				power_supply_put(g_usb_psy);
				g_usb_psy = NULL;
			}
		}
	}
}

static void chg_v2_detach_battery_attrs(void)
{
	if (g_usb_psy) {
		if (g_usb_ext_created) {
			sysfs_remove_group(&g_usb_psy->dev.kobj, &oplus_usb_ext_group);
			g_usb_ext_created = false;
		}
		power_supply_put(g_usb_psy);
		g_usb_psy = NULL;
	}
	if (g_bat_psy) {
		chg_v2_detach_ui_attrs();
		if (g_batt_ext_created) {
			sysfs_remove_group(&g_bat_psy->dev.kobj, &oplus_batt_ext_group);
			g_batt_ext_created = false;
		}
		if (g_volt_min_created) {
			device_remove_file(&g_bat_psy->dev, &dev_attr_voltage_min);
			g_volt_min_created = false;
		}
		power_supply_put(g_bat_psy);
		g_bat_psy = NULL;
	}
}

static void chg_v2_init_worker(struct work_struct *work)
{
	struct martini_chg_v2 *chg = container_of(to_delayed_work(work),
						  struct martini_chg_v2, init_work);

	chg_v2_attach_battery_attrs();
	chg_v2_update_usb_type(chg);
	chg->float_voltage_mv = 0;
	chg_v2_sync_adsp_voocphy(chg, "boot_init");
}

#define HSPHY_BASE_ADDR			0x088e3000
#define HSPHY_UTMI_CTRL0		0x3c
#define HSPHY_OPMODE_MASK		(0x3 << 3)
#define HSPHY_OPMODE_NONDRIVING		(0x1 << 3)
#define HSPHY_TERMSEL			BIT(5)
#define HSPHY_UTMI_CTRL1		0x40
#define HSPHY_XCVRSEL			BIT(0)
#define HSPHY_CTRL_COMMON0		0x54
#define HSPHY_CTRL2			0x64
#define HSPHY_USB2_SUSPEND_N		BIT(2)
#define HSPHY_USB2_SUSPEND_N_SEL	BIT(3)
#define HSPHY_CFG0			0x94
#define HSPHY_DATAPATH_OVRD_EN		BIT(0)

static bool g_hsphy_highz;
static DEFINE_MUTEX(hsphy_lock);
static u32 saved_hsphy_c0;
static u32 saved_hsphy_ctrl2;
static u32 saved_hsphy_cfg0;
static struct phy *g_hsphy;

static int chg_v2_set_hsphy_highz(bool highz)
{
	struct device_node *np;
	struct resource resource;
	void __iomem *base;
	u32 c0, c1, cmn0, ctrl2, cfg0;
	u32 nc0, nctrl2, ncfg0;
	int ret = 0;

	mutex_lock(&hsphy_lock);
	if (highz && g_hsphy_highz)
		goto unlock;
	if (!highz && !g_hsphy_highz) {
		/* Even if we already released High-Z, ADSP or PHY reset can
		 * leave DATAPATH_OVRD_EN / OPMODE_NONDRIVING / SUSPEND_N_SEL
		 * latched on 0x088e3000, blocking PC USB enumeration. Clear
		 * them in-place when stuck without touching phy_exit().
		 */
		base = ioremap(HSPHY_BASE_ADDR, 0x100);
		if (base) {
			c0 = readl(base + HSPHY_UTMI_CTRL0);
			ctrl2 = readl(base + HSPHY_CTRL2);
			cfg0 = readl(base + HSPHY_CFG0);
			if ((cfg0 & HSPHY_DATAPATH_OVRD_EN) ||
			    (c0 & HSPHY_OPMODE_NONDRIVING) ||
			    (ctrl2 & HSPHY_USB2_SUSPEND_N_SEL)) {
				ncfg0 = cfg0 & ~HSPHY_DATAPATH_OVRD_EN;
				writel(ncfg0, base + HSPHY_CFG0);
				nc0 = c0 & ~HSPHY_OPMODE_MASK;
				writel(nc0, base + HSPHY_UTMI_CTRL0);
				nctrl2 = (ctrl2 & ~HSPHY_USB2_SUSPEND_N_SEL) |
					 HSPHY_USB2_SUSPEND_N;
				writel(nctrl2, base + HSPHY_CTRL2);
				mb();
				pr_info("martini_chg_v2: hsphy_unstick: c0=%#x->%#x ctrl2=%#x->%#x cfg0=%#x->%#x\n",
					c0, readl(base + HSPHY_UTMI_CTRL0),
					ctrl2, readl(base + HSPHY_CTRL2),
					cfg0, readl(base + HSPHY_CFG0));
			}
			iounmap(base);
		}
		goto unlock;
	}
	if (highz) {
		/* Hold the PHY's rails and clocks across the charger handshake.
		 * DWC3 releases its reference when the cable has no USB data role.
		 */
		for_each_compatible_node(np, NULL, "snps,dwc3") {
			if (of_address_to_resource(np, 0, &resource) ||
			    resource.start != 0x0a600000)
				continue;
			g_hsphy = of_phy_get(np, "usb2-phy");
			of_node_put(np);
			break;
		}
		if (IS_ERR_OR_NULL(g_hsphy)) {
			ret = g_hsphy ? PTR_ERR(g_hsphy) : -ENODEV;
			g_hsphy = NULL;
			goto unlock;
		}
		ret = phy_init(g_hsphy);
		if (ret) {
			of_phy_put(g_hsphy);
			g_hsphy = NULL;
			goto unlock;
		}
	}
	base = ioremap(HSPHY_BASE_ADDR, 0x100);
	if (!base) {
		pr_err("martini_chg_v2: ioremap 0x088e3000 failed\n");
		ret = -ENOMEM;
		if (highz) {
			phy_exit(g_hsphy);
			of_phy_put(g_hsphy);
			g_hsphy = NULL;
		}
		goto unlock;
	}

	c0 = readl(base + HSPHY_UTMI_CTRL0);
	c1 = readl(base + HSPHY_UTMI_CTRL1);
	cmn0 = readl(base + HSPHY_CTRL_COMMON0);
	ctrl2 = readl(base + HSPHY_CTRL2);
	cfg0 = readl(base + HSPHY_CFG0);

	if (highz) {
		saved_hsphy_c0 = c0;
		saved_hsphy_ctrl2 = ctrl2;
		saved_hsphy_cfg0 = cfg0;
		/*
		 * Exact stock 5.4 phy-msm-snps-hs.c dpdm_regulator_enable sequence:
		 * Keep VDDA33 ON (avoid ESD diode clamping of 3.3V D+/D- pulses)
		 * and put UTMI into non-driving High-Z mode for ADSP VOOCPHY.
		 */
		nctrl2 = ctrl2 | HSPHY_USB2_SUSPEND_N_SEL | HSPHY_USB2_SUSPEND_N;
		writel(nctrl2, base + HSPHY_CTRL2);
		nc0 = (c0 & ~HSPHY_OPMODE_MASK) | HSPHY_OPMODE_NONDRIVING;
		writel(nc0, base + HSPHY_UTMI_CTRL0);
		ncfg0 = cfg0 | HSPHY_DATAPATH_OVRD_EN;
		writel(ncfg0, base + HSPHY_CFG0);
		mb();
		g_hsphy_highz = true;
	} else {
		/* Clear override/non-driving bits while preserving active-low
		 * HSPHY_USB2_SUSPEND_N=1 (ctrl2=0x06060606 cold-boot state) so
		 * USB2 HS-PHY is not left suspended for 30s on PC reconnect.
		 */
		ncfg0 = cfg0 & ~HSPHY_DATAPATH_OVRD_EN;
		writel(ncfg0, base + HSPHY_CFG0);
		nc0 = c0 & ~HSPHY_OPMODE_MASK;
		writel(nc0, base + HSPHY_UTMI_CTRL0);
		nctrl2 = (ctrl2 & ~HSPHY_USB2_SUSPEND_N_SEL) | HSPHY_USB2_SUSPEND_N;
		writel(nctrl2, base + HSPHY_CTRL2);
		mb();
		g_hsphy_highz = false;
	}

	pr_info("martini_chg_v2: hsphy_highz(%d): c0=%#x->%#x c1=%#x->%#x cmn0=%#x ctrl2=%#x->%#x cfg0=%#x->%#x\n",
		highz, c0, readl(base + HSPHY_UTMI_CTRL0),
		c1, readl(base + HSPHY_UTMI_CTRL1), cmn0,
		ctrl2, readl(base + HSPHY_CTRL2),
		cfg0, readl(base + HSPHY_CFG0));
	iounmap(base);
	if (!highz) {
		phy_exit(g_hsphy);
		of_phy_put(g_hsphy);
		g_hsphy = NULL;
	}
unlock:
	mutex_unlock(&hsphy_lock);
	return ret;
}

static void chg_v2_pd_svooc_worker(struct work_struct *work)
{
	struct martini_chg_v2 *chg = container_of(work, struct martini_chg_v2, pd_svooc_work);
	u32 val = 0, res = 0, online;
	int ret;

	ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
			      MARTINI_USB_ONLINE, 0, &online, &res);
	if (ret || !online)
		return;
	if (chg->pd_svooc_detected) {
		pr_info("martini_chg_v2: 0x55 re-notified, keeping hsphy high-Z\n");
		return;
	}
	/* 1. Put 88e3000.phy into UTMI non-driving High-Z with VDDA33 still ON */
	ret = chg_v2_set_hsphy_highz(true);
	if (ret) {
		pr_err("martini_chg_v2: cannot retain USB2 PHY for SVOOC: %d\n", ret);
		return;
	}
	/* 2. Exact stock oplus_chg_set_pd_5v(): BATT_SET(25, 5000) -> pd_req_voltage[5000], pd_force_5V[1] */
	ret = chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			      MARTINI_BATT_SET_PDO, 5000, &val, &res);
	pr_info("martini_chg_v2: 0x55 set_pd_5v BATT_SET(25, 5000) ret=%d res=%#x\n", ret, res);
	if (ret) {
		chg_v2_set_hsphy_highz(false);
		return;
	}
	chg->pd_svooc_detected = true;
	/* 3. Sync match_temp / current_level / voocphy_enable */
	chg_v2_sync_adsp_voocphy(chg, "event_0x55_pd_svooc");
	mod_delayed_work(chg->wq, &chg->pd_svooc_fallback_work, msecs_to_jiffies(2500));
}

static void chg_v2_cable_worker(struct work_struct *work)
{
	struct martini_chg_v2 *chg = container_of(work, struct martini_chg_v2,
						 cable_work);
	u32 online, res;
	int ret;

	enum power_supply_type prev_type, cur_type;

	if (!g_volt_min_created || !g_usb_ext_created)
		chg_v2_attach_battery_attrs();
	ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
			      MARTINI_USB_ONLINE, 0, &online, &res);
	if (ret)
		return;
	prev_type = chg->usb_psy ? READ_ONCE(chg->usb_psy->desc->type) : POWER_SUPPLY_TYPE_USB;
	chg_v2_update_usb_type(chg);
	cur_type = chg->usb_psy ? READ_ONCE(chg->usb_psy->desc->type) : POWER_SUPPLY_TYPE_USB;
	if (chg->online == !!online) {
		if (online && cur_type == POWER_SUPPLY_TYPE_USB_DCP &&
		    prev_type != POWER_SUPPLY_TYPE_USB_DCP)
			chg_v2_sync_adsp_voocphy(chg, "dcp_detected");
		else if (online && !chg->pd_svooc_detected &&
			 cur_type == POWER_SUPPLY_TYPE_USB)
			chg_v2_set_hsphy_highz(false);
		return;
	}
	chg->online = !!online;
	pr_info("martini_chg_v2: cable online=%d\n", chg->online);
	if (!online) {
		chg->float_voltage_mv = 0;
		cancel_delayed_work(&chg->pd_svooc_fallback_work);
		chg->pd_svooc_detected = false;
		chg->last_vooc_status = 0;
		chg->last_fast_type = 0;
		chg_v2_set_hsphy_highz(false);
	} else {
		enum power_supply_type cur_type = chg->usb_psy ?
			READ_ONCE(chg->usb_psy->desc->type) : POWER_SUPPLY_TYPE_USB;

		if (cur_type == POWER_SUPPLY_TYPE_USB_DCP) {
			chg_v2_sync_adsp_voocphy(chg, "cable_insert_dcp");
		} else {
			/* PC USB (SDP/CDP) or pre-BC1.2 plug-in: do NOT enable
			 * ADSP VOOCPHY (which latches HS-PHY High-Z and kills
			 * D+/D- PC enumeration). Unstick HS-PHY immediately so
			 * PC connects in <200ms. PD-SVOOC enables via event 0x55.
			 */
			chg_v2_set_hsphy_highz(false);
		}
	}
}

static int chg_v2_psy_notify(struct notifier_block *nb,
			    unsigned long event, void *data)
{
	struct martini_chg_v2 *chg = container_of(nb, struct martini_chg_v2, psy_nb);
	struct power_supply *psy = data;

	if (event == PSY_EVENT_PROP_CHANGED && !strcmp(psy->desc->name, "usb"))
		queue_work(chg->wq, &chg->cable_work);
	return NOTIFY_OK;
}

static void chg_v2_pd_svooc_fallback_worker(struct work_struct *work)
{
	struct martini_chg_v2 *chg = container_of(to_delayed_work(work),
						  struct martini_chg_v2,
						  pd_svooc_fallback_work);
	u32 online = 0, vst = 0, ftype = 0, vbus = 0, val = 0, res = 0;
	int ret;

	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_ONLINE, 0, &online, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_VOOCPHY_STATUS, 0, &vst, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_FAST_TYPE, 0, &ftype, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_VOLT_NOW, 0, &vbus, &res);

	pr_info("martini_chg_v2: 0x55 check +2.5s: online=%u vbus=%umV vooc_st=%#x fast_type=%#x\n",
		online, vbus, vst, ftype);

	if (online && (vst & 0xff) == 0 && ftype == 0) {
		/* Non-VOOC PD charger: release HS-PHY High-Z and unlock 9V PD */
		chg->pd_svooc_detected = false;
		chg_v2_set_hsphy_highz(false);
		ret = chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
				      MARTINI_BATT_SET_PDO, 9000, &val, &res);
		pr_info("martini_chg_v2: non-VOOC PD fallback: released highz, set_pdo_9v ret=%d res=%#x\n",
			ret, res);
	}
}

static void chg_v2_vooc_status_worker(struct work_struct *work)
{
	struct martini_chg_v2 *chg = container_of(work, struct martini_chg_v2, vooc_status_work);
	u32 vst = 0, ftype = 0, vbus = 0, curr = 0, res = 0;
	u32 st_code, adap_id;
	int ret;

	ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
			      MARTINI_USB_VOOCPHY_STATUS, 0, &vst, &res);
	if (ret)
		return;
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_FAST_TYPE, 0, &ftype, &res);
	ret = chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET,
			      MARTINI_USB_VOLT_NOW, 0, &vbus, &res);
	if (ret)
		return;
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_CURR_NOW, 0, &curr, &res);

	chg->last_vooc_status = vst;
	chg->last_fast_type = ftype;
	st_code = vst & 0xff;
	adap_id = (vst >> 8) & 0x7f;

	pr_info("martini_chg_v2: event 0x47: vooc_st=%#x (code=%u adap=%#x) fast_type=%#x vbus=%umV curr=%umA\n",
		vst, st_code, adap_id, ftype, vbus, curr);

	if (st_code == FAST_NOTIFY_PRESENT || st_code == FAST_NOTIFY_ONGOING) {
		u32 val = 0;
		int temp = chg_v2_get_batt_temp();

		chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
				MARTINI_BATT_SET_MATCH_TEMP, (u32)temp, &val, &res);
		chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
				MARTINI_BATT_SET_CURRENT_LEVEL,
				(u32)chg_v2_adsp_cool_down(READ_ONCE(cool_down)), &val, &res);
	} else if (st_code == 0 && vbus < 1000000 && chg->pd_svooc_detected) {
		chg->pd_svooc_detected = false;
		chg_v2_set_hsphy_highz(false);
	}
	chg_v2_notify_psy_changed();
}

static void chg_v2_chg_status_worker(struct work_struct *work)
{
	struct martini_chg_v2 *chg = container_of(work, struct martini_chg_v2, chg_status_work);
	int temp = chg_v2_get_batt_temp();
	u32 vst = 0, ftype = 0, vbus = 0, curr = 0, val = 0, res = 0;

	chg_v2_restore_charge_limits(chg);
	chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			MARTINI_BATT_SET_MATCH_TEMP, (u32)temp, &val, &res);
	chg_v2_req_prop(chg, BATTMGR_BAT_PROPERTY_SET,
			MARTINI_BATT_SEND_CHG_STATUS, (u32)mmi_charging_enable, &val, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_VOOCPHY_STATUS, 0, &vst, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_FAST_TYPE, 0, &ftype, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_VOLT_NOW, 0, &vbus, &res);
	chg_v2_req_prop(chg, BATTMGR_USB_PROPERTY_GET, MARTINI_USB_CURR_NOW, 0, &curr, &res);

	pr_info("martini_chg_v2: event 0x59: temp=%d vbus=%umV curr=%umA vooc_st=%#x fast_type=%#x\n",
		temp, vbus, curr, vst, ftype);
}

static void chg_v2_glink_cb(const void *data, size_t len, void *priv)
{
	struct martini_chg_v2 *chg = priv;
	const struct pmic_glink_hdr *hdr = data;
	u32 opcode;

	if (len < sizeof(*hdr))
		return;
	opcode = le32_to_cpu(hdr->opcode);

	if (opcode == BATTMGR_NOTIFICATION && len >= sizeof(struct battmgr_notif_msg)) {
		const struct battmgr_notif_msg *nm = data;
		u32 notif = le32_to_cpu(nm->notification) & 0xff;

		if (notif == 0x55)
			queue_work(chg->wq, &chg->pd_svooc_work);
		else if (notif == 0x47)
			queue_work(chg->wq, &chg->vooc_status_work);
		else if (notif == 0x59)
			queue_work(chg->wq, &chg->chg_status_work);
		else if (notif == 0x56 || notif == 0x57 || notif == 0x67)
			queue_work(chg->wq, &chg->cable_work);
		return;
	}

	if (chg->waiting && opcode == chg->wait_opcode &&
	    len >= sizeof(struct battmgr_prop_resp)) {
		const struct battmgr_prop_resp *resp = data;
		u32 prop = le32_to_cpu(resp->property);

		if (prop == chg->wait_prop) {
			chg->last_val = le32_to_cpu(resp->value);
			chg->last_res = le32_to_cpu(resp->result);
			complete(&chg->ack);
		}
	}
}

static void chg_v2_pdr_notify(void *priv, int state)
{
	struct martini_chg_v2 *chg = priv;

	pr_info("martini_chg_v2: pmic_glink pdr state=%d\n", state);
	if (state == SERVREG_SERVICE_STATE_UP && chg)
		mod_delayed_work(chg->wq, &chg->init_work, msecs_to_jiffies(500));
}

static ssize_t probe_props_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	int len = 0;
	u32 id, val, res;

	if (!g_chg)
		return sysfs_emit(buf, "no pmic_glink client\n");

	len += sysfs_emit_at(buf, len, "=== USB GET 0..32 ===\n");
	for (id = 0; id <= 32; id++) {
		if (chg_v2_req_prop(g_chg, BATTMGR_USB_PROPERTY_GET, id, 0, &val, &res) == 0 && res == 0)
			len += sysfs_emit_at(buf, len, "USB[%u]=%u (0x%x)\n", id, val, val);
	}
	len += sysfs_emit_at(buf, len, "=== BATT GET 24..48 ===\n");
	for (id = 24; id <= 48; id++) {
		if (chg_v2_req_prop(g_chg, BATTMGR_BAT_PROPERTY_GET, id, 0, &val, &res) == 0 && res == 0)
			len += sysfs_emit_at(buf, len, "BATT[%u]=%u (0x%x)\n", id, val, val);
	}
	return len;
}

static ssize_t usb_set_store(struct kobject *kobj, struct kobj_attribute *attr,
			     const char *buf, size_t count)
{
	u32 id, val, rval = 0, res = 0;
	int ret;

	if (!g_chg || sscanf(buf, "%u %u", &id, &val) != 2)
		return -EINVAL;
	ret = chg_v2_req_prop(g_chg, BATTMGR_USB_PROPERTY_SET, id, val, &rval, &res);
	pr_info("martini_chg_v2: manual USB_SET(%u, %u) ret=%d res=%#x\n", id, val, ret, res);
	return count;
}

static ssize_t batt_set_store(struct kobject *kobj, struct kobj_attribute *attr,
			      const char *buf, size_t count)
{
	u32 id, val, rval = 0, res = 0;
	int ret;

	if (!g_chg || sscanf(buf, "%u %u", &id, &val) != 2)
		return -EINVAL;
	ret = chg_v2_req_prop(g_chg, BATTMGR_BAT_PROPERTY_SET, id, val, &rval, &res);
	pr_info("martini_chg_v2: manual BATT_SET(%u, %u) ret=%d res=%#x\n", id, val, ret, res);
	return count;
}

static ssize_t wired_max_power_show(struct kobject *kobj,
				    struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "65000\n");
}

static ssize_t mmi_charging_enable_show(struct kobject *kobj,
					struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", mmi_charging_enable);
}

static ssize_t mmi_charging_enable_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	u32 val = 0, res = 0;
	int en;

	if (kstrtoint(buf, 10, &en))
		return -EINVAL;
	mmi_charging_enable = !!en;
	if (g_chg)
		chg_v2_req_prop(g_chg, BATTMGR_BAT_PROPERTY_SET,
				MARTINI_BATT_CHG_EN, mmi_charging_enable, &val, &res);
	return count;
}

static ssize_t cool_down_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", cool_down);
}

static ssize_t cool_down_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	u32 val = 0, res = 0;
	int lv;

	if (kstrtoint(buf, 10, &lv))
		return -EINVAL;
	WRITE_ONCE(cool_down, lv);
	if (g_chg)
		chg_v2_req_prop(g_chg, BATTMGR_BAT_PROPERTY_SET,
				MARTINI_BATT_SET_CURRENT_LEVEL,
				(u32)chg_v2_adsp_cool_down(lv), &val, &res);
	return count;
}

static int ulog_rpmsg_cb(struct rpmsg_device *rpdev, void *data, int len,
			 void *priv, u32 addr)
{
	const struct pmic_glink_hdr *hdr = data;
	u32 opcode;

	if (len < sizeof(*hdr))
		return 0;
	opcode = le32_to_cpu(hdr->opcode);
	if (opcode == GET_CHG_ULOG_REQ && len > sizeof(*hdr) && g_ulog_buf) {
		size_t n = min_t(size_t, len - sizeof(*hdr), MAX_ULOG_SIZE - 1);

		memcpy(g_ulog_buf, (const char *)data + sizeof(*hdr), n);
		g_ulog_buf[n] = '\0';
		g_ulog_len = strnlen(g_ulog_buf, n);
		complete(&g_ulog_done);
	}
	return 0;
}

static int ulog_rpmsg_probe(struct rpmsg_device *rpdev)
{
	g_ulog_rpdev = rpdev;
	pr_info("martini_chg_v2: PMIC_LOGS_ADSP_APPS rpmsg probed\n");
	return 0;
}

static void ulog_rpmsg_remove(struct rpmsg_device *rpdev)
{
	g_ulog_rpdev = NULL;
}

static const struct rpmsg_device_id ulog_rpmsg_ids[] = {
	{ "PMIC_LOGS_ADSP_APPS" },
	{}
};

static struct rpmsg_driver ulog_rpmsg_driver = {
	.id_table = ulog_rpmsg_ids,
	.probe = ulog_rpmsg_probe,
	.remove = ulog_rpmsg_remove,
	.callback = ulog_rpmsg_cb,
	.drv.name = "martini_adsp_ulog",
};

static ssize_t adsp_ulog_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	struct ulog_req_msg req = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(GET_CHG_ULOG_REQ),
		.log_size = cpu_to_le32(MAX_ULOG_SIZE),
	};
	int ret;

	if (!g_ulog_rpdev || !g_ulog_buf)
		return sysfs_emit(buf, "no PMIC_LOGS_ADSP_APPS\n");

	reinit_completion(&g_ulog_done);
	g_ulog_len = 0;
	ret = rpmsg_send(g_ulog_rpdev->ept, &req, sizeof(req));
	if (ret < 0)
		return sysfs_emit(buf, "rpmsg_send err=%d\n", ret);
	if (!wait_for_completion_timeout(&g_ulog_done, msecs_to_jiffies(1500)))
		return sysfs_emit(buf, "timeout\n");

	/* sysfs page is 4096 bytes; return the tail of ulog if longer */
	if (g_ulog_len >= PAGE_SIZE - 1) {
		size_t skip = g_ulog_len - (PAGE_SIZE - 2);

		memcpy(buf, g_ulog_buf + skip, PAGE_SIZE - 2);
		buf[PAGE_SIZE - 2] = '\0';
		return PAGE_SIZE - 2;
	}
	memcpy(buf, g_ulog_buf, g_ulog_len);
	buf[g_ulog_len] = '\0';
	return g_ulog_len;
}

static ssize_t hsphy_highz_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", g_hsphy_highz ? 1 : 0);
}

static ssize_t hsphy_highz_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	int v;

	if (kstrtoint(buf, 10, &v))
		return -EINVAL;
	v = chg_v2_set_hsphy_highz(!!v);
	return v ? v : count;
}

static ssize_t hw_dump_show(struct kobject *kobj,
			    struct kobj_attribute *attr, char *buf)
{
	void __iomem *phy, *qs;
	struct i2c_adapter *adap;
	int len = 0;

	phy = ioremap(HSPHY_BASE_ADDR, 0x100);
	if (phy) {
		len += sysfs_emit_at(buf, len,
			"HSPHY(0x88e3000): utmi0=%#x utmi1=%#x utmi5=%#x cmn0=%#x ctrl2=%#x cfg0=%#x\n",
			readl(phy + 0x3c), readl(phy + 0x40), readl(phy + 0x50),
			readl(phy + 0x54), readl(phy + 0x64), readl(phy + 0x94));
		iounmap(phy);
	}
	qs = ioremap(0x0a6f8800, 0x100);
	if (qs) {
		len += sysfs_emit_at(buf, len,
			"QSCRATCH(0xa6f8800): +0x08=%#x +0x10(hs_ctrl)=%#x +0x18=%#x +0x30(ss_ctrl)=%#x\n",
			readl(qs + 0x08), readl(qs + 0x10), readl(qs + 0x18), readl(qs + 0x30));
		iounmap(qs);
	}
	adap = i2c_get_adapter(3);
	if (adap) {
		u8 reg, val;
		struct i2c_msg msgs[2];
		int i, r;
		const u8 regs[] = { 0x00, 0x04, 0x05, 0x06, 0x07, 0x12, 0x17 };

		len += sysfs_emit_at(buf, len, "FSA4480(i2c-3@0x42):");
		for (i = 0; i < ARRAY_SIZE(regs); i++) {
			reg = regs[i];
			val = 0;
			msgs[0].addr = 0x42;
			msgs[0].flags = 0;
			msgs[0].len = 1;
			msgs[0].buf = &reg;
			msgs[1].addr = 0x42;
			msgs[1].flags = I2C_M_RD;
			msgs[1].len = 1;
			msgs[1].buf = &val;
			r = i2c_transfer(adap, msgs, 2);
			if (r == 2)
				len += sysfs_emit_at(buf, len, " [%#02x]=%#02x", reg, val);
			else
				len += sysfs_emit_at(buf, len, " [%#02x]=err(%d)", reg, r);
		}
		len += sysfs_emit_at(buf, len, "\n");
		i2c_put_adapter(adap);
	} else {
		len += sysfs_emit_at(buf, len, "FSA4480: i2c-3 adapter not found\n");
	}
	return len;
}

static struct kobj_attribute attr_hw_dump = __ATTR_RO(hw_dump);
static struct kobj_attribute attr_hsphy_highz = __ATTR_RW(hsphy_highz);
static struct kobj_attribute attr_adsp_ulog = __ATTR_RO(adsp_ulog);
static struct kobj_attribute attr_wired_max_power = __ATTR_RO(wired_max_power);
static struct kobj_attribute attr_mmi_charging_enable = __ATTR_RW(mmi_charging_enable);
static struct kobj_attribute attr_cool_down = __ATTR_RW(cool_down);
static struct kobj_attribute attr_probe_props = __ATTR_RO(probe_props);
static struct kobj_attribute attr_usb_set = __ATTR_WO(usb_set);
static struct kobj_attribute attr_batt_set = __ATTR_WO(batt_set);

static struct attribute *chg_v2_attrs[] = {
	&attr_wired_max_power.attr,
	&attr_mmi_charging_enable.attr,
	&attr_cool_down.attr,
	&attr_probe_props.attr,
	&attr_adsp_ulog.attr,
	&attr_hsphy_highz.attr,
	&attr_hw_dump.attr,
	&attr_usb_set.attr,
	&attr_batt_set.attr,
	NULL,
};

static const struct attribute_group chg_v2_attr_group = {
	.attrs = chg_v2_attrs,
};

static int martini_chg_v2_probe(struct platform_device *pdev)
{
	struct martini_chg_v2 *chg;
	int ret;

	chg = devm_kzalloc(&pdev->dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = &pdev->dev;
	chg->online = -1;
	chg->wq = alloc_ordered_workqueue("martini_chg_v2",
					  WQ_FREEZABLE | WQ_MEM_RECLAIM);
	if (!chg->wq)
		return -ENOMEM;
	mutex_init(&chg->lock);
	init_completion(&chg->ack);
	INIT_DELAYED_WORK(&chg->init_work, chg_v2_init_worker);
	INIT_WORK(&chg->pd_svooc_work, chg_v2_pd_svooc_worker);
	INIT_DELAYED_WORK(&chg->pd_svooc_fallback_work, chg_v2_pd_svooc_fallback_worker);
	INIT_WORK(&chg->vooc_status_work, chg_v2_vooc_status_worker);
	INIT_WORK(&chg->chg_status_work, chg_v2_chg_status_worker);
	INIT_WORK(&chg->cable_work, chg_v2_cable_worker);
	chg->psy_nb.notifier_call = chg_v2_psy_notify;

	chg->client = devm_pmic_glink_client_alloc(&pdev->dev,
						   PMIC_GLINK_OWNER_BATTMGR,
						   chg_v2_glink_cb,
						   chg_v2_pdr_notify,
						   chg);
	if (IS_ERR(chg->client)) {
		dev_err(&pdev->dev, "pmic_glink_client_alloc failed: %ld\n",
			PTR_ERR(chg->client));
		destroy_workqueue(chg->wq);
		return PTR_ERR(chg->client);
	}

	ret = power_supply_reg_notifier(&chg->psy_nb);
	if (ret) {
		destroy_workqueue(chg->wq);
		return ret;
	}
	pmic_glink_client_register(chg->client);
	platform_set_drvdata(pdev, chg);
	g_chg = chg;
	mod_delayed_work(chg->wq, &chg->init_work, msecs_to_jiffies(300));
	queue_work(chg->wq, &chg->cable_work);
	dev_info(&pdev->dev, "martini_chg_v2: PMIC-GLINK SVOOC client registered\n");
	return 0;
}

static void martini_chg_v2_remove(struct platform_device *pdev)
{
	struct martini_chg_v2 *chg = platform_get_drvdata(pdev);

	g_chg = NULL;
	if (chg) {
		power_supply_unreg_notifier(&chg->psy_nb);
		cancel_delayed_work_sync(&chg->init_work);
		cancel_work_sync(&chg->pd_svooc_work);
		cancel_delayed_work_sync(&chg->pd_svooc_fallback_work);
		cancel_work_sync(&chg->vooc_status_work);
		cancel_work_sync(&chg->chg_status_work);
		cancel_work_sync(&chg->cable_work);
		if (chg->usb_psy) {
			struct power_supply_desc *desc;

			desc = (struct power_supply_desc *)chg->usb_psy->desc;
			WRITE_ONCE(desc->type, chg->original_usb_type);
			power_supply_changed(chg->usb_psy);
			power_supply_put(chg->usb_psy);
		}
		destroy_workqueue(chg->wq);
	}
}

static struct platform_driver martini_chg_v2_driver = {
	.probe = martini_chg_v2_probe,
	.remove = martini_chg_v2_remove,
	.driver = {
		.name = "martini-chg-v2",
	},
};

static int __init martini_chg_v2_init(void)
{
	struct device_node *np;
	struct platform_device *pg_pdev;
	int ret;

	chg_v2_kobj = kobject_create_and_add("martini_chg_v2", kernel_kobj);
	if (!chg_v2_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(chg_v2_kobj, &chg_v2_attr_group);
	if (ret) {
		kobject_put(chg_v2_kobj);
		chg_v2_kobj = NULL;
		return ret;
	}

	ret = platform_driver_register(&martini_chg_v2_driver);
	if (ret)
		goto err_sysfs;

	np = of_find_compatible_node(NULL, NULL, "qcom,pmic-glink");
	if (!np) {
		pr_err("martini_chg_v2: qcom,pmic-glink node not found\n");
		return 0;
	}
	pg_pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pg_pdev) {
		pr_err("martini_chg_v2: pmic-glink platform_device not found\n");
		return 0;
	}

	g_child_pdev = platform_device_register_full(&(struct platform_device_info){
		.parent = &pg_pdev->dev,
		.name = "martini-chg-v2",
		.id = PLATFORM_DEVID_NONE,
	});
	put_device(&pg_pdev->dev);

	if (IS_ERR(g_child_pdev)) {
		pr_err("martini_chg_v2: child pdev register failed: %ld\n",
		       PTR_ERR(g_child_pdev));
		g_child_pdev = NULL;
	}

	g_ulog_buf = kzalloc(MAX_ULOG_SIZE, GFP_KERNEL);
	init_completion(&g_ulog_done);
	register_rpmsg_driver(&ulog_rpmsg_driver);
	martini_register_shell_tzs();

	pr_info("martini_chg_v2: loaded (65W SuperVOOC ADSP VOOCPHY + shell thermal driver)\n");
	return 0;

err_sysfs:
	sysfs_remove_group(chg_v2_kobj, &chg_v2_attr_group);
	kobject_put(chg_v2_kobj);
	chg_v2_kobj = NULL;
	return ret;
}

static void __exit martini_chg_v2_exit(void)
{
	martini_unregister_shell_tzs();
	chg_v2_detach_battery_attrs();
	unregister_rpmsg_driver(&ulog_rpmsg_driver);
	kfree(g_ulog_buf);
	g_ulog_buf = NULL;
	if (g_child_pdev) {
		platform_device_unregister(g_child_pdev);
		g_child_pdev = NULL;
	}
	if (g_hsphy_highz)
		chg_v2_set_hsphy_highz(false);
	platform_driver_unregister(&martini_chg_v2_driver);
	if (chg_v2_kobj) {
		sysfs_remove_group(chg_v2_kobj, &chg_v2_attr_group);
		kobject_put(chg_v2_kobj);
		chg_v2_kobj = NULL;
	}
	pr_info("martini_chg_v2: unloaded\n");
}

module_init(martini_chg_v2_init);
module_exit(martini_chg_v2_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Martini 6.18 Port");
MODULE_DESCRIPTION("OnePlus 9RT 65W SuperVOOC ADSP VOOCPHY GKI 2.0 vendor_dlkm driver");
