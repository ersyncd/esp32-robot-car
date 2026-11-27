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

Each joint spreads its own value range over the full 500–2500 μs pulse span, so the 0–70 grip keeps the same resolution as the 0–180 arm. Both ranges are clamped in firmware: a command outside them is pinned to the limit, and nothing can drive the grip past 70.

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

Mobile-first Tailwind CSS 4 markup, no UI framework. Hold a direction button to drive; releasing sends `stop`. The device also stops on its own if commands stop arriving (see below).

ARM and GRIP are buttons, not sliders: ARM UP / ARM DOWN and GRIP OPEN / GRIP CLOSE. A tap moves one step, holding repeats every 50 ms, and the step size is the `servoStep` setting (1–45°, default 5) on the Setup page. Both the page and the firmware clamp to the locked travel: ARM 0–180 and GRIP 0–70.

pnpm 12 reads its settings from `web/pnpm-workspace.yaml`; the lockfile pins exact versions, so the release-age gate is disabled there and esbuild's postinstall is allowed.

## API

| Method | Path | Purpose |
| --- | --- | --- |
| `GET` | `/api/status` | telemetry: uptime, RSSI, IP, mDNS name, MQTT state, heap, loop rate, max loop gap, command count, motor outputs |
| `POST` | `/api/cmd` | diagnostic only, not a control path (see rule 1); `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}`, replies with server-side handling time in µs |
| `GET` | `/` and `/assets/*` | embedded UI, gzip + `ETag` (304 on revalidation) |

`POST` to a static asset path returns `405`, and unknown paths fall through to `index.html`.

### mDNS

The device answers to **`echo.local`** (`http://echo.local/`), so the UI is reachable without looking up the DHCP address. The responder (`ESPmDNS`, mDNS instance `ECHO Rover`) is started once from `loop()` right after the HTTP server begins, and it also advertises `_http._tcp` on port 80. `mdnsStarted` is reset whenever `MDNS.begin()` fails, so the next loop pass retries. The active name is reported as `mdns` in `/api/status`.

`.local` resolution needs a multicast-DNS client on the querying machine: it works out of the box on Linux with Avahi, on macOS/iOS, and on Android 12+. Windows needs Bonjour (installed with iTunes or the Bonjour SDK); without it, use the IP from `/api/status`.

## MQTT

EMQX Serverless, `mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883`, TLS validated against `emqxsl-ca.crt` (embedded via `src/emqx_ca.h`). Username `echo-team`. This is the control path (rule 1). Port `8084` is the MQTT-over-WSS endpoint the embedded dashboard uses.

| Topic | Direction | Payload |
| --- | --- | --- |
| `echo/cmd` | subscribe (QoS 1) | `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}` or analog `{"throttle":-100..100,"steer":-100..100}`; add `"brake":true` to stop without the inertia glide. Add `"arm":0-180` / `"grip":0-70` for the servos. A message with only `arm`/`grip` moves those joints and leaves the motors untouched. Set `"probe":true` on one-off measurements to receive a matching `echo/probe` message with microsecond phase timestamps |
| `echo/state` | publish (retained) | state JSON (also served at `/api/status`), including `arm`, `grip`, `servoStep`, `turnPct`, `rampStep`, `rampMs`, `brakePct`, `coastMs` and `coasting`, at most every 5 s plus immediately after a command |
| `echo/telemetry` | publish (QoS 0) | `{tObj,tAmb,rtc,rtcOk,i2cOk,sdOk,logLines,alert,thresholdC,alertEnabled,arm,grip,servoStep,telemetryMs,logMs,turnPct,rampStep,rampMs,brakePct,coastMs,alertUrl,heap,rssi,drops}` every `telemetryMs` (default 2000) |
| `echo/config` | subscribe (QoS 1, retained) | `{thresholdC,telemetryMs,logMs,turnPct,rampStep,rampMs,brakePct,coastMs,servoStep,alertEnabled,alertUrl}` persisted to NVS; `{epoch}` sets the DS3231 clock and is published non-retained |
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

`CMD_TIMEOUT_MS` (1200 ms) stops the motors when no command arrives. The web UI re-sends a held direction every 400 ms, so a dropped link, a closed tab or a dead battery in the phone stops the rover instead of leaving it driving. Motor speeds ramp at 25 % per 15 ms tick to avoid current spikes.

## Testing

```bash
pio test -e native                      # mixing, clamping, ramping, timeout wrap, servo mapping, threshold hysteresis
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
| Flash usage | **1 384 015 B** (44.0 % of the 3 MB app partition) |
| RAM (static) | **52 292 B** (16.0 % of 327 680 B); the earlier build left ~103 kB heap free at runtime |
| `loopHz` | ~4–6 kHz (idle) → ~166 kHz with these probes (loop body is tiny; harmless) |
| Max loop gap since last probe | p50 13 ms, p95 27 ms |
| Embedded UI, gzipped | **6 505 B** (3 files) |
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
