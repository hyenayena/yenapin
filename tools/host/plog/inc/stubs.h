#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_SIZE 0x104
typedef void *SemaphoreHandle_t; typedef void *TaskHandle_t; typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portMAX_DELAY 0
#define pdTRUE 1
#define taskENTER_CRITICAL(x) (void)0
#define taskEXIT_CRITICAL(x) (void)0
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void){return (void*)1;}
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
#define xPortInIsrContext() 0
#define xTaskNotifyGive(t) (void)0
#define ulTaskNotifyTake(a,b) ((void)0)
static inline int xTaskCreate(void(*f)(void*),const char*n,int s,void*a,int p,TaskHandle_t*h){*h=(void*)1;return 1;}
#define RTC_NOINIT_ATTR
#define MALLOC_CAP_SPIRAM 0
#define heap_caps_malloc(n,c) malloc(n)
typedef int (*vprintf_like_t)(const char*, va_list);
vprintf_like_t esp_log_set_vprintf(vprintf_like_t f);
void esp_log_line(char lvl,const char*tag,const char*fmt,...);
#define ESP_LOGI(t,...) esp_log_line('I',t,__VA_ARGS__)
#define ESP_LOGW(t,...) esp_log_line('W',t,__VA_ARGS__)
typedef enum {ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_SW, ESP_RST_BROWNOUT, ESP_RST_PANIC} esp_reset_reason_t;
esp_reset_reason_t esp_reset_reason(void);
typedef struct { int dummy; } esp_partition_t;
typedef int esp_partition_type_t; typedef int esp_partition_subtype_t;
#define ESP_PARTITION_TYPE_DATA 1
extern void *esp_flash_default_chip;
esp_err_t esp_flash_get_size(void*, uint32_t*);
esp_err_t esp_partition_register_external(void*,size_t,size_t,const char*,esp_partition_type_t,esp_partition_subtype_t,const esp_partition_t**);
esp_err_t esp_partition_read(const esp_partition_t*,size_t,void*,size_t);
esp_err_t esp_partition_write(const esp_partition_t*,size_t,const void*,size_t);
esp_err_t esp_partition_erase_range(const esp_partition_t*,size_t,size_t);
static inline const char*esp_err_to_name(esp_err_t e){return "err";}
