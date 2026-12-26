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

/* What a press finds. */
enum {
	SPEECH_NONE,
	SPEECH_PAUSES, /* yena has begun to speak and has more to say, but nothing sounds now */
	SPEECH_SOUNDS,
};

/* Cuts the speech and records at once, until audio_rec_stop() or AUDIO_REC_MAX_MS; returns what was cut (SPEECH_*).
 * The recording waits in memory until audio_rec_send(): then it goes out as it is made, and EV_REC_DONE comes once all
 * of it has been sent (i: 0, or 1 when the microphones do not start). Not before the last one's EV_REC_DONE. */
int audio_rec_start(void);
void audio_rec_send(void);
/* drop: what is not sent yet is thrown away. */
void audio_rec_stop(bool drop);

/* A piece of the speech `id` from yena (the link's task; never waits); no bytes: the speech is over. EV_SPEECH tells
 * when the speaker starts (i: 1) and falls silent (i: 0). */
void audio_speech(uint8_t id, const uint8_t *pcm, size_t len);
/* Silence at once. All speech that still comes is of an old answer and is ignored, until yena has heard the next
 * recording. Returns what was cut (SPEECH_*). */
int audio_hush(void);
/* The same, but only when the speaker sounds; otherwise nothing changes. */
int audio_interrupt(void);
/* The recording `no` (1 up) is about to be finished: its `heard` lets speech in again. */
void audio_expect(uint32_t no);
/* yena has heard the recording `no`, 0 when it does not say which (the link's task, before the speech that follows). */
void audio_heard(uint32_t no);
/* A new connection: yena counts its speeches from the start again. */
void audio_new_link(void);
