# yenapin

Firmware for the pin: a round 1.75" touch screen on your desk that talks with [yena](https://github.com/hyenayena)'s chat. You talk to the chat, or write to it when yena has no voice, and answer its questions and tool permissions on the pin. yena's side is the `pin` module.

Board: Waveshare ESP32-S3-Touch-AMOLED-1.75 (466×466 CO5300 AMOLED over QSPI, CST9217 touch, ESP32-S3 with 8 MB PSRAM and 32 MB flash).

## What it does
- Wi-Fi: pick a network from a scan, type the password on the pin; up to 6 networks are remembered and the strongest one in range is joined at boot and after a drop.
- Voice (yena's `voice` module; PROTOCOL.md, Voice): hold the lower key (BOOT), speak, let go; the message goes to the chat and its
  answer is spoken. There is no keyboard and no chat text then, only the eyes: they listen while the key is held,
  think, speak, and make a face with a short line of text when something is wrong. A tap of the key silences the
  speech, or stops the answer when nothing is being said. Tool permissions still come as cards to touch; a question is
  answered by touch or by voice. When the module cannot work (no models, no key) the pin keeps its eyes and says why.
  A recording is at most 60 s. Volume is in the settings: 70 (the default) is as loud as the speech goes without distortion, above it the loudest words may rasp.
- Keyboard (when yena has no voice module, and for Wi-Fi and addresses): QWERTY and Ukrainian rows (messages only, a key switches) shaped to the round screen. A key shows big above your finger while you press it and types when you lift it, so you can slide to the right one. Shift (once), digits and symbols.
- Chat: messages and answers in a scrolling column, the answer as it is written, what the chat is doing, a stop button and a spinning ring while it works.
  The column stops at the band with the buttons, so scrolling draws only what shows; an answer being written follows
  the end only while you are there (scroll back and it leaves you reading) and moves without an animation, so the
  screen is drawn again only where the text changed; the TrueType fonts skip kerning, which made every frame dearer.
- Asks: a tool permission is a card with Allow and Deny; a question shows its options as buttons (multi-select with Done), Other for your own answer, Dismiss.
- Logs: every ESP_LOG line is kept in a 1 MiB ring in flash (it outlives sleep, resets and power loss) until yena has taken it; the pin tells yena how many lines wait when it connects and asks for a transfer when the ring is three quarters full (PROTOCOL.md, Logs).
- Debug mode (Settings → Debug mode, or `pin debug on|off` in yena, applied at the next connection): an FPS counter on screen, `jank`/`perf` lines in the log, and the pin never falls asleep
  (on the battery that empties it).
- Updates: yena offers newer firmware; the pin downloads it, checks its SHA-256, flashes the other slot and reboots, and rolls back if the new image never reaches yena. Once confirmed, the update has the pin to itself: touch and the button are off, the eyes and props stop, the connection to yena closes, asks are dropped and Wi-Fi power saving is off. A slice of pizza on screen, in 3D, is bitten from the tip to the crust as the download goes, with the percent under it (`main/slice.c`: painted only when a bite comes); the crust goes last, the screen fades to dark and the pin restarts on its eyes. A failed update shows the reason and restarts the pin too.
- Eyes: two eyes live above every screen (small over the keyboard and asks). Emotions come from
  yena (edited on its `/pin/eyes` page, up to 64) and four are built in (four more are for talking); Settings → Emotions plays one and keeps it.
- Cartoon eyes: an emotion has up to three animations (`loop`/`keys`, then `more`), played in a random order one
  loop at a time. Besides the shape a pose can move the pair (`x`, `y`), make one eye bigger (`asym`), wink (`wink`,
  drawn as ^), turn the eyes into hearts (`heart`) or the pupils into gold stars (`star`), cross the eyes out (`ko`),
  run a tear (`tear` 0→1 over a key span) and shake; it can turn each eye (`roll`), make it egg-shaped (`taper`),
  make the pupils tall or flat (`ph`), drop one upper lid (`lidasym`), cross the eyes (`cross`), turn or tilt the
  head (`yaw`, `hroll`), add red veins (`veins`) or water on the lower lid (`wet`); the emotion's color tints the
  whites and an optional `mark` ("?", "zZ", up to 8 ASCII characters) bobs above them. `bounce` makes the springs
  overshoot and spring back. Whatever a pose asks, the pair is shrunk to stay inside the round screen.
- Drawing (`main/eyes_draw.c`): every part of an eye is a signed distance, so edges are antialiased by the distance
  itself; 16 px squares far from every edge are filled whole, the rest split down to 4 px, where each part's distance
  is a plane through three samples (the hot code runs from IRAM). Each eye is its own image (RGB565 on the home,
  ARGB8888 where something lies behind) with a front and a back buffer: the two eyes are painted at once by two helper
  tasks (one per core), only when they changed (a move by whole pixels shifts the image instead; they move by quarters of one), and only the pixels
  that differ from the shown image are sent to the screen. Frames come on a fixed 30 per second schedule; big eyes on
  the home run at about 26–30 frames a second.
- Home: a set-up pin shows only its eyes, big, until the top key (PWR) is pressed; the button
  toggles back (the screen fades into the dark and the eyes come out of it), and a minute without touches returns to the eyes (not while an ask, a confirmation, the keyboard or
  an update is open). Asks come up over the eyes. The first press or touch on a dark screen only wakes it.
- The home's pages, a swipe up or down: the eyes, Wi-Fi, the link to yena, the battery, the settings, the updates. The link
  is a yellow 3D paw whose pads turn dark as the waves of the Wi-Fi logo light up, a step each: the big pad (a server is set),
  then the toes from left to right: Wi-Fi, yena answers, the keys agreed, online. The toe of the step under way blinks;
  a tap opens the server's address. A tap on the Wi-Fi logo opens the networks. These two pages are the only screens
  of connecting: while the pin is being set up or has lost the connection, the home stands on the one it is at and
  goes on to the next by itself, then to the chat; the pairing code shows under the paw,
  steady through reconnects and lit for its 10 minutes.
- Pair again: Settings → Pair again shows a new code for `pin pair <code>`; Wi-Fi stays, and so does the old pairing
  until the new one is done (a tap on the paw, a code nobody typed or a restart goes back to it).
- Back: swipe from the left edge (the screen follows your finger); there are no Back buttons.
- The character lives inside the pin: after 90 s without touches (Settings → Screen off after: 30 s to 10 min; no dim step before) it looks to one side and walks
  out past the edge of the screen, bobbing with its steps, and the screen goes dark (AMOLED burn-in). A touch, the
  button or an ask wakes the screen and it walks back in from the other side, settles and looks back where it came
  from (also at power on); a touch while it is leaving calls it back. Half of the times, by chance, the screen fades
  into the dark instead and the eyes come out of it.
- Charging, on the eyes: it drinks through a straw from a cup of iced matcha that peeks out at the bottom edge, where
  the USB port is (`main/sip.c`), emptier the fuller the battery; a smile when the battery is full, a surprised mouth when the cable goes. It starts and
  ends with the cable, within a second; on a full battery the cable gets a few sips. Another mood hides the straw.
- Sleep: once the screen is dark the pin sleeps deeply: Wi-Fi and the connection to yena are off, the panel and the
  touch are in their sleep modes, nothing is polled; only the top key (PWR) wakes it. It then starts again on its
  eyes and joins Wi-Fi and yena in the background (the chat comes back with `sync`). A running update keeps the screen lit;
  an unconfirmed update keeps it up, dark, until it ends. So does a talk: recording and
  speaking keep the screen lit, and the pin stays up while the chat still works on what was said (until half an hour
  passes without news from it). While awake the connection is pinged once a minute.
- Keys: the top one (PWR, the AXP2101's power key, which the board also brings to GPIO3, high while pressed) wakes
  the pin and toggles the home; a long press powers the board off in the PMIC. The lower one (BOOT, GPIO0) is
  held to talk; it does not wake a sleeping pin, and held while the power comes on it starts the chip's download mode.
  GPIO3 is watched through its interrupt, not polled, and wakes the pin from deep sleep (ext0).
- Empty battery: the pin stops at 5 % (or 3.3 V under load) without USB power, not at the gauge's 0 %, so the cell is
  kept off its bottom: it shows a small dim sad face and the battery with its percent for a moment, then the AXP2101
  cuts the power (nothing drains the cell, not even deep sleep); a press of the top key powers it on and shows them
  again, until it is plugged in. The PMIC's own power-off voltage is raised from 2.6 V to 3.2 V, so a pin left asleep
  for days stops there too. The battery page's estimates count only what is left above the cutoff.

## First start
1. Choose your Wi-Fi and type its password.
2. Type yena's address, e.g. `https://yena.example.com` (or `http://192.168.1.10` on your own network).
3. The pin shows a code. In yena (once: `account grant pin`): `pin pair <code> [name]`.

The protocol, its keys and the update rules are in [PROTOCOL.md](PROTOCOL.md).

## Building
ESP-IDF 5.5 or newer (CI builds with 6.0):

```
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/cu.usbmodem101 flash monitor
```

Releases: bump `version.txt`, tag `v<version>`; the release workflow builds `yenapin.bin` (plus the bootloader and partition table for a first flash over USB) with `SHA256SUMS`, signed with yena's release key (`release/sign.sh`; the secret `YENA_RELEASE_KEY`). yena checks the signature with the key in its `pin` module ([`release/release-key.pub`](release/release-key.pub)) and offers no other firmware. The tag has to be on `main`. In yena: `pin firmware fetch`, then the pins offer the update.

## Layout
- `main/main.c` the app task: one queue of events from the UI, Wi-Fi, the link and OTA, and the screen state machine
- `main/ui.c` how the LVGL interface starts; its screens each in a `main/ui_*.c`: the home's pages, Wi-Fi list, keyboard, chat, settings, asks, the update's pizza. What they share is in `main/ui_int.h`
- `main/audio.c` the microphones and the speaker: a recording streamed to yena, speech played from a buffer; `main/talk_key.c` the lower key
- `main/wifi.c` scan, join, remembered networks, reconnects
- `main/link.c` the WebSocket to yena, pairing and the sealed session; `main/proto.c` the cryptography
- `main/eyes.c` the eyes: emotions (`main/eyes/*.json` built in), springs, blinks, each eye's geometry; `main/eyes_draw.c` paints an eye
- `main/ota.c` the update; `main/store.c` NVS
- `main/plog.c` the log: catches ESP_LOG output, keeps it in RTC memory, then in a flash ring registered at start past `ota_1` (not in `partitions.csv`: OTA never rewrites the partition table), and hands out the parts for a transfer
- `main/power.c` starts the panel and the touch (keeping their handles) and puts the pin into deep sleep or powers it off

Battery: the board's AXP2101 PMIC (I2C 0x34, chip id 0x4A) is read every 15 s while awake, the cable several times a second
(`main/battery.c`, `main/cable.h`): the chat screen
shows a battery with the percent inside, filled to the level, and a bolt while USB power is in; the menu adds a line.
Without the PMIC or a battery the indicator stays hidden.

Host test: `tools/host/run.sh` (after `idf.py build`, needs clang) runs `ui.c`, `ui_*.c`, `eyes.c`, `eyes_draw.c` and `emoji.c` with the real
LVGL on the computer under AddressSanitizer through boot, screen changes in quick succession, settings, emotions,
keyboards, swipes, asks, talking and an update; run it before a release. With `EMOTIONS=<folder>` it also plays every emotion there
and shoots it three times (`build/host/eyes_<name>_<k>.ppm`; the waits in ms from `EYES_SHOTS`, default `1100,730,730`). A failed LVGL check on the pin restarts it
(`main/lv_assert_reboot.h`), so a bad update rolls back by itself instead of freezing.

Log test: `tools/host/plog/run.sh` (needs gcc or clang) runs `main/plog.c` against a flash in memory under AddressSanitizer:
restarts, a crash, power loss, a full ring that wraps, a full memory buffer, a part cut short.

Talk test: `tools/host/talk/run.sh` (after `idf.py build`, needs clang or gcc; half a minute) runs `main/main.c` and `main/audio.c`
in real time against a made-up yena, speaker and microphone: the lower key pressed before, in and at the end of an answer, many
quick presses, late audio, a slow network, a lost connection.

Fonts: Inter (SIL Open Font License, `main/fonts/OFL.txt`).
Emoji: Noto Emoji images (Apache License 2.0, `main/emoji/LICENSE` and `NOTICE`), 1437 single code points at 22 px in
`main/emoji/emoji.bin`, drawn through an LVGL image font behind every text font. Rebuild with
`tools/emoji.py <noto-emoji checkout> [size]` (standard library only). Sequences (skin tones, ZWJ, flags, keycaps)
are folded by yena's pin module before they are sent.
