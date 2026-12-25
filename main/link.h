#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

typedef enum {
	LINK_OFF,
	LINK_CONNECTING,
	LINK_PAIRING,     /* data: the pairing code to show */
	LINK_PAIRED,
	LINK_ONLINE,      /* data: the pin's name in yena */
	LINK_OFFLINE,
	LINK_UNPAIRED,    /* yena does not know this pin: it offers a code (the key stays until a new one is agreed) */
	LINK_ERROR,       /* data: text */
} link_state_t;

void link_init(void);
/* server: "http(s)://host[:port]"; reconnects on its own until link_stop. */
void link_start(const char *server);
void link_stop(void);
bool link_online(void);
/* How far the link is: 0 stopped, 1 looking for yena, 2 yena answers, 3 the keys agreed, 4 online. */
int link_step(void);
/* Encrypts and sends one message; false when offline. Does not take ownership. */
bool link_send(const cJSON *msg);
/* Encrypts and sends a piece of a recording (at most 3200 bytes); false when offline. */
bool link_send_audio(const uint8_t *pcm, size_t len);
bool link_paired(void);
/* Pairs a paired pin again: the next link_start shows a new code. The old key stays, and is used again when the pairing
 * is given up (on = false), its code runs out or the pin restarts. */
void link_pair_again(bool on);
/* The link offers a code instead of using a key; by_user: because of link_pair_again. */
bool link_pairing(bool *by_user);
void link_forget(void);
