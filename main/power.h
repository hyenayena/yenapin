#pragma once
#include "lvgl.h"

/* Starts the panel, the touch and LVGL like the BSP's bsp_display_start, keeping the panel's and the touch's handles so
 * that both can be put to sleep. */
lv_display_t *power_display_start(void);

/* Waits for the top key (PWR, seen on GPIO3) on as little as the board can: on the battery the PMIC cuts the power of
 * everything (power_off); on USB power, or without the PMIC, deep sleep with Wi-Fi off and the panel and the touch in
 * their sleep modes. Either way the key starts the firmware again from the beginning. Does not return. */
void power_sleep(void);

/* Wi-Fi, the panel and the touch off, then the PMIC cuts the board's power: only the PMIC itself still draws from the
 * cell; the top key powers the pin on again (deep sleep instead without the PMIC). Does not return. */
void power_off(void);

/* At the start, after battery_init: a pin that slept on USB power and only woke to look goes back to sleep, or cuts its
 * power when it was unplugged; returns on any other start. */
void power_woken(void);
