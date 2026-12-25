#pragma once
#include <stdbool.h>

typedef struct {
	bool known;    /* the PMIC answered and a battery is connected */
	int percent;   /* 0..100, the PMIC's fuel gauge */
	bool power;    /* USB power present: charging, or full and topping up */
	bool charging; /* current flows into the battery */
	int mv;        /* its voltage (0 unread): shown in debug mode, to check the gauge */
	bool plugged;  /* the cable came just now (or while the pin slept): told once */
} battery_t;

/* How long the battery lasts from its percent now, down to the cutoff: at first from its 500 mAh and what the board draws, then at the
 * rates this pin measures itself (the percent it loses awake and asleep, over time, away from USB power). */
typedef struct {
	int active_min; /* awake (the screen on, Wi-Fi, yena) */
	int sleep_min;  /* in deep sleep */
} battery_est_t;
battery_est_t battery_estimate(int percent);
/* Just before deep sleep: what was spent awake is counted, and the sleep's own count starts. */
void battery_sleeping(void);

/* Finds the AXP2101 on the board's I2C bus (before the display: battery_read works from here on). */
void battery_init(void);
/* After the display (the touch installs the GPIO interrupt service): asks the AXP2101 for the cable several times a second
 * (cable.h) and for the rest every 15 s, every change to the app as EV_BATTERY; watches the top key (PWR, seen on GPIO3) through its interrupt, a press to the app as EV_BUTTON. */
void battery_start(void);
/* Reads the PMIC now; false without it (or without an answer). */
bool battery_read(battery_t *b);
/* At the cutoff (5 % or 3.3 V) and not on USB power: the pin does not run any further on the battery. */
bool battery_empty(const battery_t *b);
/* Cuts the board's power in the PMIC: nothing drains the cell, only the top key turns it on again. Returns only
 * without the PMIC (or if it did not take it). */
void battery_power_off(void);

/* EV_BATTERY's i to a battery_t and back. */
int battery_pack(const battery_t *b);
battery_t battery_unpack(int i);
