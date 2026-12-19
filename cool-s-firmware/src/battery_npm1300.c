#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/logging/log.h>

#include <nrf_fuel_gauge.h>

#include "battery.h"

LOG_MODULE_REGISTER(battery);

/* the library wants frequent updates while charging */
#define BATTERY_INTERVAL K_SECONDS(5)
#define BATTERY_INTERVAL_USB K_SECONDS(1)

/* nPM13xx CHARGER.BCHGCHARGESTATUS */
#define CHG_STATUS_COMPLETE BIT(1)
#define CHG_STATUS_TRICKLE BIT(2)
#define CHG_STATUS_CC BIT(3)
#define CHG_STATUS_CV BIT(4)
#define CHG_STATUS_CHARGING (CHG_STATUS_TRICKLE | CHG_STATUS_CC | CHG_STATUS_CV)
/* nPM13xx VBUSIN.VBUSINSTATUS */
#define VBUS_STATUS_PRESENT BIT(0)

static const struct device *const charger = DEVICE_DT_GET_ONE(nordic_npm1300_charger);

static const struct battery_model model = {
#include "803040_25C.inc"
};

struct measurement {
	float v;     /* V */
	float i;     /* A, the library's sign: positive is discharging */
	float t;     /* degrees C */
	int32_t chg; /* CHG_STATUS_* */
	bool vbus;
};

static struct battery_state state;
static struct k_spinlock lock;
static K_MUTEX_DEFINE(gauge_lock);
static bool gauge_ready;
static int64_t ref_time;
static int32_t chg_prev;

static void measure_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(measure_work, measure_handler);

static int measure(struct measurement *m)
{
	struct sensor_value value;
	int rc = sensor_sample_fetch(charger);

	if (rc) {
		return rc;
	}
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_VOLTAGE, &value);
	m->v = sensor_value_to_float(&value);
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_TEMP, &value);
	m->t = sensor_value_to_float(&value);
	/* the sensor API and the library use opposite signs */
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_AVG_CURRENT, &value);
	m->i = -sensor_value_to_float(&value);
	sensor_channel_get(charger, SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &value);
	m->chg = value.val1;
	sensor_channel_get(charger, SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS, &value);
	m->vbus = value.val1 & VBUS_STATUS_PRESENT;
	return 0;
}

bool battery_usb_present(void)
{
	struct measurement m;

	/* on an error the badge should rather stay on */
	return measure(&m) != 0 || m.vbus;
}

static int report_charge_state(int32_t chg)
{
	union nrf_fuel_gauge_ext_state_info_data info;

	if (chg & CHG_STATUS_COMPLETE) {
		info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_COMPLETE;
	} else if (chg & CHG_STATUS_TRICKLE) {
		info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_TRICKLE;
	} else if (chg & CHG_STATUS_CC) {
		info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_CC_LIMITED;
	} else if (chg & CHG_STATUS_CV) {
		info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_CV;
	} else {
		info.charge_state = NRF_FUEL_GAUGE_CHARGE_STATE_IDLE;
	}
	return nrf_fuel_gauge_ext_state_update(NRF_FUEL_GAUGE_EXT_STATE_INFO_CHARGE_STATE_CHANGE,
					       &info);
}

static int gauge_start(const struct measurement *m)
{
	struct nrf_fuel_gauge_init_parameters params =
		NRF_FUEL_GAUGE_DEFAULT_INIT_PARAMETERS_SECONDARY(m->v, m->i, m->t, &model);
	struct sensor_value value;
	float charge_current;
	int rc;

	rc = nrf_fuel_gauge_init(&params, NULL);
	if (rc) {
		return rc;
	}
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT, &value);
	charge_current = sensor_value_to_float(&value);
	rc = nrf_fuel_gauge_ext_state_update(
		NRF_FUEL_GAUGE_EXT_STATE_INFO_CHARGE_CURRENT_LIMIT,
		&(union nrf_fuel_gauge_ext_state_info_data){.charge_current_limit = charge_current});
	if (rc == 0) {
		/* the nPM1300's default, 10 % of the charge current */
		rc = nrf_fuel_gauge_ext_state_update(
			NRF_FUEL_GAUGE_EXT_STATE_INFO_TERM_CURRENT,
			&(union nrf_fuel_gauge_ext_state_info_data){.charge_term_current =
									    charge_current / 10.f});
	}
	if (rc == 0) {
		rc = report_charge_state(m->chg);
	}
	chg_prev = m->chg;
	ref_time = k_uptime_get();
	return rc;
}

static int gauge_process(const struct measurement *m, float *soc)
{
	int rc = nrf_fuel_gauge_ext_state_update(m->vbus ? NRF_FUEL_GAUGE_EXT_STATE_INFO_VBUS_CONNECTED
							 : NRF_FUEL_GAUGE_EXT_STATE_INFO_VBUS_DISCONNECTED,
						 NULL);

	if (rc == 0 && m->chg != chg_prev) {
		rc = report_charge_state(m->chg);
		chg_prev = m->chg;
	}
	if (rc) {
		return rc;
	}
	float delta = (float)k_uptime_delta(&ref_time) / 1000.f;

	return nrf_fuel_gauge_process(m->v, m->i, m->t, delta, soc, NULL);
}

void battery_update(bool unloaded)
{
	ARG_UNUSED(unloaded);
	struct measurement m = {0};
	float soc = 0.f;
	bool started;
	int rc;

	k_mutex_lock(&gauge_lock, K_FOREVER);
	rc = measure(&m);
	started = rc == 0 && !gauge_ready;
	if (started) {
		rc = gauge_start(&m);
		gauge_ready = rc == 0;
	}
	/* the library needs a second measurement for an estimate */
	if (rc == 0 && !started) {
		rc = gauge_process(&m, &soc);
	}
	k_mutex_unlock(&gauge_lock);

	k_spinlock_key_t key = k_spin_lock(&lock);
	if (rc == 0) {
		state.usb = m.vbus;
	}
	if (rc == 0 && !started) {
		state.charging = (m.chg & CHG_STATUS_CHARGING) != 0;
		state.mv = CLAMP((int32_t)(m.v * 1000.f + 0.5f), 0, UINT16_MAX);
		state.percent = CLAMP((int32_t)(soc + 0.5f), 0, 100);
		state.valid = true;
	}
	struct battery_state now = state;
	k_spin_unlock(&lock, key);

	if (rc) {
		LOG_ERR("Could not read the battery: %d", rc);
	} else if (started) {
		LOG_INF("nRF Fuel Gauge %s started", nrf_fuel_gauge_version);
	} else {
		LOG_DBG("Battery %u mV, %d mA, %.1f C, %u%%%s%s", now.mv, (int)(m.i * 1000.f),
			(double)m.t, now.percent, now.usb ? ", USB" : "",
			now.charging ? ", charging" : "");
	}
}

static void measure_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	struct battery_state now;

	battery_update(false);
	battery_get(&now);
	k_work_schedule(&measure_work, now.usb ? BATTERY_INTERVAL_USB : BATTERY_INTERVAL);
}

int battery_init(void)
{
	if (!device_is_ready(charger)) {
		LOG_ERR("nPM1300 charger not ready");
		return -ENODEV;
	}
	k_work_schedule(&measure_work, K_NO_WAIT);
	return 0;
}

void battery_get(struct battery_state *out)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	*out = state;
	k_spin_unlock(&lock, key);
}
