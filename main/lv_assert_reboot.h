#pragma once
/* Included by LVGL's lv_assert.h (CONFIG_LV_ASSERT_HANDLER_INCLUDE): a failed LVGL check restarts the pin instead of
 * stopping it forever (LVGL's default is while(1)). After an update the restart rolls the firmware back. */
#include <stdlib.h>
#undef LV_ASSERT_HANDLER
#define LV_ASSERT_HANDLER abort();
