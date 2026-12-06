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
#define REG_INTEN2 0x41  /* IRQ enables, second byte */
#define REG_INTSTS2 0x49 /* IRQ status, second byte (write 1 to clear) */
#define PKEY_SHORT 0x08  /* power key pressed briefly */

#define BOOT_GPIO GPIO_NUM_0 /* BOOT key: low while pressed */
#define TICK_MS 50
#define POLL_MS 15000

static const char *TAG = "battery";
static i2c_master_dev_handle_t dev;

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

static bool pkey_pressed(void)
{
	uint8_t st;
	if (!rd(REG_INTSTS2, &st) || !(st & PKEY_SHORT)) return false;
	uint8_t w[2] = {REG_INTSTS2, PKEY_SHORT};
	i2c_master_transmit(dev, w, 2, 100);
	return true;
}

/* Battery every 15 s; the keys every 50 ms (the power key through the PMIC's interrupt flag, BOOT on its pin). */
static void poll_task(void *arg)
{
	(void)arg;
	int last = -1;
	int since = POLL_MS;
	bool boot_was = false;
	for (;;) {
		if (since >= POLL_MS) {
			since = 0;
			battery_t b = read_state();
			int packed = battery_pack(&b);
			if (packed != last) {
				last = packed;
				app_post(EV_BATTERY, packed, NULL);
			}
		}
		if (pkey_pressed()) {
			ESP_LOGI(TAG, "power key");
			app_post(EV_BUTTON, 0, NULL);
		}
		bool boot = gpio_get_level(BOOT_GPIO) == 0;
		if (boot && !boot_was) {
			ESP_LOGI(TAG, "boot key");
			app_post(EV_BUTTON, 1, NULL);
		}
		boot_was = boot;
		vTaskDelay(pdMS_TO_TICKS(TICK_MS));
		since += TICK_MS;
	}
}

void battery_start(void)
{
	if (bsp_i2c_init() != ESP_OK) return;
	i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
	if (!bus || i2c_master_probe(bus, AXP_ADDR, 100) != ESP_OK) {
		ESP_LOGW(TAG, "no AXP2101 on the bus: no battery level");
		return;
	}
	i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP_ADDR, .scl_speed_hz = 400000};
	if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return;
	uint8_t id = 0;
	if (!rd(REG_CHIP_ID, &id) || id != AXP_CHIP_ID) {
		ESP_LOGW(TAG, "the PMIC is not an AXP2101 (id 0x%02x)", id);
		i2c_master_bus_rm_device(dev);
		return;
	}
	set_bits(REG_BAT_DET, 0x01);
	set_bits(REG_ADC_CTRL, 0x01);
	set_bits(REG_INTEN2, PKEY_SHORT);
	uint8_t clr[2] = {REG_INTSTS2, PKEY_SHORT};
	i2c_master_transmit(dev, clr, 2, 100);
	gpio_config_t io = {.pin_bit_mask = 1ULL << BOOT_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
	gpio_config(&io);
	xTaskCreate(poll_task, "battery", 3072, NULL, 2, NULL);
}
