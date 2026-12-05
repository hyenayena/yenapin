#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
lv_display_t *bsp_display_start(void);
bool bsp_display_lock(uint32_t ms);
void bsp_display_unlock(void);
int bsp_display_brightness_set(int pct);
