#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include <sys/time.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/semphr.h"
#include "store.h"
#include "bsp/esp32_s3_touch_amoled_1_75c.h"
#include "app.h"
#include "battery.h"

/* AXP2101 registers, checked against XPowersLib. The fuel gauge is on by default; its register also holds the
 * charger and watchdog bits, so it is left alone. */
#define AXP_ADDR 0x34
#define AXP_CHIP_ID 0x4A
#define REG_STATUS1 0x00   /* bit5 VBUS good, bit3 battery present */
#define REG_STATUS2 0x01   /* bits 6:5 current: 01 charging, 10 discharging */
#define REG_COMMON 0x10    /* bit0 soft power-off */
#define REG_VOFF 0x24      /* bits 2:0 the PMIC's own power-off voltage, 2.6 V + n * 0.1 V */
#define REG_ONLEVEL 0x27   /* bits 1:0 how long the power key is pressed to power on: 128 ms, 512 ms, 1 s, 2 s */
#define REG_CHIP_ID 0x03
#define REG_ADC_CTRL 0x30   /* bit0 battery voltage measurement */
#define REG_BAT_DET 0x68    /* bit0 battery detection */
#define REG_PERCENT 0xA4
#define REG_VBAT_H 0x34 /* battery voltage, 14 bits in mV */
#define REG_VBAT_L 0x35
#define REG_INTEN2 0x41  /* IRQ enables, second byte: bits 3:0 the power key (short, long, falling, rising) */
#define REG_INTSTS2 0x49 /* IRQ status, second byte (write 1 to clear) */
#define PKEY_IRQS 0x0F

/* The top key is the PMIC's power key (PWR); the board also brings it to GPIO3, high while it is pressed, so the pin
 * sees it without asking the PMIC and can wake on it. The lower key (BOOT, GPIO0) has no function. */
#define KEY_GPIO GPIO_NUM_3
#define DEBOUNCE_MS 25
#define POLL_MS 15000

/* The pin stops at 5 % (or 3.3 V under load), not at the gauge's 0 %: a Li-ion cell kept off its bottom ages slower,
 * and the PMIC's own floor (3.2 V instead of 2.6) stops even a sleeping pin draining it further. */
#define CUTOFF_PCT 5
#define CUTOFF_MV 3300
#define VOFF_MV 3200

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

/* The battery's voltage in mV (0 when unread): only logged, next to the gauge's percent, to check the gauge. */
static int read_mv(void)
{
	uint8_t h, l;
	if (!rd(REG_VBAT_H, &h) || !rd(REG_VBAT_L, &l)) return 0;
	return ((h & 0x3F) << 8) | l;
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
	b.mv = read_mv();
	return b;
}


/* ---------- what the battery lasts ----------
 * The gauge gives whole percents, and a pin is awake for a minute or two at a time: the percents lost and the time
 * passed awake are summed over many stretches, and a rate is taken once the sum reaches DRAIN_MIN percents. A stretch
 * with USB power at either end, or one that gained, counts for nothing. The sums go to NVS before the power is cut
 * (nothing else survives it, not even the clock: what the pin loses while off is not measured). */
#define DRAIN_MIN 3
#define RATE_KEY "bat_ra" /* thousandths of a percent an hour */
#define DRAIN_KEY "bat_dr"

typedef struct {
	int32_t drop, secs; /* percents lost, seconds, awake */
} drain_t;
static drain_t drain;
/* the stretch running: where it started */
static struct {
	bool on;
	int pct;
	bool power;
	int64_t t; /* s */
} run;
static SemaphoreHandle_t drain_lock;
/* Until it has measured: the pin's 500 mAh cell at what such a board draws awake, about 140 mA (the AMOLED, the CPU,
 * Wi-Fi). Off, the AXP2101 takes 40 uA (its datasheet, typical) and the cell loses about as much as 20 uA by itself. */
#define BAT_MAH 500
#define ACTIVE_MA 140
#define OFF_UA 60
#define RATE_GUESS_ACTIVE (ACTIVE_MA * 100 * 1000 / BAT_MAH)
#define RATE_OFF (OFF_UA * 100 / BAT_MAH)
static int32_t rate = RATE_GUESS_ACTIVE; /* thousandths of a percent an hour */

static int64_t now_s(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec;
}

/* Ends the stretch running at b (counted in the sums) and starts the next. */
static void stretch(const battery_t *b)
{
	if (!b->known) return;
	if (drain_lock) xSemaphoreTake(drain_lock, portMAX_DELAY);
	int64_t t = now_s();
	if (run.on && !run.power && !b->power && b->percent <= run.pct && t > run.t) {
		drain.drop += run.pct - b->percent;
		drain.secs += (int32_t)(t - run.t);
		if (drain.drop >= DRAIN_MIN) {
			int32_t r = (int32_t)((int64_t)drain.drop * 3600 * 1000 / drain.secs);
			/* half the old, half the new: it follows a change of use without one stretch's luck */
			rate = (rate + r) / 2;
			store_set_i32(RATE_KEY, rate);
			ESP_LOGI(TAG, "awake: %d %% in %d min, now %.2f %%/h", (int)drain.drop, (int)(drain.secs / 60), rate / 1000.0);
			drain = (drain_t){0};
		}
	}
	run.on = true;
	run.pct = b->percent;
	run.power = b->power;
	run.t = t;
	if (drain_lock) xSemaphoreGive(drain_lock);
}

void battery_sleeping(void)
{
	if (!dev) return;
	battery_t b = read_state();
	stretch(&b);
	store_set_blob(DRAIN_KEY, &drain, sizeof(drain));
}

battery_est_t battery_estimate(int percent)
{
	battery_est_t e = {-1, -1};
	percent = percent > CUTOFF_PCT ? percent - CUTOFF_PCT : 0;
	if (rate > 0) e.active_min = (int)((int64_t)percent * 60 * 1000 / rate);
	e.sleep_min = (int)((int64_t)percent * 60 * 1000 / RATE_OFF);
	return e;
}

int battery_pack(const battery_t *b)
{
	/* the voltage by 10 mV, so a reading that only wobbles is not a change */
	return (b->percent & 0x7F) | (b->known ? 0x100 : 0) | (b->power ? 0x200 : 0) | (b->charging ? 0x400 : 0) |
		((b->mv / 10 > 1023 ? 1023 : b->mv < 0 ? 0 : b->mv / 10) << 11);
}

battery_t battery_unpack(int i)
{
	return (battery_t){.known = i & 0x100, .percent = i & 0x7F, .power = i & 0x200, .charging = i & 0x400,
		.mv = ((i >> 11) & 0x3FF) * 10};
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

bool battery_empty(const battery_t *b)
{
	return b->known && !b->power && (b->percent <= CUTOFF_PCT || (b->mv > 0 && b->mv < CUTOFF_MV));
}

void battery_power_off(void)
{
	if (!dev) return;
	set_bits(REG_COMMON, 0x01);
	vTaskDelay(pdMS_TO_TICKS(500));
}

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
				ESP_LOGI(TAG, "%d mV, gauge %d %%%s%s", b.mv, b.percent, b.power ? ", USB power" : "",
					b.charging ? ", charging" : "");
				/* every change ends a stretch awake (a gained percent or USB power drops it from the sums) */
				stretch(&b);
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
	uint8_t voff;
	if (rd(REG_VOFF, &voff)) {
		uint8_t want = (uint8_t)((voff & 0xF8) | ((VOFF_MV - 2600) / 100));
		if (want != voff) i2c_master_transmit(dev, (uint8_t[]){REG_VOFF, want}, 2, 100);
	}
	/* A tap powers the pin on (it is off whenever it waits for the key). The PMIC keeps this while a cell is connected. */
	clear_bits(REG_ONLEVEL, 0x03);
	/* The key is read on GPIO3: the PMIC's key interrupts stay off (older firmware turned the short press on, and the
	 * PMIC keeps it across restarts). A long press still powers the board off in the PMIC itself. */
	clear_bits(REG_INTEN2, PKEY_IRQS);
	uint8_t clr[2] = {REG_INTSTS2, PKEY_IRQS};
	i2c_master_transmit(dev, clr, 2, 100);
}

void battery_start(void)
{
	drain_lock = xSemaphoreCreateMutex();
	rate = store_get_i32(RATE_KEY, RATE_GUESS_ACTIVE);
	if (!store_get_blob(DRAIN_KEY, &drain, sizeof(drain))) drain = (drain_t){0};
	/* awake: the first stretch starts here */
	if (dev) {
		battery_t b = read_state();
		stretch(&b);
	}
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
