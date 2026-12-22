# Voice Stick Protocol

This document describes the protocol implemented by the current firmware and macOS desktop app. It also documents, in a dedicated section, the desktop-side protocol profile of the Xiaomi Bluetooth Remote 2 Pro — a second input device whose ATVV stack lives entirely in the desktop app and is not implemented by the firmware.

## Goals

- Low-latency push-to-talk audio from StickS3 to macOS.
- Opus over BLE to keep wireless bandwidth low.
- Ogg Opus forwarding from macOS to either Volcengine ASR or the VoiceStick Cloud relay.
- Final ASR text insertion into the focused macOS input field after release and confirmation.

## BLE GATT

Device name: `VS-XXXX`, where `XXXX` is derived from the last two bytes of the device eFuse MAC.

Service UUID:

```text
8f2f0b84-6e6f-4b23-88f7-3a3ceafc5100
```

Characteristics:

| Name | UUID | Direction | Properties |
| --- | --- | --- | --- |
| `audio_tx` | `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5101` | StickS3 -> Mac | notify |
| `state_tx` | `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5102` | StickS3 -> Mac | notify |
| `control_rx` | `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5103` | Mac -> StickS3 | write without response |
| `ota_rx` | `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5104` | Mac -> StickS3 | write, write without response |
| `ota_tx` | `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5105` | StickS3 -> Mac | notify |

The desktop app scans for this service and only connects to devices whose `VS-XXXX` ID is present in the local paired-device list. Multiple paired devices may be connected at the same time; audio, state, control, and OTA handling are scoped by CoreBluetooth peripheral identity.

## Audio Frame

All multibyte fields are little-endian.

```text
struct AudioBleFrame {
  uint8_t  version;       // 1
  uint8_t  type;          // 0x01 audio
  uint16_t header_len;    // 16
  uint32_t session_id;
  uint32_t seq;
  uint8_t  flags;         // bit0=start, bit1=end
  uint8_t  reserved;      // currently 0
  uint16_t payload_len;
  uint8_t  payload[payload_len];
}
```

The payload contains one raw Opus packet when `payload_len > 0`. The firmware currently encodes 40 ms of 16 kHz mono audio per packet. When recording stops, the firmware also sends an end frame with `flags & 0x02` and an empty payload.

The macOS app wraps incoming Opus packets into an Ogg Opus stream before sending them to ASR. It does not decode Opus to PCM.

## State Event

All multibyte fields are little-endian.

```text
struct StateBleFrame {
  uint8_t  version;       // 1 = protocol version (see "Protocol version & negotiation")
  uint8_t  type;          // 0x10 state
  uint16_t payload_len;
  uint8_t  json[payload_len];
}
```

State events report device facts from the firmware to the app. They do not carry
business actions such as "cancel" or "confirm"; the app owns that interpretation.

Frame size budget: a state notification must fit the negotiated ATT MTU —
`4 (header) + payload_len ≤ att_mtu − 3`. On Windows links the MTU is typically
247, so the JSON budget is 240 bytes. Oversized frames get truncated on the air
and the peer drops them on the `payload_len` check (`device_info` once exceeded
this and was slimmed; new capabilities should use separate small frames such as
`encoder_status`). The firmware logs a warning when a state frame exceeds the
budget.

**Initial state burst timing (2026-09-20):** the burst sent on state
subscription (`device_info` + `encoder_status` + `gateway_status`) is deferred
until the ATT MTU exchange completes, because that exchange is still in flight
when the SUBSCRIBE event arrives and the default MTU (23) leaves only a 16-byte
JSON budget — every frame in the burst would be truncated, and peers that treat
"subscribed but no parsable frame" as a dead subscription would reconnect
(a real-device gateway switch took the peer 14–26s to recover this way; now
~2.5s). The firmware logs `state burst deferred until MTU exchange completes`
followed by `state burst flushed after MTU exchange (att_mtu=…)` (typically
30–50 ms later); a 1.2s fallback timer flushes the burst anyway if the peer
never completes the exchange. Counters: any `state_tx` frame must fit the
**MTU 23 budget (16 bytes of JSON)** or be deferred, so compute the smallest
budget when adding fields.

Currently emitted state events:

```json
{"event":"device_info","hardware":"stick_s3","firmware_version":"0.2.2","buttons":["primary","secondary"],"interaction_modes":["hold_to_talk","click_to_talk"],"ui_states":["ready","recording","thinking","pending_confirmation","error","air_mouse"]}
{"event":"encoder_status","present":true}
{"event":"proto_info","proto":1,"min_proto":1}
{"event":"battery_status","level":87,"charging":false,"usb_powered":true}
{"event":"button_down","button":"primary","session_id":1234}
{"event":"button_up","button":"primary","duration_ms":620,"session_id":1234}
{"event":"button_down","button":"secondary"}
{"event":"button_up","button":"secondary","duration_ms":90}
{"event":"button_double_click","button":"primary"}
{"event":"button_click","button":"primary","duration_ms":131,"source":"encoder"}
{"event":"tap","button":"double"}
{"event":"encoder_rotate","direction":"cw","steps":2}
{"event":"gateway_key","key":"back","pressed":true}
{"event":"gateway_keymap","routes":[{"key":"back","route":"software"}]}
{"event":"gateway_status","mode":"gateway"}
{"event":"home_icon_status","result":"ok"}
{"event":"wifi_status","state":"connected","ssid":"MyHomeWiFi","ip":"192.168.1.42","rssi":-54,"last_error":"","radio_on":true,"pending":false}
{"event":"wifi_ota_status","ota_state":"downloading","pct":42,"version":"2.6.0","error":""}
```

`encoder_status` (added after v2.2.0) reports whether the firmware detected
the MiniEncoderC rotary encoder (I2C @0x42) at boot. It is a separate small
frame sent right after `device_info` on state subscription — `device_info`
itself is already near the BLE notification MTU limit and must not grow. The
firmware also pushes `encoder_status` when the encoder later degrades offline
(consecutive I2C failures); if the link is down at that moment the flag is
cached and the next connection reports the current state. Older firmware
never sends this event — desktops must treat its absence as "present" so the
encoder settings stay visible for old firmware. Both desktops use it to gate
the per-device "Encoder settings…" tray menu entry (unknown/absent defaults to
shown; the Xiaomi remote, which has no encoder hardware, never shows it).

`battery_status` reports the battery percentage (`level`, 0–100), `charging`,
and `usb_powered`. The firmware sends it once after each BLE connection, on
charger/USB power transitions, and in reply to a `battery_status_request`
control event. Both desktops surface it in the tray device submenu title
(`VS-XXXX (87%)`, with a charging/plugged-in suffix). Windows additionally
uses `battery_status_request` as a periodic link heartbeat (every 30s; the
firmware's reply is the reverse liveness proof). **macOS sends it too since the
D3b link-liveness monitor**: a 30s probe per connected StickS3, and if no
state/audio inbound has been seen for >90s the device is flagged, and if the
next tick is still silent the connection is cancelled so the normal
disconnect → rescan → resubscribe path recovers it (never unpair). This makes
"CCCD still on but silently dead" links observable and recoverable on macOS;
CoreBluetooth disconnect callbacks remain the coarse fallback.

`gateway_status` reports the firmware's gateway/normal mode (`mode`:
  `"gateway"` | `"normal"`). Like `encoder_status` it is a separate small
  frame — `device_info` is already near the MTU limit and must not grow. The
  firmware sends it right after `device_info`/ `encoder_status` on state
  subscription, and again whenever the mode changes while connected. Desktops
  use it to suppress **direct ATVV connections to a Xiaomi remote**: in gateway
  mode the remote's bond lives on the StickS3, so a desktop-side direct
  connection can only fail (`atvv control subscribe timeout`). Firmware older
  than this event never sends it — desktops must treat the absence as "unknown"
  and keep the previous behaviour (no suppression). See
  `Doc/Plan/xiaomi-gateway-direct-atvv-suppression.md`.

  Since the always-gateway firmware change (2026-09-27), the StickS3 firmware
  boots in gateway mode unconditionally, overwrites the persisted NVS mode to
  `"gateway"` on every boot, and the "hold primary button during cold boot to
  toggle" entry point is removed. Devices on that firmware always report
  `"mode":"gateway"`; `"normal"` can only come from older firmware. The wire
  format and both values stay valid so old/new firmware/desktop combinations
  keep working.

`home_icon_status` is the firmware's reply to the `home_icon_*` control events
(runtime home-icon replacement, Windows-only): `result` is a short code —
`ok` (icon applied / reset done), `crc` (CRC32 mismatch), `size` (bad size),
`io` (SPIFFS write failed), `timeout` (transfer stalled), `busy` (OTA active
or another transfer in progress). Sent only in reply to a transfer or reset —
no periodic pushes. macOS never sends `home_icon_*` and may ignore this event.

`wifi_status` is the StickS3 Wi-Fi STA snapshot (protocol section "Wi-Fi
Provisioning & COS OTA"). `state` is one of `disabled` (no stored credentials),
`configured` (credentials stored, radio off), `connecting`, `connected`,
`disconnected` (link lost after being connected) or `error`; `ssid` and `ip`
are JSON-escaped strings (the password is never emitted), `rssi` is present only
while associated, `last_error` is a short protocol code (empty = none),
`radio_on` tells whether the STA radio is currently up, and `pending` mirrors
the running partition's rollback `PENDING_VERIFY` state. The frame is kept
inside the 240-byte MTU 247 budget by omitting the partition label. It is
pushed on every state change, after state subscription, on
`wifi_status_request`, and at every 5% OTA progress step.

`wifi_ota_status` is a separate small frame carrying the Wi-Fi OTA state
(`ota_state`: `idle` | `manifest` | `downloading` | `verifying` | `success` |
`failed`), integer `pct`, the manifest target `version` and an `error` code
(empty = none). Field names are intentionally distinct from `wifi_status` so a
generic state-event decoder can store both without ambiguity.

Buttons are named by role instead of physical placement. On StickS3, the front
button maps to `primary` and the side button maps to `secondary`. `session_id` is
included when a `primary` press starts or stops a local audio recording.

In `click_to_talk` mode both recording start and stop are reported as
`button_click` with a `session_id`; they are disambiguated by `duration_ms`:
the start click carries `duration_ms: 0`, the stop click carries the elapsed
session duration (`> 0`). Desktops should use `duration_ms` (together with
`session_id`) rather than their local session state alone to tell the two
apart, so a stop click that arrives after state desync (e.g. a start click
ignored while the desktop was finalizing) is not mistaken for a new start.

The button events (`button_down` / `button_up` / `button_click` /
`button_double_click`) carry an optional `source` field identifying the input
origin. Events from the MiniEncoderC encoder button (on the top Hat header)
include `"source":"encoder"`; physical-button and remote (hotkey) events omit
the field. In gateway mode the Xiaomi remote voice button surfaces as primary
presses with `"source":"xiaomi"` — the firmware drives them from the ATVV
control frames (MIC_OPEN/STREAM_START/STOP), so the desktop coordinator treats
them exactly like physical-button presses. Older desktops ignore the unknown
field, so no migration is needed.

`gateway_key` (gateway mode, P1 tunnel fusion — see
`Doc/Plan/xiaomi-remote-stick-gateway.md` §5.3) reports a Xiaomi remote key that
was routed to software via the `gateway_keymap_set` control command. `key` is
the protocol key name (`ok`/`right`/`left`/`down`/`up`/`menu`/`home`/`back`/
`volume_up`/`volume_down`/`volume_mute`/`power`/`tv`), `pressed` is the edge
(pressed/released arrive in pairs; the firmware synthesizes a release edge if
the remote link drops mid-press). The Windows desktop consumes these through the
same keymap used for direct-connection mode and injects the configured mapping.
`gateway_keymap` is the routing-table report sent in reply to
`gateway_keymap_set`/`gateway_keymap_get`. It is **chunked** (`seq`/`more`)
whenever the full table does not fit one `state_tx` frame — see the event
table below for the accumulation rules.

`button_double_click` is emitted when the firmware detects two consecutive short
presses of the primary button within 500 ms (each press < 300 ms). The desktop
responds by injecting an Enter key event. See `Doc/Plan/primary-button-double-click.md`.

The firmware also emits `button_double_click` with `button:"secondary"` when it
detects two consecutive short presses of the side button within 500 ms. To
distinguish single from double clicks, a single side press is deferred: the
`button_click` with `button:"secondary"` is sent only after the 500 ms
double-click window expires. The desktop maps a secondary single-click to
entering/leaving air-mouse mode and a secondary double-click to restoring the
last input confirmation. See `Doc/Plan/imu-air-mouse.md`.

`tap` is emitted when the firmware detects a double-tap on the device casing
(via the BMI270 accelerometer + gyroscope software state machine). The `button`
field carries the tap kind (`"double"`). The desktop responds by injecting a Down
arrow key event when `tap_to_arrow` is enabled. See `Doc/Plan/imu-tap-detection.md`.

`encoder_rotate` is emitted when the firmware's MiniEncoderC rotary encoder
(I2C @0x42, on the top Hat header, SDA=G8 / SCL=G0) accumulates rotation within one 10 ms poll window.
`direction` carries the raw physical direction (`"cw"` | `"ccw"`) and `steps`
the accumulated detents in that direction (>= 1). The firmware performs no
semantic mapping; the desktop maps rotation to arrow keys (default cw → Down,
ccw → Up, one key press per step, flippable via `encoder_rotation_invert`) and
only injects when idle — gated off while recording, recognizing, or in
air-mouse mode, mirroring the `tap_to_arrow` gating. The master switch is
`encoder_to_arrow`. The desktop additionally clamps `steps` to 64 per frame
as a defensive bound against malformed frames. Since `steps` is counted by
the firmware against its fixed 10 ms poll window, the desktop derives a
per-window detent speed (`steps * 100` detents/s, immune to BLE jitter) and
feeds it into an EWMA speed estimator (`EncoderRotateSpeedEstimator`,
alpha = 0.5 per event, cold-started from zero on each new gesture after a
>250 ms silence; see `desktop/windows/src/encoder_speed.h` and
`desktop/macos/Sources/VoiceStickApp/EncoderRotateSpeedEstimator.swift`). The smoothing
is required because a single 10 ms window quantizes speed to multiples of
100 detents/s — with a raw per-window compare, every threshold between
100 and 200 behaves identically and an occasional 2-step window during
normal rotation falsely triggers the fast tier. The desktop switches to
fast-tier keys (`encoder_rotate_cw_fast_key` /
`encoder_rotate_ccw_fast_key`, default PageDown/PageUp) when the smoothed
speed reaches `encoder_rotate_fast_threshold` (default 200 detents/s, slider
range 100–300 in the settings dialog). A fast
flick is treated as a single gesture: it injects the fast key once and
enters a spin-down lockout that suppresses all rotation output (including
deceleration-phase slow events and direction changes) until the encoder
comes to a stop — detected as a >250 ms silence with no rotation events —
after which slow/fast recognition resumes. To avoid mis-injecting the
acceleration phase of a fast flick as slow rotation, slow events are
deferred by a short decision window (`encoder_rotate_decide_window_ms`,
default 80 ms, 0 disables): pending slow steps are discarded if a fast
event arrives within the window, otherwise flushed (batched) on expiry.

### Motion Frame

Air-mouse motion is a high-rate stream (~50 Hz), so it uses a compact binary frame
on the same `state_tx` characteristic instead of JSON. Consumers dispatch on the
second byte (`type`): `0x10` is the JSON state event above, `0x11` is a motion frame.

All multibyte fields are little-endian.

```text
struct MotionBleFrame {
  uint8_t  version;   // 1
  uint8_t  type;      // 0x11 motion
  int16_t  dx;        // horizontal angular-rate, right positive (scaled dps)
  int16_t  dy;        // vertical angular-rate, down positive (scaled dps)
}
```

`dx`/`dy` are gyro-bias-corrected, dead-zoned angular-rate samples (dps) scaled by
`AIR_MOUSE_REPORT_GAIN` (=4.0, so 1 dps → 4 units, 0.25 dps resolution per integer
step) and clamped to ±`AIR_MOUSE_MAX_DELTA` (=8000, i.e. up to ~2000 dps before
saturation). They are **scaled angular rates, NOT cursor deltas**: the desktop owns
the gain/acceleration curve and integrates them into cursor motion. The int16 range
(±32767) is intentionally under-used to leave headroom for fast flicks.
Motion frames are emitted only while air-mouse mode is enabled
(see `air_mouse_enabled` control event). See `Doc/Plan/imu-air-mouse.md`.

`proto_info` (D9) carries the firmware's protocol version: `proto` (identical
  to the frame `version` byte) and `min_proto` (the oldest desktop version this
  firmware still understands). It is a separate small frame included in the initial
  state burst, and it is also the firmware's reply to every `proto_negotiate` —
  so both directions of the version handshake are visible in logs instead of a
  future upgrade failing silently. Semantics and evolution rules: see
  "Protocol version & negotiation" below.

Deprecated firmware-to-app events:

| Event | Replacement | Reason |
| --- | --- | --- |
| `press_start` | `button_down` with `button:"primary"` | The old name assumed the front button and implied recording semantics. |
| `press_end` | `button_up` with `button:"primary"` | The old name implied recording semantics and did not include a button role. |
| `cancel` | `button_down` / `button_up` with `button:"secondary"` | The old event encoded app meaning; the same button can cancel, restore, or be ignored depending on app state. |

## Protocol Version & Negotiation

Two coupled numbers, kept equal by contract:

- **Frame byte 0** (`version` in every `state`/`audio`/`ota` frame): the wire
  frame layout generation. Hardcoded `1` on all three ends today
  (firmware `VOICE_BLE_PROTO_VERSION`, Windows `BleProtocol`, macOS
  `BleProtocol`).
- **`proto` in JSON events**: the semantic version carried by `proto_info`
  (device → desktop) and `proto_negotiate` (desktop → device).

Negotiation flow, on every connection:

1. After state subscription (post deferred-MTU burst) the firmware includes
   `{"event":"proto_info","proto":1,"min_proto":1}`.
2. The desktop announces its own version with
   `{"event":"proto_negotiate","proto":1}` on `control_rx`.
3. The firmware always answers with `proto_info`, warning when the desktop's
   value is outside `[min_proto, proto]`; desktops warn on receipt when the
   device's value is outside their own supported range.

Evolution rules:

- **Backward-compatible additions** (new optional JSON fields/events): change no
  version — parsers must ignore unknown fields and events (all three ends do).
- **Breaking changes** (field removed/renamed/meaning changes or frame byte
  change): bump the shared constants on firmware + both desktops **in one
  change** (red line: protocol changes update this file and every
  implementation), widen `min_proto` only while old counterparts can still be
  served, and keep the out-of-range warnings **loud** — this chapter exists so
  that a future upgrade can never be quietly incompatible.

## Control Event

The desktop app writes compact JSON to `control_rx`. Control events are authoritative UI
state from the app to the firmware display.

Current desktop events:

```json
{"event":"ui_state","state":"ready","text":""}
{"event":"ui_state","state":"recording","text":""}
{"event":"ui_state","state":"thinking","text":"partial text"}
{"event":"ui_state","state":"pending_confirmation","text":"final text"}
{"event":"ui_state","state":"error","text":"ASR timeout"}
{"event":"ui_state","state":"air_mouse","text":""}
{"event":"interaction_mode","mode":"hold_to_talk"}
{"event":"interaction_mode","mode":"hold_to_talk_instant"}
{"event":"interaction_mode","mode":"click_to_talk"}
{"event":"show_imu_debug","enabled":true}
{"event":"imu_wake_sensitivity","threshold":500}
{"event":"tap_enabled","enabled":true}
{"event":"tap_sensitivity","level":5}
{"event":"air_mouse_enabled","enabled":true}
{"event":"encoder_led_color","color":"red"}
{"event":"encoder_recording_gate","enabled":true}
{"event":"gateway_keymap_set","key":"back","route":"software"}
{"event":"gateway_keymap_get"}
{"event":"usb_auto_off","enabled":true}
{"event":"usb_auto_off_get"}
{"event":"battery_status_request"}
{"event":"remote_button_down","button":"primary","source":"global_hotkey","request_id":7}
{"event":"test_playback","file":"lab_sample.pcm"}
{"event":"proto_negotiate","proto":1}
{"event":"remote_button_up","button":"primary","source":"global_hotkey","request_id":7}
{"event":"home_icon_begin","size":50192}
{"event":"home_icon_end","crc32":3048217063}
{"event":"home_icon_reset"}
{"event":"wifi_provision","ssid":"MyHomeWiFi","password":"p@ssw0rd"}
{"event":"wifi_clear"}
{"event":"wifi_status_request"}
{"event":"wifi_ota","manifest_url":"https://dl.davenger.cloud/firmware/latest/manifest.json"}
```

| Event | Field | Direction | Meaning |
| --- | --- | --- | --- |
| `ui_state` | `state`: string, `text`: string | Desktop -> StickS3 | Authoritative display state from the app to the firmware display. **Frame budget: 244 bytes (ATT MTU 247 − 3, the hard cap of a `withoutResponse` write).** Senders must truncate `text` on a character/UTF-8 boundary until the whole JSON fits — an oversize write gets truncated by the firmware's 512B receive buffer mid-JSON, fails to parse, and is dropped **together with `state`** (screen stuck on the previous hint); `text` is additionally capped at 255 bytes on the firmware side (`char text[256]`). The firmware rejects control writes ≥512B with an ATT length error instead of truncating. |
| `interaction_mode` | `mode`: string | Desktop -> StickS3 | Controls the front-button behavior and idle screen hint. |
| `show_imu_debug` | `enabled`: boolean | Desktop -> StickS3 | Toggles the on-screen IMU acceleration debug overlay. Default false. |
| `imu_wake_sensitivity` | `threshold`: integer (LSB) | Desktop -> StickS3 | Sets the pick-up/shake-to-wake sensitivity threshold. Recommended range 50–2000 LSB; lower values are more sensitive. Default 800 LSB. |
| `tap_enabled` | `enabled`: boolean | Desktop -> StickS3 | Enables/disables the double-tap on-device gesture detection. Default false. |
| `tap_sensitivity` | `level`: integer (1..10) | Desktop -> StickS3 | Sets the double-tap detection sensitivity. 1=least sensitive (hardest tap), 10=most sensitive (lightest tap). Default 5. |
| `air_mouse_enabled` | `enabled`: boolean | Windows -> StickS3 | Enables/disables air-mouse mode. When enabled, the firmware calibrates the gyro zero-bias and starts emitting `motion` frames; when disabled, it stops the motion poll. The desktop pairs this with a `ui_state:air_mouse` so the device shows an air-mouse indicator — in this state the primary button acts as the left mouse button, not recording. Default false. (Windows-only: macOS has no air-mouse mode.) |
| `encoder_led_color` | `color`: string | Desktop -> StickS3 | Sets the MiniEncoderC LED color shown while recording. Presets: `red`, `green`, `blue`, `yellow`, `purple`, `cyan`, `white`, `off` (`off` keeps the LED dark even while recording). Unknown color names are ignored. Persisted in firmware NVS. Default `red`. |
| `encoder_recording_gate` | `enabled`: boolean | Desktop -> StickS3 | Gates whether the MiniEncoderC button starts a recording session. When disabled, encoder presses never emit `button_down`/`button_up` and never start audio; they only feed the firmware double-click window, which emits `button_click`/`button_double_click` with `source:"encoder"`. The physical primary button and `remote_button_*` control events are not gated. Persisted in firmware NVS. Default true. |
| `usb_auto_off` | `enabled`: boolean | Desktop -> StickS3 | Enables/disables auto power-off while USB powered. When enabled, the device powers off after 10 idle minutes even on external power (recording/OTA still block it; the BLE-disconnect timer also applies). Persisted in firmware NVS. Default false. |
| `usb_auto_off_get` | — | Windows -> StickS3 | Queries the current `usb_auto_off` state; the firmware replies with a `power_mgmt` state event on `state_tx`. (macOS does not send it — the firmware pushes `power_mgmt` once after each connection, which is sufficient.) |
| `battery_status_request` | — | Desktop -> StickS3 | Asks the firmware to re-send `battery_status`; the firmware always replies, so both desktops use it as a periodic 30s link heartbeat — the reply doubles as the reverse liveness proof (D3b macOS silence monitor keys off it). |
| `remote_button_down` / `remote_button_up` | `button`: `"primary"`, `source`: string, `request_id`: uint32 | Desktop -> StickS3 | Injects a virtual primary-button press/release (`APP_INPUT_SOURCE_REMOTE`), used by the desktop global hotkey and the encoder double-click recording toggle. Not gated by `encoder_recording_gate`. |
| `gateway_keymap_set` | `key`: string, `route`: `"passthrough"` \| `"software"` | Desktop -> StickS3 | Gateway mode (P1 tunnel fusion, `Doc/Plan/xiaomi-remote-stick-gateway.md` §5.3): per-key routing for the Xiaomi remote keys relayed by this StickS3. `software` routes the key over `state_tx` as a `gateway_key` event (desktop keymap consumes it); `passthrough` (default) forwards it as standard HID via the HOGP peripheral to the OS. `key` is one of `ok`/`right`/`left`/`down`/`up`/`menu`/`home`/`back`/`volume_up`/`volume_down`/`volume_mute`/`power`/`tv`. The voice key is not routable (fixed ATVV session semantics); unknown keys are rejected. Persisted in firmware NVS. On success the firmware replies with a `gateway_keymap` report. |
| `gateway_keymap_get` | — | Desktop -> StickS3 | Queries the current routing table; the firmware replies on `state_tx` with one or more **chunked** reports: `{"event":"gateway_keymap","seq":N,"more":bool,"routes":[{"key":"back","route":"software"},...]}`. Chunks arrive in ascending `seq` starting at 0; the table is complete when `more:false` arrives — the desktop accumulates from `seq:0` (a new `seq:0` restarts an incomplete accumulation) and replaces its view only on completion. Chunking is mandatory: the full 13-key table (~470B) exceeds the single-frame budget (ATT MTU 247 → JSON ≤ 240B), and a truncated frame fails JSON parsing on the desktop. |
| `gateway_select_target` | `self`: boolean | `index`: integer | `clear`: boolean | Desktop -> StickS3 | Gateway mode (P1 switcher): chooses which bonded desktop is allowed to hold the peripheral link. `self:true` = "make this PC (the currently connected peer) the target" (the firmware resolves the index itself — the desktop cannot know its own identity address); `index:N` = pick entry N of the on-device target table (automation); `clear:true` = drop the restriction (any bonded PC may connect, the default). A switch disconnects the current target, re-advertises, and accepts only the selected peer; non-selected peers are disconnected on connect. The Xiaomi (central) link is never touched. Persisted? No — the selection is runtime state and resets to "unrestricted" on reboot. |
| `gateway_target_info` | `name`: string (≤23 bytes) | Desktop -> StickS3 | Gateway mode (P1 switcher, `Doc/Plan/xiaomi-gateway-p1-switcher.md`): the desktop reports its own display name (Windows computer name) so the firmware can label this PC in its target table. The firmware binds the name to the **identity address of the currently connected peer** (the desktop cannot know its own identity address) and persists it in NVS. Names longer than 23 bytes are rejected; unknown/absent name is ignored. |
| `test_playback` | `file`: string | Desktop -> StickS3 | **Test/debug control (L3 end-to-end replay), not part of normal user flows.** Points audio capture at a pre-recorded PCM file in the SPIFFS root so the whole pipeline runs without the microphone; `file` empty/absent restores ES8311 capture. The filename must be a bare name — path separators (`/`/\`) and `..` are rejected (a connected peer must not gain an arbitrary-path read primitive). Restricting this control to debug builds is tracked as P0-2. |
| `proto_negotiate` | `proto`: integer | Desktop -> StickS3 | D9: the desktop announces its supported protocol version; the firmware always replies with a `proto_info` state event and logs a warning when the value is outside `[min_proto, proto]`. See "Protocol version & negotiation". |
| `home_icon_begin` | `size`: integer | Windows -> StickS3 | Starts a runtime home-icon transfer: `size` is the exact byte length of the blob that follows (112×112 ARGB8888 + `VSI1` header = 50192 in current clients). The firmware allocates a SPIRAM buffer and routes subsequent raw `ota_rx` writes into it until `home_icon_end`. Rejected with `home_icon_status result:"busy"` while an OTA update or another transfer is active, `result:"size"` for sizes outside `[header+1, 64KB]`. Recording is denied during the transfer. Windows-only (macOS does not implement icon replacement). |
| `home_icon_end` | `crc32`: integer (uint32) | Windows -> StickS3 | Finishes the transfer: the firmware verifies the accumulated CRC32 (poly 0xEDB88320, little-endian value as sent by the desktop), persists the blob to `/spiffs/home_icon.bin` (tmp+rename) and applies it immediately as the home-screen icon and background color. Replies `home_icon_status result:"ok"` or `crc`/`io`. |
| `home_icon_reset` | — | Windows -> StickS3 | Deletes the persisted icon file and restores the build-time default icon and background. Replies `home_icon_status result:"ok"`. |
| `wifi_provision` | `ssid`: string (1..32 bytes), `password`: string (0..63 bytes, may be omitted for an open network) | Desktop -> StickS3 | Validates the credentials, persists them in the firmware NVS `voicestick` namespace (`sta_ssid` / `sta_pass` / `sta_en`) and starts the Wi-Fi STA radio to connect. The password is never logged or echoed. Replies with `wifi_status` snapshots (`connecting` → `connected` or `error` with `last_error`). Invalid/oversize fields reply `last_error:"payload_too_large"` / `"invalid_ssid"`; a provision command while a Wi-Fi OTA is active is rejected with `"ota_active"` and leaves the credentials untouched. |
| `wifi_clear` | — | Desktop -> StickS3 | Erases the stored Wi-Fi credentials and stops the radio (ignored while an OTA is active). |
| `wifi_status_request` | — | Desktop -> StickS3 | Asks the firmware to push a `wifi_status` snapshot immediately. |
| `wifi_ota` | `manifest_url`: string (HTTPS, ≤256 bytes) | Desktop -> StickS3 | Starts the Wi-Fi OTA flow. The firmware fetches the manifest (normally the COS `.../firmware/latest/manifest.json`), validates it, downloads its `ota_url` over HTTPS, verifies `ota_size` and `ota_sha256`, writes the next OTA slot and reboots. If the device is not connected it first tries to reconnect (up to 30 s). Progress/errors are reported by `wifi_ota_status`. Rejected with `ota_park_required` while recording/BLE OTA/home-icon transfer is active; only one OTA (BLE or Wi-Fi) may run at a time. |

For `ui_state`, the desktop helper always includes a `text` field; older firmware
can ignore it. Firmware may immediately render local physical feedback, such as
showing the recording cat when the primary button starts audio, but the app's
`ui_state` is the authoritative display state. Current StickS3 firmware does not
render recognition text on-device because the LVGL font set does not include
Chinese glyphs; `text` is used only to choose fixed English hints.

`interaction_mode` controls the front-button behavior and idle screen hint.
`hold_to_talk` starts audio on primary down and stops on primary up.
`hold_to_talk_instant` behaves like `hold_to_talk` but skips the 300ms hold
threshold — audio starts immediately on press, minimizing press-to-popup latency
in `wechat_input_method` mode. `click_to_talk` starts audio on the first primary
click and stops on the next primary click. Older firmware ignores unknown mode
values and keeps the previous mode.

`encoder_led_color` and `encoder_recording_gate` configure the MiniEncoderC
rotary encoder. Both are written by the desktop device-level encoder settings
dialogs (Windows and macOS) and persisted
in firmware NVS (`save_encoder_settings_to_nvs`), so they survive reboots.
`encoder_led_color` accepts the presets `red`, `green`, `blue`, `yellow`,
`purple`, `cyan`, `white` and `off` — `off` means the encoder LED stays dark
even while recording. `encoder_recording_gate` derives from the desktop's
`encoder_press_action`: when the action is `key`, the desktop sends
`enabled:false` and the firmware treats an encoder press purely as a button
event source — it never emits `button_down`/`button_up` and never starts an
audio session; presses only feed the firmware double-click window, which
emits `button_click` on window expiry or `button_double_click` on a second
press within the window, both with `source:"encoder"` (a long knob hold
therefore produces no events until release). The gate
applies only to `APP_INPUT_SOURCE_ENCODER`: the physical primary button and
`remote_button_*` control events keep their recording semantics regardless,
which is how the desktop's double-click-recording toggle (sent as
`remote_button_down`/`remote_button_up`) still works when the gate is closed.
If the gate is flipped from on to off while an encoder-started recording is
already in progress, the release path is still allowed to stop it normally.

`usb_auto_off` and `usb_auto_off_get` back the USB-powered auto power-off
toggle in the desktop battery-monitor windows (Windows and macOS). The
firmware acknowledges a set
(and answers a get) with a `power_mgmt` state event on `state_tx`:

```json
{"event":"power_mgmt","usb_auto_off":true}
```

It also pushes `power_mgmt` once after each BLE connection so the desktop can
initialize the checkbox. When the switch is enabled, the connected-idle power
off timer runs with a 10-minute timeout on external power (5 minutes on
battery, unchanged), and the BLE-disconnect timer also runs while USB powered.
`ParseStateEvent` on both desktops skips `power_mgmt` frames so a dedicated
parser can route them to the battery-monitor window.

Deprecated app-to-firmware events:

| Event | Replacement | Reason |
| --- | --- | --- |
| `connected` | `ui_state:ready` | Connection is not a display state after pairing. |
| `partial` | `ui_state:thinking` with `text` | Partial text is display content for the thinking state. |
| `final` | `ui_state:pending_confirmation` with `text` | Final text is still cancellable until pasted. |
| `paste_done` | `ui_state:ready` | Once pasted, the device returns to ready. |
| `paste_cancelled` | `ui_state:ready` | Once cancelled, the device returns to ready. |
| `error` | `ui_state:error` with `text` | Errors are another UI state. |

## Power Log Export

The firmware's `power_log` component records power-mode residency and battery
voltage on-device (mode-switch events plus a 60 s periodic VBAT sample). The
log is exported over the existing `control_rx` / `state_tx` JSON channel; no
new GATT characteristic is added. The component is a pure observer: it never
changes power state-machine behavior. See `Doc/Plan/power-mode-energy-profiling.md`
for the design.

Requests (host -> StickS3, `control_rx`):

```json
{"power_log":{"cmd":"dump","offset":0,"max":160}}
{"power_log":{"cmd":"clear"}}
{"power_log":{"cmd":"time_anchor","epoch":1754042700}}
```

| Command | Fields | Meaning |
| --- | --- | --- |
| `dump` | `offset`: byte offset into the logical log stream to start from; `max`: per-fragment raw byte cap (clamped by the ATT MTU, ≤160) | Starts a one-shot streaming session: the device automatically sends `state_tx` fragments at a fixed interval from `offset` until EOF. A new `dump`, `clear`, or disconnect aborts the current session. |
| `clear` | — | Clears the log and bumps the header wrap counter. |
| `time_anchor` | `epoch`: uint32 epoch seconds | Records a time-anchor entry so analysis tooling can map relative uptime to wall clock. |

Responses (StickS3 -> host, `state_tx` JSON state frames, fragmented):

```json
{"power_log":{"seq":0,"offset":0,"total":1234,"eof":0,"data":"<base64>"}}
```

`data` is the base64 encoding of at most 160 raw bytes of the logical stream
(kept small to control BLE MTU pressure). `offset` is the stream position of
this fragment, `total` is the current total log size in bytes, `seq` increments
per fragment within one dump, and `eof:1` marks the final fragment.

The concatenated `data` payloads form the logical log stream, in chronological
order. All multibyte fields are little-endian.

```text
Header (16 bytes):
  uint8_t  magic[4];      // 'P','W','R','L'
  uint8_t  version;       // 1
  uint8_t  entry_size;    // 12
  uint8_t  reserved[2];   // 0
  uint32_t entry_count;   // valid entries following the header
  uint32_t wrap_count;    // incremented on clear and on ring wrap

Entry (12 bytes, packed; entry_count of them):
  uint32_t uptime_s;      // esp_timer uptime in seconds (relative time)
  uint16_t vbat_mv;       // battery voltage at record time
  uint8_t  mode;          // power_mode_t; 0xFF for time-anchor entries
  uint8_t  flags;         // see below
  uint8_t  reserved[4];   // time-anchor entries store uint32 epoch seconds here
```

`mode` values: `0` = S0 active (bright screen), `1` = S1 resting (dimmed),
`2` = S2 screen off, `3` = S3 power off, `4` = recording, `5` = advertising,
`6` = OTA, `0xFF` = time anchor.

`flags` bits: bit0 = charging, bit1 = USB powered, bit2 = periodic sample (not
a mode-switch event), bit3 = power-off segment recovery record, bit4 = time
anchor (with `mode` = `0xFF` and the epoch seconds in `reserved[0..3]`).

## BLE OTA

The firmware uses a custom OTA channel over the same Voice Stick service. The macOS app writes OTA `begin` and `end` frames with BLE write-with-response, and streams OTA `data` frames with write-without-response using CoreBluetooth flow control.
The device sends progress notifications roughly every 32 KB of accepted firmware data.

The macOS app starts OTA for one connected device at a time. It discovers updates from the latest firmware manifest, downloads the manifest `ota_url`, verifies byte size and SHA-256, then sends the verified app-slot image over BLE. The browser flasher uses the manifest `merged_url` instead because USB flashing writes a merged image at offset `0x0`.

The manifest is generated by the release workflow. Desktop clients fetch the COS primary source `https://dl.davenger.cloud/firmware/latest/manifest.json` (falling back to `releases/latest/download/manifest.json` on GitHub), and the browser flasher uses the same-origin copy under `/firmware/latest/` (the Pages copy rewrites `merged_url` to its same-origin address). Fields:

| Field | Meaning |
| --- | --- |
| `hardware` | Target hardware, currently `stick_s3`. |
| `version` | Firmware version of this release. |
| `min_version` | Minimum compatible firmware version (v2.3.9+). Devices below it get a mandatory upgrade prompt; at-or-above but below `version` is optional. Source: repo-root `FIRMWARE_MIN_VERSION`. Clients fall back to their local config when absent (older releases). |
| `ota_url` / `ota_sha256` / `ota_size` | App-slot image for BLE OTA, with SHA-256 and byte size for verification. `ota_url` points to the COS domestic mirror. |
| `ota_url_fallback` / `merged_url_fallback` | Optional (v2.3.10+) GitHub Release fallback URLs; clients retry these when the primary source fails. Older manifests omit them. |
| `merged_url` / `merged_sha256` / `merged_size` | Merged 0x0 image for USB flashing, with checksums. `merged_url` points to the COS domestic mirror. |

The 8 MB flash layout uses two 3 MB OTA app slots and keeps the remaining flash as a reserved SPIFFS data partition:

| Name | Offset | Size |
| --- | ---: | ---: |
| `ota_0` | `0x10000` | 3 MB |
| `ota_1` | `0x310000` | 3 MB |
| `storage` | `0x610000` | 1984 KB |

All multibyte fields are little-endian.

```text
struct OtaBeginFrame {
  uint8_t  version;       // 1
  uint8_t  type;          // 0x20 begin
  uint16_t header_len;    // 12
  uint32_t image_size;
  uint32_t transfer_id;
}

struct OtaDataFrame {
  uint8_t  version;       // 1
  uint8_t  type;          // 0x21 data
  uint16_t header_len;    // 12
  uint32_t transfer_id;
  uint32_t offset;
  uint8_t  payload[];
}

struct OtaEndFrame {
  uint8_t  version;       // 1
  uint8_t  type;          // 0x22 end
  uint16_t header_len;    // 12
  uint32_t transfer_id;
  uint32_t image_size;
}

struct OtaAbortFrame {
  uint8_t  version;       // 1
  uint8_t  type;          // 0x23 abort
  uint16_t header_len;    // 8
  uint32_t transfer_id;
}
```

`ota_tx` sends a state frame:

```text
struct OtaStateFrame {
  uint8_t  version;       // 1
  uint8_t  type;          // 0x30 OTA state
  uint16_t payload_len;
  uint8_t  json[payload_len];
}
```

OTA state events include:

```json
{"event":"ready","transfer_id":1,"size":1385760,"partition":"ota_1"}
{"event":"progress","transfer_id":1,"written":32768,"size":1385760}
{"event":"done","transfer_id":1,"reboot_ms":500}
{"event":"error","code":"bad_offset","esp_err":258}
{"event":"aborted"}
```

On the device display, OTA switches the normal idle/recording UI into an update state:

- `Updating` with percentage while the image is being written.
- `Rebooting` after the new boot partition is selected.

While OTA is active, the device ignores push-to-talk input and pauses display dimming/deep sleep timers. After a successful transfer, the firmware waits about 500 ms after sending the `done` event and then calls `esp_restart()`.
The desktop updater can cancel an in-progress transfer by sending `OtaAbortFrame`; the device aborts the OTA handle and keeps booting the current firmware.

## Wi-Fi Provisioning & COS OTA

Additive side path (2026-12-22; design record `Doc/Plan/wifi-provisioning-cos-ota.md`).
BLE stays the control/audio channel. The desktop sends Wi-Fi credentials over
`control_rx`; the StickS3 joins the AP and can then download a firmware image
from the COS distribution path via HTTPS, verify it, and reboot into the new
slot. The legacy BLE OTA path is unchanged; the two OTA paths share the same two
3 MB OTA slots and are mutually exclusive.

### Flow

1. Desktop sends `wifi_provision` (`ssid` + `password`) on `control_rx`.
   The firmware validates lengths (SSID 1..32, password 0..63 bytes), saves the
   credentials to the NVS namespace `voicestick` (`sta_ssid`, `sta_pass`,
   `sta_en`), starts the Wi-Fi STA radio on demand and connects. Snapshots are
   reported with the `wifi_status` state event.
2. When connected (or after a reconnect of up to 30 s) the desktop sends
   `wifi_ota` with `manifest_url`. The default COS manifest is
   `https://dl.davenger.cloud/firmware/latest/manifest.json`; the manifest is
   the same file desktop clients and the browser flasher already consume
   (`hardware` / `version` / `ota_url` / `ota_sha256` / `ota_size`, optional
   `ota_url_fallback`). The firmware validates `hardware == "stick_s3"`, an
   HTTPS `ota_url`, a 64-hex SHA-256 and a non-zero `ota_size` that fits the
   target slot.
3. The firmware fetches time with SNTP (`ntp.aliyun.com`) and then downloads
   `ota_url` with `esp_http_client` using the IDF certificate bundle (TLS
   verification is on; HTTP is not accepted). The image is streamed into
   `esp_ota_get_next_update_partition()` while SHA-256 is accumulated.
   Byte count must equal `ota_size` and the digest must equal `ota_sha256`.
4. After `esp_ota_end()` and a successful `esp_ota_set_boot_partition()` the
   firmware emits `wifi_ota_status` `ota_state:"success"`, waits ~2 s so the
   state frame can leave the radio, then calls `esp_restart()`. The bootloader
   boot the new slot as `PENDING_VERIFY`; the existing 15 s health sign-off in
   `main.c` confirms it (or the user can send `ota_commit`).
5. If the primary `ota_url` fails, the optional `ota_url_fallback` is tried
   before giving up. Failures never clear the Wi-Fi credentials and never
   switch the boot partition; the next `wifi_ota` retries from the manifest.

### Wi-Fi states and power behaviour

`wifi_status.state` values:

| State | Meaning |
| --- | --- |
| `disabled` | No stored credentials (radio off). |
| `configured` | Credentials stored, radio off. |
| `connecting` | An association/DHCP attempt is in progress. |
| `connected` | Got an IPv4 lease; `ip` and (when available) `rssi` are set. |
| `disconnected` | The link was lost after being connected; credentials are kept. |
| `error` | Last attempt failed; see `last_error`. Credentials are kept. |

The radio is on demand: boot does not start Wi-Fi. It starts on
`wifi_provision`, `wifi_ota`, or BLE connection when credentials exist. After a
successful connection it is left up for 60 s for verification; with no further
command the idle timer stops the radio and returns to `configured`. A failed
attempt stops after a 15 s idle window; after an OTA failure the window is
30 s. Starting a recording immediately stops the radio unless a Wi-Fi OTA is in
progress (range and record paths exclude each other). A new `wifi_ota` (or
`wifi_provision`) re-enables the radio and reconnects. Three association
attempts are made per connect request (1 s apart); `auth_failed` is terminal and
fails immediately, while `no_ssid` and other transient disconnect reasons are
retried before reporting `no_ssid`/`timeout` (a reconnect right after
`wifi_provision` can briefly report `no_ssid` once). The whole attempt is bounded
by the 30 s connect timeout.

`wifi_status` error codes: `payload_too_large`, `invalid_ssid`, `ota_active`,
`nvs_failed`, `wifi_start_failed`, `wifi_config_failed`,
`wifi_connect_failed`, `no_ssid`, `auth_failed`, `timeout`, `link_lost`.

The firmware emits `wifi_status` on state changes, right after the BLE
`state_tx` subscription burst, in reply to `wifi_status_request`, and on OTA
progress steps. Bad frames are never silently oversized: the builder keeps the
JSON ≤240 bytes (ATT MTU 247 − 4 B frame header − 3 B ATT header).

### `wifi_ota_status`

```json
{"event":"wifi_ota_status","ota_state":"manifest","pct":0,"version":"","error":""}
{"event":"wifi_ota_status","ota_state":"downloading","pct":42,"version":"2.6.0","error":""}
{"event":"wifi_ota_status","ota_state":"failed","pct":37,"version":"2.6.0","error":"ota_sha256_mismatch"}
```

| `ota_state` | Meaning |
| --- | --- |
| `idle` | No OTA attempted yet in this boot. |
| `manifest` | `wifi_ota` accepted; waiting for connection / fetching and parsing the manifest. |
| `downloading` | Image transfer in progress (`pct` 0..100). |
| `verifying` | Transfer complete; checking size/SHA-256/image. |
| `success` | Boot partition switched; reboot follows in ~2 s. |
| `failed` | This attempt failed; the old firmware keeps running. |

`error` is empty on success and non-empty on `failed`. Codes:
`invalid_manifest_url`, `ota_park_required`, `wifi_not_provisioned`,
`wifi_connect_failed`, `wifi_reconfigured`, `time_sync_failed`,
`manifest_http_failed`, `manifest_too_large`, `manifest_invalid`,
`ota_partition_too_small`, `ota_http_failed`, `ota_size_mismatch`,
`ota_sha256_mismatch`, `ota_validate_failed`, `ota_timeout`, `ota_no_mem`,
`queue_full`.

### Failure and recovery behaviour

- **Provisioning failure** (bad credentials / no AP / timeout): the stored
  credentials are not erased; the device reports `wifi_status.state:"error"`
  with `last_error`, then powers the radio down to `configured`. Sending
  `wifi_provision` again (or `wifi_ota` / a BLE reconnect) retries. BLE
  control, BLE OTA and USB flashing stay available because they never depend on
  Wi-Fi.
- **Download failure** (HTTP error, timeout, size mismatch, SHA-256 mismatch,
  image validation failure): the OTA handle is aborted and
  `esp_ota_set_boot_partition` is never called; the currently running slot
  remains the boot slot. The error is reported in `wifi_ota_status.error` and
  a new `wifi_ota` retries the manifest from the start (the optional fallback
  URL is tried within the same attempt).
- A Wi-Fi OTA keeps running if the BLE link drops (it is autonomous over
  Wi-Fi); OTA state/UI and power locks stay active. Recording, deep sleep,
  power-off, BLE OTA begin and home-icon transfers are blocked while it runs.
  In return `wifi_ota` is rejected with `ota_park_required` while recording,
  BLE OTA or a home-icon transfer is active; BLE OTA begin is rejected with
  OTA state error code `busy` while a Wi-Fi OTA is live.
- Rollback: the bootloader's `PENDING_VERIFY`/rollback behaviour is unchanged
  and exposed in `wifi_status.pending`. A crash-looping new firmware rolls
  back to the previous slot.

## Xiaomi Bluetooth Remote 2 Pro (ATVV Device Profile)

This section documents a second, **desktop-side-only** protocol profile. The
Xiaomi Bluetooth Remote 2 Pro (VID `0x2717`/PID `0x32B8`) speaks Google's ATVV
profile plus standard HID over GATT. **The StickS3 firmware is unchanged and
does not implement this protocol** — the entire ATVV stack (session state
machine, ADPCM decoding, PCM post-processing, Opus re-encoding) lives in the
desktop apps (Windows and macOS). Only protocol facts are recorded here;
design rationale and implementation detail live in
`Doc/Plan/xiaomi-remote-2-pro-support.md`, which remains the authoritative
source.

Device ID: `RC-XXXX`, coexisting with the StickS3 `VS-XXXX` IDs in
`paired_device_ids`. On Windows the ID is allocated from the low 16 bits of
the Bluetooth address; on macOS, which cannot read the BLE MAC, it is derived
from the CoreBluetooth peripheral UUID instead (see "macOS differences"
below). Pairing requires an OS-level Bond (no pairing code or account token);
without it the ATVV service is not discoverable. The remote only accepts a new
Bond while in pairing mode (hold Home + Menu 3–5 s until the LED blinks
rapidly); while still bonded to another host it refuses new bonds — unpair it
from the old host (or disable Bluetooth there) first.

### Key channel: standard HID over GATT

All keys except the voice key travel over the standard HID service `0x1812`
(Report ID 1, up to three 16-bit little-endian HID usages per report) and are
consumed natively by the OS as keyboard/consumer keys. On Windows the desktop
app can optionally **rebind** them via the per-device/global key map
(`[xiaomi.keys]` / `[device.<id>.xiaomi.keys]`, config keys are the 12
mappable button ids from `xiaomi_buttons.h`): a `WH_KEYBOARD_LL` hook
swallows the original key and `SendInput`s the mapped shortcut, with device
attribution proven by a Raw Input (RIDEV_INPUTSINK) correlator that matches
the HID VID `0x2717`/PID `0x32B8`. Keys without a mapping keep their native
OS behavior. On macOS the equivalent interception is implemented by
`XiaomiButtonInterceptManager` instead: a non-exclusive `IOHIDManager`
observation drives the decision (IOHID value callback → inject KeySpec / mark
for suppression, variable-element usage matching with page `0x07`), and a
CGEvent tap only swallows the OS-native keyDown/systemDefined events to avoid
double-firing — back (`0xF1`) and menu (`0x65`) never produce a keyDown
CGEvent, and volume keys arrive as systemDefined (subtype 8), so suppression
must be decided on the IOHID value callback. The power key (`0x66`), mappable
on both platforms since 2026-10-19 (macOS was the laggard; it was previously
a macOS-only "C-level, not mappable" exception), produces **two** native
systemDefined forms on macOS that both must be swallowed while the
IOHID-decided suppress window (300 ms, non-consuming) is armed: an initial
`NX_SUBTYPE_POWER_KEY` (subtype 1) event and an aux-control (subtype 8)
down/up pair whose special key code is `NX_POWER_KEY` (6) — the same
special-key posting channel as the volume keys, per Apple's `ev_keymap.h` /
`IOLLEvent.h` and PowerKey's dual-form suppression. When unmapped (or
`intercept` off) the power key keeps its native OS semantics. When a per-device
`[device.<id>.buttons].intercept` switch is on and a non-voice button carries
a `key`/`disabled` mapping, the OS-native key is suppressed and optionally
replaced (Windows design: `Doc/Plan/xiaomi-keymap-consumer.md`; macOS side:
`Doc/Plan/xiaomi-remote-button-mapping.md` §4.2). The
voice key is **not** an ordinary HID key: pressing it
makes the remote start an ATVV session (below), and the remote additionally
emits an F5 keystroke to the OS, which the desktop suppresses while a session
is starting (config `xiaomi_suppress_f5`; the mechanism differs per platform,
see "macOS differences" below).

### Audio channel: ATVV GATT service

| Characteristic | UUID | Direction / Properties |
| --- | --- | --- |
| Service | `AB5E0001-5A21-4F05-BC7D-AF01F617B664` | — |
| TX (commands) | `AB5E0002-5A21-4F05-BC7D-AF01F617B664` | Host → remote, write without response |
| Audio | `AB5E0003-5A21-4F05-BC7D-AF01F617B664` | Remote → host, notify |
| Control | `AB5E0004-5A21-4F05-BC7D-AF01F617B664` | Remote → host, notify |

Session flow (remote-driven, the host answers):

1. After connecting, the host subscribes to Audio/Control notifications and
   writes GET_CAPS (`0A 01 00 00 03 03`, v1.0) to TX.
2. Control delivers `0x0B` (CAPS): protocol version, codec bitmask
   (`0x02` = 16 kHz, `0x01` = 8 kHz — only 16 kHz is accepted), and the
   negotiated frame length (BE16, 0 means the 120-byte default).
3. Voice-key press has two variants depending on the remote model:
   - **2 Pro (verified on real hardware):** Control delivers `0x04`
     (STREAM_START) directly — press and stream-open in one frame, with
     `bytes[1]` = interaction (`0x03`), `bytes[2]` = codec (`0x02` = 16 kHz,
     anything else is rejected), `bytes[3]` = a session counter. No `0x08`
     is sent and the host must NOT answer with the `0x0C` ACK; Audio
     notifications (~66 fps at the 120-byte frame length) start flowing
     immediately after `0x04`.
   - **RC003 (legacy):** Control delivers `0x08` (MIC_OPEN); the host answers
     with TX `0x0C 0x00` (ACK) and the remote follows with `0x04`
     (STREAM_START) once the stream actually starts.
4. Control `0x0A` (AUDIO_SYNC) carries the ADPCM predictor/step and resets the
   decoder. RC003 units restart the encoder at session start without sending
   SYNC, so the desktop also hard-resets the decoder on `0x04`.
5. Voice-key release: Control delivers `0x00` (STOP; trailing bytes such as
   `00 02` are tolerated). Because Audio and Control are two separate
   characteristics, trailing audio packets can arrive after STOP — the desktop
   allows a 150 ms tail grace window, and refuses to reopen a session within
   300 ms of STOP.
6. On disconnect/exit the host writes TX `0x0D <session_id>` (MIC_CLOSE).

Audio format: IMA/DVI ADPCM, 4 bits per sample, high nibble first, 16 kHz
mono. Audio notifications carry a headerless, sequence-number-free ADPCM byte
stream; the desktop accumulates bytes across notifications and cuts frames at
the CAPS-negotiated frame length (default 120 bytes = 240 samples), decodes to
int16 PCM, then re-encodes to Opus so the downstream Ogg/ASR pipeline is
identical to the StickS3 path. Between decode and re-encode the desktop runs a
PCM post-processing chain: three-point smoothing → 120 Hz Butterworth high-pass
(plosive suppression) → fixed `gain_db` pre-gain → software AGC (-12 dBFS
target, +12 dB max gain, noise gate, 0.8FS instantaneous limiter) — algorithmically identical to
the firmware chain (`audio_pipeline.c`), each stage re-quantized to int16 and
bit-aligned across the Swift/C++/Python implementations, with per-session
`hpf`/`agc` kill switches in `[device.<id>.xiaomi]` (see
`Doc/Plan/xiaomi-direct-desktop-hpf-agc.md`). With no sequence numbers, a lost
packet drifts the decoder until the next sync.

Key mapping: ATVV voice-key press (`0x08` MIC_OPEN on RC003, `0x04`
STREAM_START on the 2 Pro) and release (`0x00` STOP) are normalized to
`primary` `button_down`/`button_up`. Unlike the StickS3 (where the firmware
detects it), the voice key's double-click timing detection runs on the desktop
and synthesizes `button_double_click` with `button:"primary"`.

Control `0x0E` (controlKey) is an **E1 pen extension** (not part of the stock
Xiaomi remote): a `0E <key> <pressed>` frame (`key`: `0x01` Mark / `0x02` Stop;
`pressed`: `0x00`/`0x01`) that the desktop maps to the remote's OK/Back buttons
— Mark → `ok` (natural Enter), Stop → `back` (natural Backspace, repeated while
held via the key-mapping long-press cadence). It arrives as a synthetic
`gateway_key` state event (`key` = the button name, `pressed` = the edge),
routed through the coordinator's existing key-mapping and repeat machinery, and
does **not** participate in the voice key's tap/hold state machine. Unknown key
ids or truncated frames are ignored. The pen only sends it while its own
recorder is idle, so the two keys keep their stock meaning while it records.

Battery: standard Battery Service `0x180F` / `0x2A19` (read + notify). On
both desktops the level is reported to the coordinator as a `battery_status`
state event synthesized from the characteristic value (same shape as the
StickS3 firmware event), surfaced in the tray device submenu title. On macOS
the discovery runs as a separate pass after the ATVV session is established
(`discoverServices([0x180F])` followed by an initial read and a notify
subscription); failures are logged and never block the audio path.

### macOS differences

The macOS port implements the same ATVV profile with these platform-specific
deviations from the Windows description above:

- **Device ID allocation.** CoreBluetooth does not expose the BLE MAC, so the
  `RC-XXXX` ID is derived from the SHA-256 of
  `CBPeripheral.identifier.uuidString` (first 4 hex digits). The peripheral
  UUID is persisted in the `paired_devices` entry's addr field
  (`kind="uuid"`), and reconnects resolve the UUID back to the ID via
  `retrievePeripherals(withIdentifiers:)`.
- **F5 suppression.** Implemented with a CGEvent HID event tap (requires
  Accessibility permission; without it the app logs and gives up). The tap
  callback must not block, so the Windows layer that waits up to 80 ms inside
  the keyboard hook for mic-open evidence is replaced by tentatively
  swallowing the first F5 keydown and replaying it after ~100 ms when no
  mic-open evidence arrived. The 80 ms proximity window and the key-sequence
  latch are semantically identical to Windows.
- **No heartbeat probe.** The Windows desktop periodically reads a probe
  characteristic to feed its 90 s silence teardown; macOS has no such
  teardown and relies on CoreBluetooth disconnect callbacks instead, so no
  probe traffic is generated.

## Runtime State Machine

StickS3:

```text
boot -> advertising -> connected -> idle -> recording -> idle
```

The firmware dims the display after 10 seconds of idle time, turns the screen off after 20 seconds, and enters deep sleep after 5 minutes on battery power; while charging or USB powered it stays at the screen-off stage. The front button wakes the device from deep sleep. Picking up the device (detected via BMI270) wakes the display from the dimmed/screen-off states back to active.

macOS:

```text
needs_pairing -> scanning -> ready -> recording -> thinking -> pending_confirmation -> ready
```

During recognition and confirmation, the firmware keeps showing the thinking cat
until the app sends `ui_state:ready`. During pending confirmation, `primary`
confirms or pauses according to the app's internal countdown mode, and
`secondary` cancels. When idle, `secondary` restores the last recoverable input
confirmation. These meanings are app state-machine behavior, not firmware
protocol events.

Recordings shorter than 0.5 seconds are discarded locally and are not sent to ASR.

## ASR Transport

The desktop app can connect either directly to Volcengine or to VoiceStick Cloud. Both providers use the same WebSocket binary framing in the client, so request, audio, response, and error handling are shared.

Volcengine endpoint:

```text
wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async
```

VoiceStick Cloud default endpoint:

```text
wss://api.xiaozhi.me/voicestick/asr/
```

The first request payload currently sent by the desktop app is:

```json
{
  "user": {"uid": "voice-stick-local"},
  "audio": {
    "format": "ogg",
    "codec": "opus",
    "rate": 16000,
    "bits": 16,
    "channel": 1
  },
  "request": {
    "model_name": "bigmodel",
    "enable_nonstream": true,
    "show_utterances": false,
    "enable_ddc": true
  }
}
```

The desktop app buffers Ogg chunks until the recording reaches 0.5 seconds, then starts ASR and flushes the buffered chunks. On button release, it sends the final Ogg chunk with the WebSocket last-packet flag and waits for the final response.

VoiceStick Cloud business errors should use the same error frame shape as Volcengine: message type `0x0f`, a four-byte big-endian error code, a four-byte big-endian message size, and a UTF-8 message. For quota or billing errors, the message should be JSON so the desktop app can surface an upgrade action:

```json
{
  "error": "quota_exceeded",
  "message": "Daily free quota has been used up.",
  "upgrade_url": "https://voicestick.app/account/billing"
}
```

See `docs/volcengine-asr.md` for the trimmed Volcengine API notes used by the desktop app.
