#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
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
#include "plog.h"
#include "battery.h"
#include "app.h"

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

/* The frame is painted whole in PSRAM and sent in pieces of SEND_BYTES, each copied by the SPI driver into an internal
 * DMA buffer of its own (DMA straight from PSRAM cannot keep up with the panel: "TX underflow"). At most SEND_QUEUE
 * pieces wait at a time, so the internal RAM taken stays small whatever the frame. */
#define SEND_BYTES (BSP_LCD_H_RES * 2 * 16)
#define SEND_QUEUE 3
#define PANEL_HZ (80 * 1000 * 1000)

/* The BSP's panel IO with that queue (linked with --wrap, CMakeLists.txt). */
esp_err_t __real_esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus, const esp_lcd_panel_io_spi_config_t *cfg,
		esp_lcd_panel_io_handle_t *ret);
esp_err_t __wrap_esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus, const esp_lcd_panel_io_spi_config_t *cfg,
		esp_lcd_panel_io_handle_t *ret)
{
	esp_lcd_panel_io_spi_config_t c = *cfg;
	c.trans_queue_depth = SEND_QUEUE;
	/* twice the BSP's 40 MHz: a whole frame goes in about 14 ms instead of 28 (a page turn waited for the bus) */
	c.pclk_hz = PANEL_HZ;
	return __real_esp_lcd_new_panel_io_spi(bus, &c, ret);
}

/* ---------- sending frames in the background ----------
 * The adapter's flush sends a piece and waits until the panel has all of it, so LVGL's two buffers never overlap: a
 * page turn took 35 ms of painting plus 28 ms of sending, one after the other. Here the flush only hands the piece
 * to a task on the system's core (app.h), which swaps its bytes for the panel and sends it, and returns at once:
 * LVGL paints the other buffer meanwhile. The end of the transfer (the panel IO's callback, an interrupt) tells LVGL
 * its buffer is free. */
typedef struct {
	lv_area_t area;
	uint8_t *px;
} send_job_t;
static QueueHandle_t send_q;
static SemaphoreHandle_t send_done;
static lv_display_t *send_disp;

static void send_task(void *arg)
{
	(void)arg;
	send_job_t j;
	for (;;) {
		if (xQueueReceive(send_q, &j, portMAX_DELAY) != pdTRUE) continue;
		/* the panel takes RGB565 big-endian */
		lv_draw_sw_rgb565_swap(j.px, lv_area_get_size(&j.area));
		if (esp_lcd_panel_draw_bitmap(panel, j.area.x1, j.area.y1, j.area.x2 + 1, j.area.y2 + 1, j.px) != ESP_OK) {
			ESP_LOGE(TAG, "draw bitmap failed");
			lv_display_flush_ready(send_disp);
			xSemaphoreGive(send_done);
		}
	}
}

static bool IRAM_ATTR send_finished(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ed, void *ctx)
{
	(void)io;
	(void)ed;
	(void)ctx;
	BaseType_t woken = pdFALSE;
	lv_display_flush_ready(send_disp);
	xSemaphoreGiveFromISR(send_done, &woken);
	return woken == pdTRUE;
}

static void send_flush(lv_display_t *d, const lv_area_t *area, uint8_t *px)
{
	/* the last transfer is over (LVGL waited for it): a wakeup left from it must not end the wait for this one */
	xSemaphoreTake(send_done, 0);
	send_job_t j = {*area, px};
	xQueueSend(send_q, &j, portMAX_DELAY);
}

static void send_wait(lv_display_t *d)
{
	(void)d;
	xSemaphoreTake(send_done, portMAX_DELAY);
}

static bool send_start(lv_display_t *disp)
{
	send_q = xQueueCreate(2, sizeof(send_job_t));
	send_done = xSemaphoreCreateBinary();
	if (!send_q || !send_done) return false;
	send_disp = disp;
	if (xTaskCreatePinnedToCore(send_task, "lcd_send", 3072, NULL, 7, NULL, CORE_SYS) != pdPASS) return false;
	const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = send_finished};
	if (esp_lcd_panel_io_register_event_callbacks(panel_io, &cbs, NULL) != ESP_OK) return false;
	lv_display_set_flush_cb(disp, send_flush);
	lv_display_set_flush_wait_cb(disp, send_wait);
	return true;
}

lv_display_t *power_display_start(void)
{
	bsp_display_cfg_t cfg = {
		.lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
		.rotation = ESP_LV_ADAPTER_ROTATE_0,
		.tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
		.touch_flags = {.swap_xy = 0, .mirror_x = 1, .mirror_y = 1},
	};
	/* LVGL's task, the whole interface, on its own core */
	cfg.lv_adapter_cfg.task_core_id = CORE_UI;
	ESP_ERROR_CHECK(esp_lv_adapter_init(&cfg.lv_adapter_cfg));
	const bsp_display_config_t dc = {.max_transfer_sz = SEND_BYTES};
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
			/* half the screen: an eye is painted whole, then sent in one go (painted and sent in strips of 50 rows,
			 * the panel showed a moving eye half old, half new, in bands); a whole screen (a page turn) is still two
			 * halves, one painted while the other is sent */
			.buffer_height = 234,
			.use_psram = true,
			.enable_ppa_accel = false,
			.require_double_buffer = true,
		},
		.tear_avoid_mode = cfg.tear_avoid_mode,
	};
	lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
	if (!disp) return NULL;
	lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
	if (!send_start(disp)) ESP_LOGW(TAG, "frames sent by the adapter (in the foreground)");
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

/* Wi-Fi off, the panel and the touch asleep, the key let go: what both sleep and power-off begin with. */
static void quiet(void)
{
	battery_sleeping();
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
}

/* On USB power the pin sleeps deeply instead of cutting its power (it may be charging, and the PMIC would not start it
 * again on its own): it looks every so often whether it was unplugged, to cut the power then. */
#define UNPLUGGED_CHECK_US (10LL * 60 * 1000000)

static void deep_sleep(bool on_usb)
{
	rtc_gpio_pulldown_en(WAKE_GPIO);
	rtc_gpio_pullup_dis(WAKE_GPIO);
	esp_sleep_enable_ext0_wakeup(WAKE_GPIO, 1);
	if (on_usb) esp_sleep_enable_timer_wakeup(UNPLUGGED_CHECK_US);
	esp_deep_sleep_start();
}

void power_sleep(void)
{
	battery_t b;
	bool cell = battery_read(&b) && b.known;
	if (cell && !b.power) power_off();
	ESP_LOGI(TAG, "deep sleep until the button");
	quiet();
	plog_flush();
	deep_sleep(cell);
}

void power_off(void)
{
	ESP_LOGI(TAG, "power off until the button");
	quiet();
	plog_flush();
	battery_power_off();
	ESP_LOGE(TAG, "the PMIC did not power off: deep sleep");
	plog_flush();
	deep_sleep(false);
}

void power_woken(void)
{
	if (!(esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_TIMER))) return;
	const gpio_config_t io = {.pin_bit_mask = 1ULL << WAKE_GPIO, .mode = GPIO_MODE_INPUT, .pull_down_en = GPIO_PULLDOWN_ENABLE};
	gpio_config(&io);
	if (gpio_get_level(WAKE_GPIO) == 1) return; /* pressed just now: a start like any other */
	battery_t b;
	if (battery_read(&b) && b.known && !b.power) {
		battery_power_off();
		deep_sleep(false); /* it did not take it */
	}
	deep_sleep(true);
}
