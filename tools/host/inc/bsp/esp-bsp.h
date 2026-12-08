#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
bool bsp_display_lock(uint32_t ms);
void bsp_display_unlock(void);
int bsp_display_brightness_set(int pct);
