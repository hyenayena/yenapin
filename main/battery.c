#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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

static void poll_task(void *arg)
{
	(void)arg;
	int last = -1;
	for (;;) {
		battery_t b = read_state();
		int packed = battery_pack(&b);
		if (packed != last) {
			last = packed;
			app_post(EV_BATTERY, packed, NULL);
		}
		vTaskDelay(pdMS_TO_TICKS(POLL_MS));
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
	xTaskCreate(poll_task, "battery", 3072, NULL, 2, NULL);
}
