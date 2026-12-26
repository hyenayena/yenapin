#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERROR_CHECK(x) (void)(x)
#define ESP_LOGI(t, ...) (void)(t)
#define ESP_LOGW(t, ...) (void)(t)
#define ESP_LOGE(t, f, ...) fprintf(stderr, "E %s: " f "\n", t, ##__VA_ARGS__)
#define RTC_DATA_ATTR
#define IRAM_ATTR
#define MALLOC_CAP_SPIRAM 0
#define heap_caps_malloc(n, c) malloc(n)

#if defined(__GLIBC__) && (__GLIBC__ < 2 || __GLIBC_MINOR__ < 38)
size_t strlcpy(char *d, const char *s, size_t n);
#endif

/* FreeRTOS: a tick is a millisecond */
typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef struct sim_task *TaskHandle_t;
typedef struct sim_mutex *SemaphoreHandle_t;
typedef struct sim_buf *StreamBufferHandle_t;
typedef struct sim_buf *QueueHandle_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) (ms)
#define xPortGetCoreID() 0
int xTaskCreatePinnedToCore(void (*f)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *t, int core);
#define vTaskPrioritySet(t, p) (void)0
void vTaskDelay(TickType_t ms);
void xTaskNotifyGive(TaskHandle_t t);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ms);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t ms);
void xSemaphoreGive(SemaphoreHandle_t m);
StreamBufferHandle_t xStreamBufferCreateWithCaps(size_t n, size_t trigger, int caps);
size_t xStreamBufferSend(StreamBufferHandle_t b, const void *data, size_t n, TickType_t ms);
size_t xStreamBufferReceive(StreamBufferHandle_t b, void *data, size_t n, TickType_t ms);
void xStreamBufferReset(StreamBufferHandle_t b);
QueueHandle_t xQueueCreate(size_t n, size_t item);
int xQueueSend(QueueHandle_t q, const void *item, TickType_t ms);
int xQueueReceive(QueueHandle_t q, void *item, TickType_t ms);
size_t uxQueueSpacesAvailable(QueueHandle_t q);

/* ESP-IDF */
typedef void *esp_timer_handle_t;
typedef struct {
	void (*callback)(void *);
	const char *name;
} esp_timer_create_args_t;
int64_t esp_timer_get_time(void);
int esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *t);
int esp_timer_start_once(esp_timer_handle_t t, uint64_t us);
int esp_timer_stop(esp_timer_handle_t t);
int esp_event_loop_create_default(void);
typedef struct {
	const char *version;
} esp_app_desc_t;
const esp_app_desc_t *esp_app_get_description(void);
int esp_reset_reason(void);
void esp_restart(void);
int esp_sleep_get_wakeup_causes(void);
#define WIFI_PS_NONE 0
int esp_wifi_set_ps(int ps);

/* LVGL, by name only */
typedef struct lv_display lv_display_t;
typedef struct lv_font lv_font_t;
#define LV_MAX(a, b) ((a) > (b) ? (a) : (b))

/* The codecs */
typedef struct sim_codec *esp_codec_dev_handle_t;
typedef struct {
	int sample_rate, channel, bits_per_sample;
} esp_codec_dev_sample_info_t;
#define ESP_CODEC_DEV_OK 0
int esp_codec_dev_open(esp_codec_dev_handle_t d, esp_codec_dev_sample_info_t *fs);
int esp_codec_dev_close(esp_codec_dev_handle_t d);
int esp_codec_dev_read(esp_codec_dev_handle_t d, void *data, int n);
int esp_codec_dev_write(esp_codec_dev_handle_t d, void *data, int n);
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t d, int vol);
typedef struct {
	int vol;
	float db_value;
} esp_codec_dev_vol_map_t;
typedef struct {
	esp_codec_dev_vol_map_t *vol_map;
	int count;
} esp_codec_dev_vol_curve_t;
int esp_codec_dev_set_vol_curve(esp_codec_dev_handle_t d, esp_codec_dev_vol_curve_t *curve);
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t d, float db);
esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void);
esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void);
typedef struct {
	int clk_cfg, slot_cfg;
	struct {
		int mclk, bclk, ws, dout, din;
	} gpio_cfg;
} i2s_std_config_t;
#define I2S_STD_CLK_DEFAULT_CONFIG(r) 0
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(b, m) 0
#define BSP_I2S_MCLK 0
#define BSP_I2S_SCLK 0
#define BSP_I2S_LCLK 0
#define BSP_I2S_DOUT 0
#define BSP_I2S_DSIN 0
esp_err_t bsp_i2c_init(void);
esp_err_t bsp_audio_init(const i2s_std_config_t *cfg);
