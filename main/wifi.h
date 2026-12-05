#pragma once
#include <stdbool.h>
#include <stdint.h>

#define WIFI_SCAN_MAX 20

typedef struct {
	char ssid[33];
	int8_t rssi;
	bool secure;
	bool saved;
} wifi_ap_t;

typedef struct {
	int count;
	wifi_ap_t aps[WIFI_SCAN_MAX];
} wifi_scan_t;

void wifi_init(void);
void wifi_scan(void);
/* Connects to one network; save: remember it after the first successful connection. */
void wifi_connect(const char *ssid, const char *pass, bool save);
/* Scans and joins the strongest remembered network; keeps retrying while none is in range. */
void wifi_auto(void);
bool wifi_is_up(void);
const char *wifi_ssid(void);
