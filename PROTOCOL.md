# PIN1: the pin and yena

One WebSocket, `ws://<host>/pin` or `wss://<host>/pin` (the server address the user typed, `http` → `ws`, `https` → `wss`). The pin connects out; nothing listens on the pin. The handshake uses text frames with JSON; after it every frame is binary and sealed. Both sides refuse anything else and close.

Primitives: X25519, HKDF-SHA256, HMAC-SHA256, ChaCha20-Poly1305 (IETF, 12-byte nonce, 16-byte tag). Base64 is the standard alphabet with padding. Firmware: libsodium; yena: `node:crypto` (`modules/pin/src/protocol.ts`).

## Pairing (once per pin)

The pin has no key yet, or pairs again. It makes a code of 12 characters from `0123456789ABCDEFGHJKMNPQRSTVWXYZ` (60 bits, a new one every 9 minutes), shows it, and connects:

1. pin → `{"t":"pair","v":1,"id":"<16 hex, random>","e":"<pin ephemeral X25519>","fw":"x.y.z"}`
2. yena → `{"t":"pair-wait","e":"<yena ephemeral X25519>"}` (at most 4 pins wait at once; a full list answers `error` `busy`; a new wait from the same address takes the place of the old one, which gets `error` `replaced`)
3. Both: `ss = X25519`, `okm = HKDF(salt = code as ASCII, ikm = ss, info = "yenapin-pair-v1" ‖ e_pin ‖ e_yena, 96)`, `kd = okm[0..32]`, `ky = okm[32..64]`, `dk = okm[64..96]`.
4. pin → `{"t":"pair-proof","m":"<HMAC(kd, \"device\")>"}`
5. The user types `pin pair <code> [name]` in yena (user-only). yena finds the waiting pin whose proof matches the code, gives it an id (`p` + 12 hex), stores `dk` in the account store (kind `pin`, account `pin-<name>`), and sends
   `{"t":"paired","dev":"<id>","m":"<HMAC(ky, \"yena:\" + id)>"}`
6. The pin checks `m`, stores `dev` and `dk` in NVS and goes on with the hello on the same connection.

A pin that still has a key (Pair again in its settings, or yena answered `unknown-device`) adds `"was":"<its id>","wm":"<HMAC(dk, \"again:\" + e)>"` to step 1, `e` as the base64 it sends. When the proof holds, the new key takes the old one's place under the same name; yena takes the old one until the pin has used the new. The pin keeps its old key until step 6.

A wait ends after 10 minutes (`error` `expired`); the pin then shows a new code. A passive listener learns nothing (the key needs the X25519 secret); an active one gets one guess at the code per pairing. Someone who poses as the server to the pin learns the pin's proof and could try the 2^60 codes offline: use `wss://` so the certificate rules that out.

## Session

1. pin → `{"t":"hello","v":1,"dev":"<id>","e":"<ephemeral>","n":"<16 random bytes>"}`
2. yena → `{"t":"hello","e":"<ephemeral>","n":"<16 random bytes>"}`, or `{"t":"error","code":"unknown-device"}` when it does not know the id (the pin offers a code and keeps its key until a new one is agreed), `"unavailable"` when it cannot read the key now (the pin tries again)
3. Both: `okm = HKDF(salt = dk, ikm = X25519, info = "yenapin-session-v1" ‖ len(dev) as one byte ‖ dev ‖ e_pin ‖ e_yena ‖ n_pin ‖ n_yena, 64)`; the pin sends with `okm[0..32]`, yena with `okm[32..64]`.
4. Every later frame is binary: `ChaCha20-Poly1305(key, nonce = 4 zero bytes ‖ counter as 8 bytes little endian, no associated data)` over UTF-8 JSON, or over audio (first byte `0x01`, see Voice); each direction counts from 0. A frame that does not open ends the connection.
5. The pin's first frame is `{"t":"auth","fw":"x.y.z","logs":<lines>,"push":true,"debug":false,"voice":true}`; yena answers `{"t":"ready","name":"<pin name>","logs":true,"debug":true}`. `logs` and `push` are about the pin's log (see Logs); `push` and the `logs` of `ready` are left out when false. `debug` in `auth` is the pin's debug mode; yena adds `debug` to `ready` only to change it (`pin debug`), and the pin stores the new mode as if it were set in its settings. `voice` says that the pin can talk (see Voice).

Fresh ephemeral keys on both sides give forward secrecy; the counters stop replays and reordering. At most 64 KiB per message.

## Messages after `ready`

pin → yena:
- `{"t":"sync"}`: yena answers with `chat`, `history`, the live text and the open asks
- `{"t":"send","x":"<text>"}`: a message to the chat (at most 4000 characters)
- `{"t":"answer","id":"<ask id>","k":"allow"|"deny"}`: a tool permission
- `{"t":"answer","id":"<ask id>","k":"answers","a":{"<question text>":"<answer>"}}`: a question (several options of a multi-select joined with `, `)
- `{"t":"stop"}`: interrupt the answer
- `{"t":"new"}`: a new chat
- `{"t":"update?"}`: is there newer firmware
- `{"t":"forget"}`: yena drops this pin's key

yena → pin:
- `{"t":"chat","state":"none"|"idle"|"running","title":"…"}`
- `{"t":"history","items":[{"r":"u"|"a","x":"…"}]}`, `{"t":"msg","r":"u"|"a","x":"…"}`: whole messages (plain text, markdown marks removed)
- `{"t":"delta","x":"…"}`: the tail of the answer being written (empty: none)
- `{"t":"act","x":"…"}`: what the chat is doing (a tool and its argument)
- `{"t":"ask","id":"…","k":"tool","tool":"Bash","x":"<command or path>","d":"<detail>"}`
- `{"t":"ask","id":"…","k":"q","qs":[{"q":"…","h":"<header>","m":false,"o":[{"l":"<label>","d":"<description>"}]}]}`
- `{"t":"asked","id":"…"}`: the ask was answered elsewhere or ended
- `{"t":"err","x":"…"}`
- `{"t":"emotion","e":{<emotion>}}`: an emotion of the eyes (yena's pin module documents the format); sent for each one after `ready` and again after an edit
- `{"t":"emotions","names":["calm",…]}`: the emotions yena has; the pin drops other ones it got earlier (the built-in ones stay)
- `{"t":"emote","name":"…"}`: play this emotion now (Play on pin in the editor)
- `{"t":"update","ver":"x.y.z","size":<bytes>,"sha":"<sha256 hex>","url":"/pin/fw/<token>"}`, or `{"t":"update","ver":""}` when there is nothing newer

## Voice

A pin whose `auth` has `"voice":true` talks with yena when yena has a voice module; without the field yena sends nothing of this. Audio is 16 kHz mono signed 16-bit little-endian PCM both ways.

1. Right after `ready`, and again whenever it changes, yena sends `{"t":"voice","mode":"none"|"on"|"off","why":"…"}`. `none`: no voice module, the chat is written on the keyboard. `on`: recognition and speech both work; the pin shows only its eyes. `off`: there is a module but it cannot work now, `why` in a line for the user; still only the eyes.
2. The pin starts a recording with `{"t":"rec","on":true,"n":<number>}` (`n` counts its recordings from 1; a pin before 0.8.4 sends none), sends its audio as sealed frames `0x01 ‖ 0x00 ‖ PCM` (at most 3200 bytes of PCM, 100 ms) as it is made, and ends it with `{"t":"rec","on":false}`; with `"cancel":true` yena throws it away and answers nothing. A recording is at most 60 s. A new one silences the speech at once; the chat goes on. When it comes while yena still turns the one before into text, that one still becomes a message (its answer is not spoken), unless the new one is cancelled, the one before was an `answer`, or the pin sends no `n`.
3. yena answers every recording that was not cancelled with exactly one `{"t":"heard","x":"<text>","n":<number>}`, in the order of the recordings and with the number of the recording when it had one (a yena before pin 0.11.7 sends no `n`); the text is empty when nothing was heard or it failed (an `err` with the reason comes first). The text goes to the chat as a message, except when the recording was started with `"answer":true`: then it is only returned, and the pin uses it as the answer to the open question.
4. The answer to a spoken message is spoken as it is written: frames `0x01 ‖ id ‖ PCM`, `id` 1 to 255, one for each speech; a frame without PCM ends it. yena sends at most about 4 s ahead of real time. A speech always follows the `heard` of its recording, so a pin that has silenced yena ignores every frame up to the `heard` of its next recording: they are of an old answer.
5. `{"t":"hush"}` from the pin: stop speaking.

## Logs

The pin keeps every ESP_LOG line in a 1 MiB ring of flash parts (up to 3056 bytes of text each), so the lines outlive sleep, resets and power loss; the last lines before a crash wait in RTC memory and reach flash on the next start. A part leaves the ring only when yena has stored it, or when the ring overwrites it.

1. In `auth`, `logs` is the number of lines yena has not taken yet. `push` is the pin asking for a transfer: at least three quarters of the ring hold parts yena has not taken.
2. yena asks with `"logs":true` in `ready` when there is at least one line and: there are more than yena's limit, the pin asked (`push`), or the user made the next transfers mandatory (`pin logs force`).
3. The pin sends the parts it holds at that moment, oldest first, one at a time: `{"t":"logs","id":<part number>,"boot":<start number>,"n":<lines>,"x":"<text, lines ending in \n>","left":<lines in the parts after this one>}`. Lines logged during the transfer wait for the next one.
4. yena stores the part and answers `{"t":"logs-ok","id":<part number>}`; the pin then counts every part up to `id` as taken and sends the next one. A transfer cut by a lost connection goes on from the first part not taken at the next one yena asks for.

Part numbers grow by one for each part and never repeat on a pin; `boot` grows by one at every start (a wake from sleep is a start), and each line begins with ESP_LOG's level letter and its milliseconds since that start.

## Firmware updates

yena hands out one image, a GitHub release of this repository (`pin firmware fetch`). The download is a plain GET of `url` on the server address; the token in it is valid 10 minutes. The pin checks the size and the SHA-256 it got over the sealed channel, writes the other OTA slot, checks that the image is `yenapin`, and reboots. The new image confirms itself once it is online with yena again; until then the bootloader rolls back to the old one on the next reset.
