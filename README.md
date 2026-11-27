# Echo Rover

ESP32 rover firmware with the control UI compiled into the same binary, plus MQTT for remote control.

- **One binary.** The Vite frontend is gzipped at build time into `include/svelteesp32.h`, so `pio run -t upload` flashes firmware *and* web app together. No SPIFFS/LittleFS partition, no `uploadfs` step.
- **PsychicHttpServer V2** serves the UI and a small JSON API from flash.
- **PsychicMqttClient** speaks MQTT over TLS to EMQX Serverless.
- **Non-blocking.** `loop()` never calls `delay()` and never waits: motor ramps, WiFi retries, MQTT telemetry and safety timeouts are all `millis()`-gated.

## Control path (rule 1)

Every motion command travels over the internet to the MQTT broker. The rover is controllable only while its MQTT session to EMQX (`mqtts://…:8883`) is up.

- The control protocol is MQTT: publish `echo/cmd`, subscribe to `echo/state` and `echo/availability`.
- HTTP and WebSocket are not control channels. `POST /api/cmd` exists for bring-up diagnostics and is slated for removal; LAN-only control is unsupported.
- A browser dashboard (embedded here or deployed on Vercel) reaches the broker with MQTT over WebSocket/TLS on port `8084`. That is still MQTT; the WebSocket layer only substitutes for raw TCP inside the browser. Do not build a custom WebSocket or HTTP command channel.
- If the internet or the broker is unavailable, the rover must stay stopped. No commands arrive, and the 1200 ms safety timeout zeroes the motors.
- The embedded UI speaks MQTT over WSS `8084` directly (`web/src/main.ts`). `POST /api/cmd` remains a bring-up diagnostic only.
- The fallback access point (`echo-setup`) is not a control path either: it serves the WiFi manager only, the Drive controls are hidden in that mode, and it carries no command channel.

## Hardware

L298N motor driver wired to an ESP32 Dev Module:

| L298N | ESP32 GPIO | Notes |
| --- | --- | --- |
| IN1 | 27 | left motor direction |
| IN2 | 26 | left motor direction |
| IN3 | 25 | right motor direction |
| IN4 | 33 | right motor direction |
| ENA | 14 | left motor speed, LEDC PWM 20 kHz / 8 bit |
| ENB | 12 | right motor speed, LEDC PWM 20 kHz / 8 bit |
| GND | GND | common ground with the ESP32 |

Remove the ENA/ENB jumpers on the L298N so the ESP32 drives the enable pins.

### Sensors, servos and storage

| Device | Signal | ESP32 GPIO | Notes |
| --- | --- | --- | --- |
| MLX90614 | SDA / SCL | 21 / 22 | I2C address `0x5A` |
| DS3231 RTC | SDA / SCL | 21 / 22 | I2C address `0x68`, same bus as the MLX90614 |
| microSD | SCK / MISO / MOSI / CS | 18 / 19 / 23 / 5 | ESP32 VSPI defaults; card powered from 3V3 |
| MG995 ARM | PWM | 16 | signal only; value 0 = turun, 180 = naik |
| MG995 GRIP | PWM | 17 | signal only; value 0 = open, 70 = close, 70 is the mechanical stop |

Pulse endpoints are per joint and trimmable from Settings: ARM spreads 0–180° over 500–2500 μs (11.1 μs/degree) and GRIP spreads 0–70° over 500–1300 μs (11.4 μs/degree), the scale the claw was calibrated on. Stretching GRIP over the full 2500 μs span doubles it to 28.6 μs/degree, which drives the claw roughly twice past its mechanical stop well before 70° — that is the bug fixed in 0.2.3, so keep the span near 800 μs. `gripMaxDeg` (default 30, editable in Settings) is a second, lower ceiling for calibration; the 70° hard lock stays in code. Both joints clamp in firmware, and `armPulse` / `gripPulse` in `echo/state` report the microseconds actually written, which is what to watch while trimming.

The servos share the LEDC peripheral with the motors but run at 50 Hz on their own timer, while the motor channels stay at 20 kHz. Power the two MG995s from an external 5–6 V supply and tie its ground to the ESP32 ground; do not run them from the board's 5 V pin.

## Setup

1. `cp src/secrets.h.example src/secrets.h` and fill in WiFi and MQTT credentials.
2. `pio run -t upload` — the pre-build script installs pnpm deps if needed, builds the UI, regenerates `include/svelteesp32.h`, then compiles and flashes.

Without `src/secrets.h` the firmware still builds and boots into a setup access point (`echo-setup` / `echo-setup`, UI at `http://192.168.4.1/`), which is enough to check the UI on real hardware. The setup AP is diagnostic only; it is not a control path (rule 1).

## Frontend

```bash
cd web
pnpm install
pnpm dev          # hot reload; the UI talks to the broker directly, no proxy
pnpm build        # writes dist/, which the PlatformIO script embeds
```

Mobile-first Tailwind CSS 4 markup, no UI framework. The Drive page is a landscape-first cockpit: HUD and live readouts at the top, MAX SPEED and the round ARM/GRIP pads in the middle, and the throttle/steer deck pinned to the bottom of the screen where the thumbs land. Hold a pad to drive; releasing sends `stop` and runs the brake sequence (see below). There is one drive mode: split throttle/steer, so the left pad is throttle and the right pad is steering.

ARM and GRIP are round hold pads, one per joint. A press adds `armStepDeg` / `gripStepDeg` (default 5° each) every `jointTickMs` (default 50 ms). With `armInterpMs` / `gripInterpMs` above zero the rise is spread one degree at a time instead of jumping, so a step walks 1-2-3-4-5 at a speed set per joint; at 0 the whole step lands at once. Hold keeps stepping until the joint hits its ceiling (`gripMaxDeg` for GRIP, 180 for ARM), where the pad turns amber and stops.

Every readout that is only useful live — throttle/steer bars, coast and brake indicators, joint pulses, RSSI, heap, loop rate — stays on Drive. The Setup panel holds configuration only: it is the single place for the values in the tuning table below, and it writes them to `echo/config`.

All dialogs are custom, never the browser's: `toast()` for non-blocking confirmations that fade after a few seconds and can be dismissed, and a blocking `confirmDialog()` for yes/no decisions (REBOOT, RESET, joining a network) that stays on screen until it is answered. `alert`, `confirm` and `prompt` are not used anywhere in the UI.

pnpm 12 reads its settings from `web/pnpm-workspace.yaml`; the lockfile pins exact versions, so the release-age gate is disabled there and esbuild's postinstall is allowed.

## API

| Method | Path | Purpose |
| --- | --- | --- |
| `GET` | `/api/status` | telemetry: uptime, RSSI, IP, mDNS name, MQTT state, heap, loop rate, max loop gap, command count, motor outputs, `apMode`/`staSsid`/`apIp`, joint pulses and the full tuning block |
| `POST` | `/api/cmd` | diagnostic only, not a control path (see rule 1); `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}`, replies with server-side handling time in µs |
| `GET` `POST` | `/api/wifi/scan` | `GET` returns the cached sweep and starts one if there is none; `POST` always starts a fresh one. The sweep runs asynchronously; the reply reports `scanning`, the result arrives on `echo/wifi` |
| `GET` | `/api/wifi/status` | network JSON: `apMode`, `staUp`, `staSsid`, `apSsid`, `ip`, `rssi`, `scanning`, `scanFailed`, `networks[{ssid,rssi,secure}]` |
| `POST` | `/api/wifi` | `{ssid,pass}` — save to NVS and re-join; an empty `ssid` clears the stored credentials |
| `POST` | `/api/reboot` | restart after the reply is sent; requires `{"confirm":true}` |
| `POST` | `/api/reset` | factory reset (clear NVS, restore defaults, republish the retained config) then restart; requires `{"confirm":true}` |
| `GET` | `/` and `/assets/*` | embedded UI, gzip + `ETag` (304 on revalidation) |

`POST` to a static asset path returns `405`, and unknown paths fall through to `index.html`.

### mDNS

The device answers to **`echo.local`** (`http://echo.local/`), so the UI is reachable without looking up the DHCP address. The responder (`ESPmDNS`, mDNS instance `ECHO Rover`) is started once from `loop()` right after the HTTP server begins, and it also advertises `_http._tcp` on port 80. `mdnsStarted` is reset whenever `MDNS.begin()` fails, so the next loop pass retries. The active name is reported as `mdns` in `/api/status`.

`.local` resolution needs a multicast-DNS client on the querying machine: it works out of the box on Linux with Avahi, on macOS/iOS, and on Android 12+. Windows needs Bonjour (installed with iTunes or the Bonjour SDK); without it, use the IP from `/api/status`.

## Network management

The device joins a router as a station. Credentials live in NVS under `ssid` / `pass` and fall back to `secrets.h`; both are editable from the WiFi manager without reflashing.

Three ways in, all of which end in `WiFi.begin()` with no mode change (see the invariant in `AGENTS.md` — switching WiFi mode at runtime resets the chip):

- **Control page popup.** The "Jaringan" button on Drive opens the WiFi manager: a scan list with RSSI, a password field and REBOOT / RESET, each behind a blocking confirm dialog.
- **MQTT, from anywhere.** `echo/cmd {"wifiScan":true}` starts a sweep and the result lands on the retained `echo/wifi` topic; `echo/config {"wifiSsid":…,"wifiPass":…}` moves the rover to another network from the Vercel dashboard.
- **Setup AP.** If the station never connects within ~10 s of boot, `setup()` raises `softAP(apSsid, apPass)` (default `echo-setup` / `echo-setup`, both editable) and the UI at `http://192.168.4.1/` opens straight into the WiFi manager with the Drive controls hidden. The AP is a credential-entry surface only — the rover cannot be driven over it.

The AP can only appear during boot, because the mode is fixed there. If the station drops later, the device retries every 5 s (a retry is skipped while a scan is running, so a connect attempt cannot cut a sweep short) and restarts into the boot path after `staRebootSec` (default 90 s, `0` disables it) — but not while a phone is still on the setup AP, so the page does not vanish under the operator.

A sweep is asynchronous: `requestWifiScan()` only raises a flag, `loop()` starts the scan and polls it, and the UI is told `scanFailed` if the driver gives no result within 12 s. Keeping every read and write of the scan state on one task is what stops a request that arrives during a poll from being mistaken for a finished result.

## Tuning

Everything that is worth changing while debugging lives in one `Tuning` struct, persists to NVS, travels on `echo/config`, and is echoed in `echo/state` so the Setup page and the firmware always show the same numbers. `echo/config` is retained, which is also why a factory reset publishes the defaults back to it before restarting.

| Key (NVS → JSON) | Default | Range | Meaning |
| --- | --- | --- | --- |
| `gMax` → `gripMaxDeg` | 30 | 1–70 | GRIP operating ceiling (70 stays the hard lock) |
| `aMin`/`aMax` → `armMinUs`/`armMaxUs` | 500/2500 | 300–1500 / 1500–2700 | pulse at ARM 0° / 180° |
| `gMin`/`gMaxU` → `gripMinUs`/`gripMaxUs` | 500/1300 | 300–1500 / 800–2700 | pulse at GRIP 0° / 70° |
| `aStep` → `armStepDeg` | 5 | 1–90 | degrees per hold tick, ARM |
| `gStep` → `gripStepDeg` | 5 | 1–90 | degrees per hold tick, GRIP |
| `jTick` → `jointTickMs` | 50 | 10–500 | hold repeat interval for both pads |
| `aInt` → `armInterpMs` | 0 | 0–1000 | 0 = the step lands at once; above 0 it walks 1° per `interp/step` ms |
| `gInt` → `gripInterpMs` | 0 | 0–1000 | same, for GRIP |
| `kaMs` → `keepaliveMs` | 200 | 50–1000 | how often a held throttle/steer is re-sent |
| `cmdTo` → `cmdTimeoutMs` | 1200 | 400–5000 | fail-safe stop when commands stop arriving |
| `brkMs` → `brakeMs` | 90 | 0–500 | length of the counter-drive pulse (0 disables it) |
| `brk` → `brakePct` | 60 | 0–100 | strength of the pulse, relative to the speed at release |
| `coastMs` | 150 | 0–800 | glide kept after release before the brake fires |
| `turnPct` | 50 | 0–100 | inner-wheel gain for turns |
| `rampStep` / `rampMs` | 25 / 15 | — | acceleration ramp size and tick |
| `thresholdC` / `telemetryMs` / `logMs` / `alertEnabled` / `alertUrl` / `alertCooldownMs` | 50 / 2000 / 1000 / on / Firebase node / 30000 | — | temperature alert and logging |
| `staRebootSec` | 90 | 0–3600 | restart after this long without a station (0 = never) |
| `apSsid` / `apPass` | `echo-setup` | 1–31 / 8–63 | setup AP name and password |

## MQTT

EMQX Serverless, `mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883`, TLS validated against `emqxsl-ca.crt` (embedded via `src/emqx_ca.h`). Username `echo-team`. This is the control path (rule 1). Port `8084` is the MQTT-over-WSS endpoint the embedded dashboard uses.

| Topic | Direction | Payload |
| --- | --- | --- |
| `echo/cmd` | subscribe (QoS 1) | `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}` or analog `{"throttle":-100..100,"steer":-100..100}`; add `"brake":true` to stop without the inertia glide. Add `"arm":0-180` / `"grip":0-gripMaxDeg` for the servos; a message with only `arm`/`grip` moves those joints and leaves the motors untouched. `"wifiScan":true` starts a sweep whose result lands on `echo/wifi`. Set `"probe":true` on one-off measurements to receive a matching `echo/probe` message with microsecond phase timestamps |
| `echo/state` | publish (retained) | state JSON (also served at `/api/status`): motor outputs and `coasting`/`braking`, `arm`/`grip` with `armPulse`/`gripPulse`, the network block (`apMode`, `staUp`, `staSsid`, `apSsid`, `apIp`), and every tuning value below. Published immediately after a command, a joint move or a config save, and at least every 5 s |
| `echo/telemetry` | publish (QoS 0) | `{tObj,tAmb,rtc,rtcOk,i2cOk,sdOk,logLines,alert,arm,grip,armPulse,gripPulse,heap,rssi,drops}` plus the whole tuning block, every `telemetryMs` (default 2000) |
| `echo/config` | subscribe (QoS 1, retained) | the whole tuning table, persisted to NVS, plus `{reboot:true}`, `{reset:true}`, `{wifiSsid,wifiPass}` and `{epoch}`. WiFi credentials are applied and stored but never echoed back or retained; `epoch` is non-retained |
| `echo/wifi` | publish (retained) | the last sweep: `{apMode,staUp,staSsid,apSsid,ip,rssi,scanning,scanFailed,networks[{ssid,rssi,secure}]}`. Request one with `echo/cmd {"wifiScan":true}` |
| `echo/alert` | publish (QoS 1) | `{device,temperature,ambient,threshold,rtc,uptimeMs}` once per upward threshold crossing (2 °C hysteresis) |
| `echo/availability` | publish (retained, LWT) | `online` / `offline` |
| `echo/probe` | publish (non-retained, diagnostic only) | `{cmdCount, rxUs, parseUs, applyUs, loopWaitUs, statusUs, pubUs, pubRet, loopGapUs, heap, rssi}`; published once per matched probe command, after the state |

### Sensors, logging and threshold alerts

- **Sampling.** Object/ambient temperature and the RTC clock are read every `telemetryMs` (default 2 s) from `loop()`. A missing or failing sensor sets `i2cOk:false` and does not stop the rover.
- **microSD.** Rows are appended to `/echo_log.csv` with the header `ms,iso8601,tObj,tAmb,move,speed,arm,grip,alert`.
- **Alert.** When the object temperature crosses `thresholdC` (default 50 °C) the device publishes `echo/alert` and `PATCH`es the JSON to `alertUrl` (default the `missions/team17.json` Firebase node). A 2 °C hysteresis stops it re-firing on sensor noise; `alertEnabled:false` suppresses both.
- **Blocking I/O stays off the loop.** SD appends and the TLS `PATCH` run in a FreeRTOS worker task fed by an 8-slot queue. `loop()` only enqueues, so the motor ramp and the 1200 ms safety timeout keep their cadence. The worker skips the upload when free heap is below 60 kB.

The Firebase upload uses `WiFiClientSecure::setInsecure()` because that endpoint's certificate chain rotates; pin a CA if the endpoint becomes fixed.

## Safety behaviour

`cmdTimeoutMs` (1200 ms) stops the motors when no command arrives. The UI re-sends a held throttle/steer every `keepaliveMs` (200 ms), so a dropped link, a closed tab or a flat phone battery stops the rover instead of leaving it driving. Motor speeds ramp by `rampStep` every `rampMs` (25 % per 15 ms) to avoid current spikes.

Releasing a pad stops the rover in two stages:

1. **Glide.** `coastMs` (150 ms) keeps the last output briefly so a quick tap does not feel like hitting a wall.
2. **Counter-drive.** For `brakeMs` (90 ms) the firmware drives both wheels *against* their direction of travel, at `brakePct` (60 %) of the speed at release: motion forward gets a reverse pulse, and the wheels come to a real stop under motor torque instead of free-wheeling. The reversed target goes through the same ramp as every other command, so the direction never flips within one step, and the pulse is deliberately short and weaker than full power because the L298N takes a current spike on each reversal. `brakeMs: 0` turns the pulse off and leaves the plain glide-to-zero. `echo/state` shows which phase is running as `coasting` and `braking`.

A command that expires on the safety timeout skips both stages: with the link gone there is no operator to watch a reversal, so the target goes straight to zero.

## Testing

```bash
pio test -e native                      # mixing, clamping, ramping, timeout wrap, brake target, joint clamp/pulse mapping, threshold hysteresis
python3 tools/bench.py --host <ip>      # HTTP latency (LAN diagnostic)
ECHO_MQTT_PASSWORD=... python3 tools/bench.py --host <ip>   # + MQTT round trip (control path)
```

`tools/bench.py` measures `POST /api/cmd` and `echo/cmd` → `echo/state` and prints device loop health around each run. Use the MQTT row for control latency; the HTTP row is a LAN diagnostic. For a *breakdown* of where each millisecond goes, instrument the firmware and run `tools/latency_breakdown.py` (or the equivalent pattern used in this session): match `cmdCount` between publish and the received state, record `perf_counter()` around the command publish and the state receipt, and read back `lastCmdAgeMs` / microsecond fields from the payload. **Do not use a threaded paho client for control-path timing:** its background network thread delays callbacks and inflates results by ~90 ms p50 and ~1 s p95. Always use a single-threaded / synchronous event loop when measuring the device side.

### Measured latency (2026-11-22, DOIT ESP32 DevKit V1, host and device on the same 2.4 GHz AP)

Host↔broker TCP RTT (broker-only echo): p50 7 ms, p95 100 ms. MQTT broker PUBACK adds negligible overhead (~1 ms).

Device internal (extracted from `echo/probe` metrics published alongside the state):

| Phase | p50 | p95 | Notes |
| --- | --- | --- | --- |
| JSON parse (`deserializeJson`) | 0.50 ms | 0.58 ms | Tiny payload (~30 B). |
| Apply command (mixMove + clamp + motor set) | 0.23 ms | 0.40 ms | |
| Loop pickup (apply → next `publishState`) | 3.9 ms | 5.4 ms | Set by the MQTT task priority (5) pre-empting the loop task (1); unavoidable without restructuring tasks. |
| Build state JSON | 2.40 ms | 2.79 ms | Contains `WiFi.RSSI()`, `heap_caps_get_free_size`, etc. Cached occasionally would shave this. |
| TLS write (`mqtt.publish`, async=false) | 2.00 ms | 4.30 ms | Synchronous into lwIP/TLS; the socket returns immediately. |
| **Total device** | **~9 ms** | **17 ms** | Still well below the 1200 ms safety timeout. |

Network remainder (total cmd→state minus device total) is dominated by the WiFi / internet path:

| Path | p50 | p95 |
| --- | --- | --- |
| Host↔broker (TCP) | 6 ms | 70–85 ms |
| Device↔broker (WiFi, channel 1, RSSI −66…−70) | ~23 ms | 70–170 ms |
| Full cmd→state (TCP publisher ↔ device) | 44 ms | 180–240 ms |

ICMP to the device at 10 Hz sampling (same congested channel 1): avg 44.8 ms, max 537 ms. Switching the AP to channel 6 eliminated most neighbours in the scan and should cut the tail.

MQTT-over-WSS (the browser transport, port `8084`): connect/setup ~265 ms vs TCP ~30 ms; per-message echo p50 25 ms vs 7 ms. Every command from a browser therefore carries an extra ~18 ms p50 compared with a native TCP client.

Payload-size sweep (8 B … 4096 B) against the broker showed **no consistent effect** on RTT; the tail is path jitter, not throughput. QoS 0 vs QoS 1 also made no steady difference on the state delivery path (QoS 1 adds only the PUBACK leg, which arrives near the same time as the state because both are queued behind the same TLS record flush).

Other measured values (unchanged):

| Value | |
| --- | --- |
| Flash usage | **1 410 779 B** (44.8 % of the 3 MB app partition) as of 0.2.3 |
| RAM (static) | **52 756 B** (16.1 % of 327 680 B); ~50 kB heap free at runtime |
| `loopHz` | ~4–6 kHz (idle) → ~66 kHz with these probes (loop body is tiny; harmless) |
| Max loop gap | 20 ms over a 45 s run after a factory-reset reboot (p50 13 ms, p95 27 ms under the probe) |
| Embedded UI, gzipped | **~123 kB** (`index.html` 4 979 B + `index.css` 5 745 B + `index.js` 112 159 B; the JS is dominated by the MQTT-over-WSS client) |
| State payload | 219–223 B |
| Probe payload (metrics only) | 159–161 B |

### Optimizations to try next

We have already eliminated two known culprits (`delay()`, modem sleep, async outbox enqueue). The remaining ~30–40 ms p50 is the network/WiFi link. Actionable steps:

1. **Change the AP channel.** Channel 1 was crowded with three co-channel APs in our scan. Moving the local AP to channel 6 (empty in the scan) reduces 2.4 GHz interference and should lower the tail.
2. **Improve RSSI.** −66 dBm is acceptable but not tight; moving the rover 1–2 m closer to the AP or adding a whip antenna can drop TLS write variance and retransmits.
3. **Keep `WiFi.setSleep(false)` and `async=false`.** Both were required previously.
4. **Budget WSS overhead for the browser.** The upcoming UI migration will flow through port `8084`; budget an additional ~18 ms p50 plus tail over pure TCP.
5. **Compact the state payload** (binary or trimmed JSON) if flash/CPU headroom becomes a concern. Current JSON is fine for latency.
6. **Remove the `echo/probe` topic** from production builds (`#undef ECHO_PROBE`) once measurements are complete; it adds one extra publish per command and keeps the metrics visible over serial/log.

The embedded UI now uses MQTT over WSS (`8084`); `/api/cmd` survives only as a diagnostic.


## Layout

```
src/main.cpp        firmware: HTTP routes, MQTT wiring, motors/servos, sensors, SD log, alert worker
src/echo_core.h     pure control logic, shared with the host unit test
src/emqx_ca.h       EMQX root CA as a C string (generated from emqxsl-ca.crt)
include/            generated svelteesp32.h (git-ignored, built by tools/build_web.py)
web/                Vite + Tailwind frontend
tools/build_web.py  PlatformIO pre-script: pnpm build -> svelteesp32 header
tools/bench.py      latency evaluation over HTTP and MQTT
test/test_core.cpp  host unit tests for src/echo_core.h
```

Build overrides: `board_build.partitions = huge_app.csv` (3 MB app, no OTA) leaves room for the embedded UI and TLS.
