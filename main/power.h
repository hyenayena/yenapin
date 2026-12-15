#pragma once
#include "lvgl.h"

/* Starts the panel, the touch and LVGL like the BSP's bsp_display_start, keeping the panel's and the touch's handles so
 * that both can be put to sleep. */
lv_display_t *power_display_start(void);

/* Deep sleep until the top key (PWR, seen on GPIO3) is pressed: Wi-Fi off, the panel and the touch in their sleep
 * modes, only the RTC watching the key. Waking starts the firmware again from the beginning. Does not return. */
void power_sleep(void);

/* The battery is at its cutoff: as power_sleep, then the PMIC cuts the board's power, so nothing drains the cell; the
 * top key powers the pin on again (deep sleep instead without the PMIC). Does not return. */
void power_off(void);
