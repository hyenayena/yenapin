#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_lv_adapter.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "power.h"

static const char *TAG = "power";

#define WAKE_GPIO GPIO_NUM_3 /* the top key (PWR) as the board brings it to the ESP: high while pressed, an RTC pin */

static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t panel_io;
static esp_lcd_touch_handle_t tp;

/* The CO5300 takes areas on even coordinates only (as the BSP does). */
static void rounder_cb(lv_event_t *e)
{
	lv_area_t *a = lv_event_get_param(e);
	a->x1 &= ~1;
	a->y1 &= ~1;
	a->x2 |= 1;
	a->y2 |= 1;
}

lv_display_t *power_display_start(void)
{
	bsp_display_cfg_t cfg = {
		.lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
		.rotation = ESP_LV_ADAPTER_ROTATE_0,
		.tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
		.touch_flags = {.swap_xy = 0, .mirror_x = 1, .mirror_y = 1},
	};
	ESP_ERROR_CHECK(esp_lv_adapter_init(&cfg.lv_adapter_cfg));
	const bsp_display_config_t dc = {.max_transfer_sz = BSP_LCD_H_RES * BSP_LCD_V_RES * BSP_LCD_BITS_PER_PIXEL / 8};
	ESP_ERROR_CHECK(bsp_display_new(&dc, &panel, &panel_io));
	/* The panel's init turns it on at full brightness over whatever its memory holds (white after a reset): dark at
	 * once, until the UI has drawn its first frame. */
	bsp_display_brightness_set(0);
	esp_lv_adapter_display_config_t disp_cfg = {
		.panel = panel,
		.panel_io = panel_io,
		.profile = {
			.interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
			.rotation = cfg.rotation,
			.hor_res = BSP_LCD_H_RES,
			.ver_res = BSP_LCD_V_RES,
			.buffer_height = 50,
			.use_psram = true,
			.enable_ppa_accel = false,
			.require_double_buffer = true,
		},
		.tear_avoid_mode = cfg.tear_avoid_mode,
	};
	lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
	if (!disp) return NULL;
	lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
	if (bsp_touch_new(&cfg, &tp) == ESP_OK && tp) {
		const esp_lv_adapter_touch_config_t tc = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, tp);
		esp_lv_adapter_register_touch(&tc);
	} else {
		ESP_LOGW(TAG, "no touch");
		tp = NULL;
	}
	ESP_ERROR_CHECK(esp_lv_adapter_start());
	return disp;
}

void power_sleep(void)
{
	ESP_LOGI(TAG, "deep sleep until the button");
	esp_wifi_disconnect();
	esp_wifi_stop();
	/* LVGL stops drawing, so nothing else is on the panel's bus while it is told to sleep. */
	esp_lv_adapter_pause(1000);
	if (panel) {
		bsp_display_brightness_set(0);
		esp_lcd_panel_disp_on_off(panel, false);
		esp_lcd_panel_disp_sleep(panel, true);
	}
	/* CST92xx: 0xD1 0x05 is deep sleep; the reset at the next start wakes it. */
	if (tp && tp->io) esp_lcd_panel_io_tx_param(tp->io, 0xD1, (uint8_t[]){0x05}, 1);
	vTaskDelay(pdMS_TO_TICKS(120));
	/* A press still held would wake the pin at once. */
	while (gpio_get_level(WAKE_GPIO) == 1) vTaskDelay(pdMS_TO_TICKS(20));
	vTaskDelay(pdMS_TO_TICKS(30));
	rtc_gpio_pulldown_en(WAKE_GPIO);
	rtc_gpio_pullup_dis(WAKE_GPIO);
	esp_sleep_enable_ext0_wakeup(WAKE_GPIO, 1);
	esp_deep_sleep_start();
}
