#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app.h"

/* Every task made without a core (xTaskCreate and the like, ours and the libraries': lwIP, the websocket, the update,
 * the battery) is pinned to CORE_SYS: the interface's core runs only LVGL's task (power.c pins it). Linked with
 * --wrap=xTaskCreatePinnedToCore (CMakeLists.txt). */
BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t fn, const char *const name, const uint32_t stack, void *const arg,
		UBaseType_t prio, TaskHandle_t *const handle, const BaseType_t core);

BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t fn, const char *const name, const uint32_t stack, void *const arg,
		UBaseType_t prio, TaskHandle_t *const handle, const BaseType_t core)
{
	return __real_xTaskCreatePinnedToCore(fn, name, stack, arg, prio, handle, core == tskNO_AFFINITY ? CORE_SYS : core);
}
