#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The microphones (ES7210) and the speaker (ES8311) for talking with yena: 16 kHz mono 16-bit PCM both ways. A
 * recording goes out over the link as it is made; speech comes in a few seconds ahead of the speaker. One at a time: a
 * recording ends the speech. The codecs run only meanwhile. */
#define AUDIO_RATE 16000
#define AUDIO_REC_MAX_MS 60000

void audio_init(int volume);
/* 0..100; heard from the next speech on, and at once in one that plays. */
void audio_volume(int pct);

/* Records until audio_rec_stop() or AUDIO_REC_MAX_MS, then posts EV_REC_DONE once all of it has been sent (i: 0, or 1
 * when the microphones do not start). */
void audio_rec_start(void);
void audio_rec_stop(void);

/* A piece of the speech `id` from yena (the link's task; never waits); no bytes: the speech is over. EV_SPEECH tells
 * when the speaker starts (i: 1) and falls silent (i: 0). */
void audio_speech(uint8_t id, const uint8_t *pcm, size_t len);
/* Silence at once; what still comes of the speech being played is ignored. */
void audio_hush(void);
/* A new connection: yena counts its speeches from the start again. */
void audio_new_link(void);
