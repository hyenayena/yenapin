#pragma once
#include <stdbool.h>
#include <stdint.h>

/* What the PMIC says of the cable, asked every CABLE_MS while awake, and what of it is news. The cable itself counts at
 * once. "Charging" follows it late and comes and goes on a nearly full battery: it counts once it has held. */
#define CABLE_MS 300
#define CHARGE_HOLD_MS 900

typedef struct {
	bool power, charging; /* as last told */
	bool turning;         /* charging differs from what was told, since `since` */
	uint32_t since;
} cable_t;

/* True: something changed, c holds it. plugged: the cable came just now. */
static inline bool cable_step(cable_t *c, bool power, bool charging, uint32_t now_ms, bool *plugged)
{
	*plugged = power && !c->power;
	if (!power) charging = false;
	if (power != c->power) {
		*c = (cable_t){.power = power, .charging = charging};
		return true;
	}
	if (charging == c->charging) {
		c->turning = false;
		return false;
	}
	if (!c->turning) {
		c->turning = true;
		c->since = now_ms;
	}
	if (now_ms - c->since < CHARGE_HOLD_MS) return false;
	c->charging = charging;
	c->turning = false;
	return true;
}
