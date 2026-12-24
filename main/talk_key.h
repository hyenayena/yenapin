#pragma once
/* The lower key (BOOT, GPIO0, low while pressed): posts EV_TALK when it goes down and when it is let go. Held while the
 * pin powers on it starts the chip's download mode instead; a pin that is off or asleep does not see it (only PWR wakes). */
void talk_key_init(void);
