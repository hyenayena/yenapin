#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "app.h"
#include "audio.h"
#include "talk_key.h"

#define KEY GPIO_NUM_0
#define SETTLE_MS 25

static TaskHandle_t task;

static void IRAM_ATTR edge(void *arg)
{
	(void)arg;
	BaseType_t woken = pdFALSE;
	vTaskNotifyGiveFromISR(task, &woken);
	portYIELD_FROM_ISR(woken);
}

static void run(void *arg)
{
	(void)arg;
	int was = 1;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		/* the contact bounces: look once it has been quiet for a moment */
		while (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SETTLE_MS))) {}
		int now = gpio_get_level(KEY);
		if (now == was) continue;
		was = now;
		/* the speech stops here, before anything the app's task may be busy with */
		app_post(EV_TALK, now == 0 ? 1 + audio_interrupt() : 0, NULL);
	}
}

void talk_key_init(void)
{
	const gpio_config_t io = {.pin_bit_mask = 1ULL << KEY, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_ANYEDGE};
	if (xTaskCreatePinnedToCore(run, "talk_key", 2560, NULL, 6, &task, CORE_SYS) != pdPASS) return;
	gpio_config(&io);
	gpio_install_isr_service(0); /* already installed by another driver: fine */
	gpio_isr_handler_add(KEY, edge, NULL);
}
