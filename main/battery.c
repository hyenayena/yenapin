#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "bsp/esp32_s3_touch_amoled_1_75c.h"
#include "app.h"
#include "battery.h"

/* AXP2101 registers, checked against XPowersLib. The fuel gauge is on by default; its register also holds the
 * charger and watchdog bits, so it is left alone. */
#define AXP_ADDR 0x34
#define AXP_CHIP_ID 0x4A
#define REG_STATUS1 0x00   /* bit5 VBUS good, bit3 battery present */
#define REG_STATUS2 0x01   /* bits 6:5 current: 01 charging, 10 discharging */
#define REG_CHIP_ID 0x03
#define REG_ADC_CTRL 0x30   /* bit0 battery voltage measurement */
#define REG_BAT_DET 0x68    /* bit0 battery detection */
#define REG_PERCENT 0xA4
#define REG_INTEN2 0x41  /* IRQ enables, second byte: bits 3:0 the power key (short, long, falling, rising) */
#define REG_INTSTS2 0x49 /* IRQ status, second byte (write 1 to clear) */
#define PKEY_IRQS 0x0F

/* The top key is the PMIC's power key (PWR); the board also brings it to GPIO3, high while it is pressed, so the pin
 * sees it without asking the PMIC and can wake on it. The lower key (BOOT, GPIO0) has no function. */
#define KEY_GPIO GPIO_NUM_3
#define DEBOUNCE_MS 25
#define POLL_MS 15000

static const char *TAG = "battery";
static i2c_master_dev_handle_t dev; /* NULL without the PMIC */

static bool rd(uint8_t reg, uint8_t *val)
{
	return i2c_master_transmit_receive(dev, &reg, 1, val, 1, 100) == ESP_OK;
}

static bool set_bits(uint8_t reg, uint8_t bits)
{
	uint8_t v;
	if (!rd(reg, &v)) return false;
	if ((v & bits) == bits) return true;
	uint8_t w[2] = {reg, (uint8_t)(v | bits)};
	return i2c_master_transmit(dev, w, 2, 100) == ESP_OK;
}

static battery_t read_state(void)
{
	battery_t b = {0};
	uint8_t s1, s2, pct;
	if (!rd(REG_STATUS1, &s1) || !rd(REG_STATUS2, &s2)) return b;
	b.power = (s1 & 0x20) != 0;
	if (!(s1 & 0x08) || !rd(REG_PERCENT, &pct)) return b;
	b.known = true;
	b.percent = pct > 100 ? 100 : pct;
	b.charging = ((s2 >> 5) & 0x03) == 0x01;
	return b;
}

int battery_pack(const battery_t *b)
{
	return (b->percent & 0x7F) | (b->known ? 0x100 : 0) | (b->power ? 0x200 : 0) | (b->charging ? 0x400 : 0);
}

battery_t battery_unpack(int i)
{
	return (battery_t){.known = i & 0x100, .percent = i & 0x7F, .power = i & 0x200, .charging = i & 0x400};
}

static void clear_bits(uint8_t reg, uint8_t bits)
{
	uint8_t v;
	if (!rd(reg, &v) || !(v & bits)) return;
	uint8_t w[2] = {reg, (uint8_t)(v & ~bits)};
	i2c_master_transmit(dev, w, 2, 100);
}

bool battery_read(battery_t *b)
{
	if (!dev) return false;
	*b = read_state();
	return true;
}

bool battery_empty(const battery_t *b) { return b->known && b->percent == 0 && !b->power; }

static TaskHandle_t task;

static void IRAM_ATTR key_isr(void *arg)
{
	BaseType_t woken = pdFALSE;
	vTaskNotifyGiveFromISR(task, &woken);
	portYIELD_FROM_ISR(woken);
}

/* Sleeps until the top key changes or the next battery reading is due (every 15 s): nothing polls in between. */
static void poll_task(void *arg)
{
	(void)arg;
	int last = -1;
	/* The press that woke the pin from deep sleep may still be held: only a new press counts. */
	bool key_was = gpio_get_level(KEY_GPIO) == 1;
	TickType_t next = xTaskGetTickCount();
	for (;;) {
		if (dev && (int32_t)(xTaskGetTickCount() - next) >= 0) {
			next = xTaskGetTickCount() + pdMS_TO_TICKS(POLL_MS);
			battery_t b = read_state();
			int packed = battery_pack(&b);
			if (packed != last) {
				last = packed;
				app_post(EV_BATTERY, packed, NULL);
			}
		}
		TickType_t wait = portMAX_DELAY;
		if (dev) {
			int32_t left = (int32_t)(next - xTaskGetTickCount());
			wait = left > 0 ? (TickType_t)left : 0;
		}
		if (ulTaskNotifyTake(pdTRUE, wait)) vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
		bool key = gpio_get_level(KEY_GPIO) == 1;
		if (key && !key_was) {
			ESP_LOGI(TAG, "top key");
			app_post(EV_BUTTON, 0, NULL);
		}
		key_was = key;
	}
}

void battery_init(void)
{
	if (bsp_i2c_init() != ESP_OK) return;
	i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
	if (!bus || i2c_master_probe(bus, AXP_ADDR, 100) != ESP_OK) {
		ESP_LOGW(TAG, "no AXP2101 on the bus: no battery level");
		return;
	}
	i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP_ADDR, .scl_speed_hz = 400000};
	if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) {
		dev = NULL;
		return;
	}
	uint8_t id = 0;
	if (!rd(REG_CHIP_ID, &id) || id != AXP_CHIP_ID) {
		ESP_LOGW(TAG, "the PMIC is not an AXP2101 (id 0x%02x)", id);
		i2c_master_bus_rm_device(dev);
		dev = NULL;
		return;
	}
	set_bits(REG_BAT_DET, 0x01);
	set_bits(REG_ADC_CTRL, 0x01);
	/* The key is read on GPIO3: the PMIC's key interrupts stay off (older firmware turned the short press on, and the
	 * PMIC keeps it across restarts). A long press still powers the board off in the PMIC itself. */
	clear_bits(REG_INTEN2, PKEY_IRQS);
	uint8_t clr[2] = {REG_INTSTS2, PKEY_IRQS};
	i2c_master_transmit(dev, clr, 2, 100);
}

void battery_start(void)
{
	gpio_config_t io = {
		.pin_bit_mask = 1ULL << KEY_GPIO,
		.mode = GPIO_MODE_INPUT,
		.pull_down_en = GPIO_PULLDOWN_ENABLE,
		.intr_type = GPIO_INTR_ANYEDGE,
	};
	gpio_config(&io);
	xTaskCreate(poll_task, "battery", 3072, NULL, 2, &task);
	/* The touch driver has installed the interrupt service already (installing it twice logs an error). */
	if (gpio_isr_handler_add(KEY_GPIO, key_isr, NULL) == ESP_ERR_INVALID_STATE) {
		gpio_install_isr_service(0);
		gpio_isr_handler_add(KEY_GPIO, key_isr, NULL);
	}
}
