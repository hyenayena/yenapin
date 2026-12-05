#pragma once
#include <stdbool.h>

typedef struct {
	bool known;    /* the PMIC answered and a battery is connected */
	int percent;   /* 0..100, the PMIC's fuel gauge */
	bool power;    /* USB power present: charging, or full and topping up */
	bool charging; /* current flows into the battery */
} battery_t;

/* Finds the AXP2101 on the board's I2C bus and polls it; every change goes to the app as EV_BATTERY. */
void battery_start(void);

/* EV_BATTERY's i to a battery_t and back. */
int battery_pack(const battery_t *b);
battery_t battery_unpack(int i);
