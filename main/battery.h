#pragma once
#include <stdbool.h>

typedef struct {
	bool known;    /* the PMIC answered and a battery is connected */
	int percent;   /* 0..100, the PMIC's fuel gauge */
	bool power;    /* USB power present: charging, or full and topping up */
	bool charging; /* current flows into the battery */
} battery_t;

/* Finds the AXP2101 on the board's I2C bus (before the display: battery_read works from here on). */
void battery_init(void);
/* After the display (the touch installs the GPIO interrupt service): reads the AXP2101 every 15 s, every change to the
 * app as EV_BATTERY; watches the top key (PWR, seen on GPIO3) through its interrupt, a press to the app as EV_BUTTON. */
void battery_start(void);
/* Reads the PMIC now; false without it. */
bool battery_read(battery_t *b);
/* At 0 % and not on USB power: the pin does not run any further on the battery. */
bool battery_empty(const battery_t *b);

/* EV_BATTERY's i to a battery_t and back. */
int battery_pack(const battery_t *b);
battery_t battery_unpack(int i);
