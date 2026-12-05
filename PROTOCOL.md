# PIN1: the pin and yena

One WebSocket, `ws://<host>/pin` or `wss://<host>/pin` (the server address the user typed, `http` → `ws`, `https` → `wss`). The pin connects out; nothing listens on the pin. The handshake uses text frames with JSON; after it every frame is binary and sealed. Both sides refuse anything else and close.

Primitives: X25519, HKDF-SHA256, HMAC-SHA256, ChaCha20-Poly1305 (IETF, 12-byte nonce, 16-byte tag). Base64 is the standard alphabet with padding. Firmware: libsodium; yena: `node:crypto` (`modules/pin/src/protocol.ts`).

## Pairing (once per pin)

The pin has no key yet. It makes a code of 12 characters from `0123456789ABCDEFGHJKMNPQRSTVWXYZ` (60 bits, a new one every 9 minutes), shows it, and connects:

1. pin → `{"t":"pair","v":1,"id":"<16 hex, random>","e":"<pin ephemeral X25519>","fw":"x.y.z"}`
2. yena → `{"t":"pair-wait","e":"<yena ephemeral X25519>"}` (at most 4 pins wait at once; a full list answers `error` `busy`)
3. Both: `ss = X25519`, `okm = HKDF(salt = code as ASCII, ikm = ss, info = "yenapin-pair-v1" ‖ e_pin ‖ e_yena, 96)`, `kd = okm[0..32]`, `ky = okm[32..64]`, `dk = okm[64..96]`.
4. pin → `{"t":"pair-proof","m":"<HMAC(kd, \"device\")>"}`
5. The user types `pin pair <code> [name]` in yena (user-only). yena finds the waiting pin whose proof matches the code, gives it an id (`p` + 12 hex), stores `dk` in the account store (kind `pin`, account `pin-<name>`), and sends
   `{"t":"paired","dev":"<id>","m":"<HMAC(ky, \"yena:\" + id)>"}`
6. The pin checks `m`, stores `dev` and `dk` in NVS and goes on with the hello on the same connection.

A wait ends after 10 minutes (`error` `expired`); the pin then shows a new code. A passive listener learns nothing (the key needs the X25519 secret); an active one gets one guess at the code per pairing. Someone who poses as the server to the pin learns the pin's proof and could try the 2^60 codes offline: use `wss://` so the certificate rules that out.

## Session

1. pin → `{"t":"hello","v":1,"dev":"<id>","e":"<ephemeral>","n":"<16 random bytes>"}`
2. yena → `{"t":"hello","e":"<ephemeral>","n":"<16 random bytes>"}`, or `{"t":"error","code":"unknown-device"}` when it does not know the id (the pin erases its key and pairs again)
3. Both: `okm = HKDF(salt = dk, ikm = X25519, info = "yenapin-session-v1" ‖ len(dev) as one byte ‖ dev ‖ e_pin ‖ e_yena ‖ n_pin ‖ n_yena, 64)`; the pin sends with `okm[0..32]`, yena with `okm[32..64]`.
4. Every later frame is binary: `ChaCha20-Poly1305(key, nonce = 4 zero bytes ‖ counter as 8 bytes little endian, no associated data)` over UTF-8 JSON; each direction counts from 0. A frame that does not open ends the connection.
5. The pin's first frame is `{"t":"auth","fw":"x.y.z"}`; yena answers `{"t":"ready","name":"<pin name>"}`.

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

## Firmware updates

yena hands out one image, a GitHub release of this repository (`pin firmware fetch`). The download is a plain GET of `url` on the server address; the token in it is valid 10 minutes. The pin checks the size and the SHA-256 it got over the sealed channel, writes the other OTA slot, checks that the image is `yenapin`, and reboots. The new image confirms itself once it is online with yena again; until then the bootloader rolls back to the old one on the next reset.
