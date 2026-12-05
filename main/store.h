#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORE_MAX_NETS 6

typedef struct {
	char ssid[33];
	char pass[65];
} store_net_t;

void store_init(void);
int store_nets(store_net_t *out, int max);
void store_net_save(const char *ssid, const char *pass);
void store_net_forget(const char *ssid);
bool store_get_str(const char *key, char *buf, size_t len);
void store_set_str(const char *key, const char *value);
bool store_get_blob(const char *key, void *buf, size_t len);
void store_set_blob(const char *key, const void *buf, size_t len);
void store_erase(const char *key);
int32_t store_get_i32(const char *key, int32_t def);
void store_set_i32(const char *key, int32_t value);
