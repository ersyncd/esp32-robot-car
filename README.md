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
- **Current gap:** the embedded UI still calls `/api/cmd` over HTTP. Migrating it to MQTT over WSS `8084` is the next task; until then, treat the UI as a local diagnostic.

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

## Setup

1. `cp src/secrets.h.example src/secrets.h` and fill in WiFi and MQTT credentials.
2. `pio run -t upload` — the pre-build script installs pnpm deps if needed, builds the UI, regenerates `include/svelteesp32.h`, then compiles and flashes.

Without `src/secrets.h` the firmware still builds and boots into a setup access point (`echo-setup` / `echo-setup`, UI at `http://192.168.4.1/`), which is enough to check the UI on real hardware. The setup AP is diagnostic only; it is not a control path (rule 1).

## Frontend

```bash
cd web
pnpm install
pnpm dev          # hot reload; proxies /api to $ECHO_DEVICE (default http://echo.local)
pnpm build        # writes dist/, which the PlatformIO script embeds
```

Mobile-first Tailwind CSS 4 markup, no UI framework. Hold a direction button to drive; releasing sends `stop`. The device also stops on its own if commands stop arriving (see below).

pnpm 12 reads its settings from `web/pnpm-workspace.yaml`; the lockfile pins exact versions, so the release-age gate is disabled there and esbuild's postinstall is allowed.

## API

| Method | Path | Purpose |
| --- | --- | --- |
| `GET` | `/api/status` | telemetry: uptime, RSSI, IP, MQTT state, heap, loop rate, max loop gap, command count, motor outputs |
| `POST` | `/api/cmd` | diagnostic only, not a control path (see rule 1); `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}`, replies with server-side handling time in µs |
| `GET` | `/` and `/assets/*` | embedded UI, gzip + `ETag` (304 on revalidation) |

`POST` to a static asset path returns `405`, and unknown paths fall through to `index.html`.

## MQTT

EMQX Serverless, `mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883`, TLS validated against `emqxsl-ca.crt` (embedded via `src/emqx_ca.h`). Username `echo-team`. This is the control path (rule 1). Port `8084` is the MQTT-over-WSS endpoint for browser dashboards; the current embedded UI still uses HTTP and is pending migration.

| Topic | Direction | Payload |
| --- | --- | --- |
| `echo/cmd` | subscribe (QoS 1) | `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}` |
| `echo/state` | publish (retained) | `/api/status` payload, at most every 5 s plus immediately after a command |
| `echo/availability` | publish (retained, LWT) | `online` / `offline` |

## Safety behaviour

`CMD_TIMEOUT_MS` (1200 ms) stops the motors when no command arrives. The web UI re-sends a held direction every 400 ms, so a dropped link, a closed tab or a dead battery in the phone stops the rover instead of leaving it driving. Motor speeds ramp at 25 % per 15 ms tick to avoid current spikes.

## Testing

```bash
pio test -e native                      # control logic: mixing, clamping, ramping, timeout wrap
python3 tools/bench.py --host 192.168.4.1            # HTTP latency (LAN diagnostic)
ECHO_MQTT_PASSWORD=... python3 tools/bench.py --host 192.168.4.1   # + MQTT round trip (control path)
```

`tools/bench.py` reports min/p50/p95/max for `POST /api/cmd` and for an `echo/cmd` → `echo/state` round trip, and prints device loop health before and after so regressions show up as numbers. Judge control latency from the MQTT row; the HTTP row is a LAN diagnostic.

Measured on a DOIT ESP32 DevKit V1, n=20, host and device on the same 2.4 GHz AP (RSSI about −73 dBm). The MQTT rows are the control path; the HTTP rows are LAN diagnostics:

| Metric | Before | After |
| --- | --- | --- |
| `POST /api/cmd` round trip | p50 1035 ms | p50 **38.7 ms**, p95 45.9 ms |
| MQTT `echo/cmd` → `echo/state` | p50 2824 ms | p50 **72.3 ms**, p95 268.4 ms |
| MQTT broker-only round trip | — | p50 18.8 ms (same internet jitter as p95) |
| ICMP RTT to device | avg 247 ms | avg **6.7 ms** |
| Server-side handling | ~1.05 ms (`serverUs`) | **~1.0–1.3 ms** (`serverUs`) |
| Device rx → state publish | — | **4 ms** (`lastCmdAgeMs` in the payload) |
| Loop rate / max gap | 4.6 kHz / 305 ms | ~6 kHz / 306 ms (boot-only max) |
| Static asset revalidation | `304`, **0 bytes** | unchanged |
| Embedded UI, gzipped | **6,505 B** (3 files) | unchanged |
| Free heap | ~160 kB | **~103 kB** |
| Firmware | **1,137,407 B** flash (36.2 % of the 3 MB app partition) | 15 % RAM |

Two fixes produced the improvement. `WiFi.setSleep(false)` removes modem sleep, which held every packet for 100–500 ms. State publishes pass `async=false`; the library's default outbox enqueue added about 435 ms before the message left the device. The remaining MQTT spread follows the internet path: the broker-only probe shows the same p95 spikes.


## Layout

```
src/main.cpp        firmware: HTTP routes, MQTT wiring, motor control, safety timeout
src/echo_core.h     pure control logic, shared with the host unit test
src/emqx_ca.h       EMQX root CA as a C string (generated from emqxsl-ca.crt)
include/            generated svelteesp32.h (git-ignored, built by tools/build_web.py)
web/                Vite + Tailwind frontend
tools/build_web.py  PlatformIO pre-script: pnpm build -> svelteesp32 header
tools/bench.py      latency evaluation over HTTP and MQTT
test/test_core.cpp  host unit tests for src/echo_core.h
```

Build overrides: `board_build.partitions = huge_app.csv` (3 MB app, no OTA) leaves room for the embedded UI and TLS.
