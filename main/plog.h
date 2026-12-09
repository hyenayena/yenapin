#pragma once
/* The pin's own log: every ESP_LOG line, kept in flash until yena has taken it (PROTOCOL.md, "Logs"). */
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"

/* After store_init: registers the flash region, takes over the log output and starts the writer task. */
void plog_init(void);
/* Moves the lines collected in memory to flash (before deep sleep, before a transfer). */
void plog_flush(void);
/* Lines yena has not taken yet. */
int plog_count(void);
/* The flash region is at least three quarters full: the pin asks yena to take the logs. */
bool plog_full(void);
/* Flushes and returns the last part a transfer that starts now sends. */
uint32_t plog_cut(void);
/* The oldest part not taken yet, up to part `upto`, as a `logs` message; NULL when there is none. */
cJSON *plog_part(uint32_t upto);
/* yena has stored every part up to `id`. */
void plog_ack(uint32_t id);
