#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Downloads url, checks size and SHA-256 (hex), writes the other slot and reboots; a failure is posted as EV_OTA_FAIL. */
void ota_start(const char *url, size_t size, const char *sha256_hex);
bool ota_running(void);
/* The running image is a fresh update yena has not confirmed yet. */
bool ota_pending(void);
/* Confirms a freshly updated image so the bootloader keeps it. */
void ota_confirm(void);
