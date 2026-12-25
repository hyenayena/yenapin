#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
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

/* The frame is painted in PSRAM and sent in pieces of SEND_BYTES from two buffers in internal RAM (DMA straight from
 * PSRAM cannot keep up with the panel: "TX underflow"): one is filled while the other goes out. They are ours from the
 * start: when the SPI driver made a copy of its own for each piece, there was at times no memory left for it while
 * Wi-Fi was busy, and that part of the frame never reached the panel (one eye moved, the other stood still). */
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
 * to a task on the system's core (app.h), which copies it for the panel and sends it, and returns at once: LVGL paints
 * the other buffer meanwhile. The end of the last transfer (the panel IO's callback, an interrupt) tells LVGL its
 * buffer is free. */
typedef struct {
	lv_area_t area[2];
	uint8_t *px[2];
	int n;
} send_job_t;
static QueueHandle_t send_q;
static SemaphoreHandle_t send_done;
/* Whoever talks to the panel holds it: the brightness is set by LVGL's task while a frame is on its way. */
static SemaphoreHandle_t panel_mx;
static lv_display_t *send_disp;
static uint16_t *send_buf[2];
static atomic_int send_left; /* transfers of the job still to end */

static bool IRAM_ATTR sent_one(void)
{
	if (atomic_fetch_sub(&send_left, 1) != 1) return false;
	lv_display_flush_ready(send_disp);
	return true;
}

static int send_rows(const lv_area_t *a) { return (SEND_BYTES / 2 / lv_area_get_width(a)) & ~1; }

/* Two pixels at a time, the bytes of each swapped: the panel takes RGB565 big-endian. (An area's width is even.) */
static void IRAM_ATTR copy_swapped(uint16_t *to, const uint16_t *from, size_t px)
{
	uint32_t *t = (uint32_t *)to;
	const uint32_t *f = (const uint32_t *)from;
	for (size_t i = 0; i < px / 2; i++) {
		uint32_t v = f[i];
		t[i] = (v & 0x00FF00FF) << 8 | (v >> 8 & 0x00FF00FF);
	}
}

/* One piece of an area, the rows from y on; returns the row after it. */
static int send_piece(const lv_area_t *a, const uint16_t *px, int y)
{
	static int k;
	int w = lv_area_get_width(a), h = LV_MIN(send_rows(a), a->y2 - y + 1);
	/* free: the call below returned only after the transfer before its own had ended */
	uint16_t *b = send_buf[k ^= 1];
	copy_swapped(b, px + (size_t)(y - a->y1) * w, (size_t)w * h);
	esp_err_t err = ESP_FAIL;
	for (int i = 0; i < 3 && err != ESP_OK; i++) {
		if (i) vTaskDelay(1);
		err = esp_lcd_panel_draw_bitmap(panel, a->x1, y, a->x2 + 1, y + h, b);
	}
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "draw bitmap failed");
		if (sent_one()) xSemaphoreGive(send_done);
	}
	return y + h;
}

static void send_task(void *arg)
{
	(void)arg;
	send_job_t j;
	for (;;) {
		if (xQueueReceive(send_q, &j, portMAX_DELAY) != pdTRUE) continue;
		int pieces = 0;
		for (int i = 0; i < j.n; i++) pieces += (lv_area_get_height(&j.area[i]) + send_rows(&j.area[i]) - 1) / send_rows(&j.area[i]);
		xSemaphoreTake(panel_mx, portMAX_DELAY);
		atomic_store(&send_left, pieces);
		/* two areas go down the screen side by side, not one after the other: the panel shows its memory while it is
		 * written, and one eye would be a refresh ahead of the other */
		int y[2] = {j.area[0].y1, j.n > 1 ? j.area[1].y1 : INT32_MAX};
		while (pieces--) {
			int i = y[0] > j.area[0].y2 || (j.n > 1 && y[1] <= j.area[1].y2 && y[1] < y[0]) ? 1 : 0;
			y[i] = send_piece(&j.area[i], (const uint16_t *)j.px[i], y[i]);
		}
		xSemaphoreGive(panel_mx);
	}
}

static bool IRAM_ATTR send_finished(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ed, void *ctx)
{
	(void)io;
	(void)ed;
	(void)ctx;
	BaseType_t woken = pdFALSE;
	if (sent_one()) xSemaphoreGiveFromISR(send_done, &woken);
	return woken == pdTRUE;
}

static void send_wait(lv_display_t *d)
{
	(void)d;
	xSemaphoreTake(send_done, portMAX_DELAY);
}

/* A small area with another one to follow (the first eye) waits for it: both reach the panel together, however long the
 * second one takes to paint. Larger ones go at once, so that LVGL paints while they are on their way. */
#define SEND_HOLD_PX (BSP_LCD_H_RES * BSP_LCD_V_RES / 3)
static void send_flush(lv_display_t *d, const lv_area_t *area, uint8_t *px)
{
	static send_job_t j;
	j.area[j.n] = *area;
	j.px[j.n++] = px;
	bool last = lv_display_flush_is_last(d);
	if (j.n == 1 && !last && lv_area_get_size(area) <= SEND_HOLD_PX) {
		lv_display_flush_ready(d); /* on to the other buffer */
		return;
	}
	/* the last transfer is over (LVGL waited for it): a wakeup left from it must not end the wait for this one */
	xSemaphoreTake(send_done, 0);
	bool both = j.n == 2;
	xQueueSend(send_q, &j, portMAX_DELAY);
	j.n = 0;
	if (both && !last) {
		/* LVGL paints on in the first buffer, which it believes free: not before it is */
		send_wait(d);
		lv_display_flush_ready(d);
	}
}

/* The panel's brightness, kept apart from the frames (linked with --wrap, CMakeLists.txt). */
esp_err_t __real_bsp_display_brightness_set(int pct);
esp_err_t __wrap_bsp_display_brightness_set(int pct)
{
	if (!panel_mx) return __real_bsp_display_brightness_set(pct);
	xSemaphoreTake(panel_mx, portMAX_DELAY);
	esp_err_t err = __real_bsp_display_brightness_set(pct);
	xSemaphoreGive(panel_mx);
	return err;
}

static bool send_start(lv_display_t *disp)
{
	send_q = xQueueCreate(2, sizeof(send_job_t));
	send_done = xSemaphoreCreateBinary();
	for (int i = 0; i < 2; i++) send_buf[i] = heap_caps_aligned_alloc(64, SEND_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
	if (!send_q || !send_done || !send_buf[0] || !send_buf[1]) return false;
	panel_mx = xSemaphoreCreateMutex();
	if (!panel_mx) return false;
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

static void deep_sleep(void)
{
	rtc_gpio_pulldown_en(WAKE_GPIO);
	rtc_gpio_pullup_dis(WAKE_GPIO);
	esp_sleep_enable_ext0_wakeup(WAKE_GPIO, 1);
	plog_flush();
	esp_deep_sleep_start();
}

void power_sleep(void)
{
	ESP_LOGI(TAG, "deep sleep until the button");
	quiet();
	deep_sleep();
}

void power_off(void)
{
	ESP_LOGW(TAG, "power off until the button");
	quiet();
	plog_flush();
	battery_power_off();
	ESP_LOGE(TAG, "the PMIC did not power off: deep sleep");
	deep_sleep();
}
