# Changelog

## 0.2.3 — 2026-11-27

GRIP pulse scale corrected, a brake that really reverses the wheels, one table for every tuning
value, a WiFi manager with setup-AP fallback, a thumb-first Drive layout and custom dialogs.

### Fixed

- **GRIP reached its mechanical stop at 30°.** 0.2.2 spread each joint over the full 500–2500 μs pulse span, which doubled GRIP's resolution to 28.57 μs/degree; 70° then asked for 2500 μs, roughly twice past the stop, and 30° already sat on it. GRIP now spreads 0–70° over 500–1300 μs (11.43 μs/degree), the scale the claw was calibrated on, and 70° lands where the claw actually closes.
- A factory reset now republishes the defaults to the retained `echo/config` with `retain=true`. The broker's old copy used to be applied straight back on the next connect.
- The WiFi scan no longer reports a driver failure as a finished sweep, announces its result on both the synchronous and asynchronous paths, and runs entirely on `loop()`'s task — a request arriving mid-poll used to be read as a result.

### Added

- **Real brake.** Releasing a pad runs `coastMs` of glide and then drives both wheels against their direction of travel for `brakeMs` at `brakePct` of the speed at release, through the same ramp as any other command so the direction never flips in one step. `brakeMs: 0` restores the old glide-to-zero. `echo/state` reports `coasting` / `braking`.
- **`struct Tuning`** — every debug and test value in one table, persisted to NVS, published on `echo/config`, echoed in `echo/state` and `echo/telemetry`, and edited from the Setup panel: `gripMaxDeg`, the four pulse endpoints, `armStepDeg`/`gripStepDeg`, `jointTickMs`, `armInterpMs`/`gripInterpMs`, `keepaliveMs`, `cmdTimeoutMs`, `brakeMs`, `staRebootSec`, `apSsid`/`apPass`.
- **WiFi manager.** A "Jaringan" button on Drive opens a sweep list with RSSI, a password field, REBOOT and RESET, each behind a blocking confirm. `echo/cmd {"wifiScan":true}` puts the same sweep on the retained `echo/wifi` for the Vercel dashboard, and `echo/config {wifiSsid,wifiPass}` moves the rover from anywhere. `/api/wifi/scan`, `/api/wifi/status`, `/api/wifi`, `/api/reboot` and `/api/reset` do the same on the LAN.
- **Setup AP fallback.** If the station does not come up within ~10 s of boot, `setup()` raises `softAP(apSsid, apPass)` (default `echo-setup`) and the UI opens on the WiFi manager with the Drive controls hidden. The AP carries no control path. A station that drops later is retried every 5 s and, past `staRebootSec`, restarts into that boot path.
- **Per-joint step and interpolation.** One press adds `armStepDeg` / `gripStepDeg` every `jointTickMs`; with `armInterpMs` / `gripInterpMs` above zero the step walks 1-2-3-4-5 instead of jumping, so the rise speed is set per joint.
- **Custom dialogs.** `toast()` for non-blocking confirmations that fade after a few seconds, `confirmDialog()` for blocking yes/no (REBOOT, RESET — RESET also requires the word typed). No browser `alert`/`confirm`/`prompt` remains.

### Changed

- The Drive page is a landscape cockpit: HUD on top, MAX SPEED and round ARM/GRIP pads in the middle, throttle/steer deck pinned to the bottom. ARM and GRIP are 52 px circles for thumb use.
- STICK mode is gone; split throttle/steer is the only drive mode. The STOP button is gone — releasing a pad stops, and the brake sequence does the rest.
- Every live readout stays on Drive; Setup holds configuration only.

### Verified

- `pio test -e native`: `echo_core: all assertions passed`, including the new `brakeTargetFor` and joint pulse/clamp cases.
- `pio run` / `pio run -t upload`: 1 410 779 B (44.8 % of 3 MB), RAM 16.1 %.
- On hardware over MQTT (single-threaded paho): `echo/cmd {"wifiScan":true}` → `echo/wifi` with 7 networks, `scanFailed:false`; a config save appeared in `echo/state` 194 ms later; `echo/config {"reset":true}` took the device offline at 3.5 s and back at 5.8 s with `uptimeMs` 5000 and every value at its default; `loopMaxGapMs` 20 ms and `drops` 0 over a 45 s run afterwards.

## 0.2.2 — 2026-11-27

ARM and GRIP buttons with locked travel ranges and a configurable step.

### Changed

- `pan`/`tilt` are now `arm`/`grip` everywhere: firmware fields, `echo/cmd`, `echo/state`, `echo/telemetry`, `/api/status` and the SD log header (`ms,iso8601,tObj,tAmb,move,speed,arm,grip,alert`).
- The two Drive-page sliders are buttons: ARM UP / ARM DOWN and GRIP OPEN / GRIP CLOSE. A tap is one step, holding repeats every 50 ms.

### Added

- `servoStep` (1-45°, default 5) in `echo/config`, NVS and telemetry: how many degrees one click or one hold tick adds.
- Locked travel: ARM 0-180 (0 down, 180 up) and GRIP 0-70 (0 open, 70 close, 70 is the mechanical stop), clamped in firmware and mirrored by the buttons.

### Fixed

- A long press no longer raises the browser context menu over a pad, and the iOS long-press callout is suppressed, so holding a button cannot select its label.
- A double tap on a button no longer triggers the browser zoom gesture.

### Verified

- `pio test -e native`: arm/grip clamp and grip pulse-span assertions added; the binary prints `echo_core: all assertions passed`.
- `pio run`: 1 393 739 B (44.3 % of the 3 MB partition), RAM 16.0 %.

## 0.2.1 — 2026-11-27

Controller cockpit, split throttle/steer, inertia glide and adjustable brake.

### Added

- Split drive deck: a left throttle half (maju/mundur) and a right steer half (kiri/kanan), side by side in landscape and portrait, with a centre STOP and per-axis reverse.
- `brakePct` (0-100, default 60) and `coastMs` (0-800, default 150) in `echo/config`, NVS and telemetry. Releasing the throttle keeps the last speed for `coastMs`, then brakes at `brakePct` per ramp tick.
- `"brake":true` on `echo/cmd` skips the glide, so the STOP button stops immediately.
- Drive page HUD: object/ambient temperature, RTT, motor output bars, RTC, heap, loop gap, uptime and command count. Settings keeps configuration only.

### Changed

- Landscape layout compacts the header, HUD, stage bar and utility row so the two control halves fit without overlap.
- The UI uses a dark cockpit theme with cyan throttle and amber steer accents.

### Verified

- `pio test -e native`: added brake-step assertions.
- `tsc --noEmit`, `pnpm build`: passed.
- 40/40 browser checks against the built UI: layout containment, hold/release, keepalive, reverse, diagonal keyboard, hard STOP, HUD updates, config publish and coast/brake on the device.
- `pio run`: 1 391 491 B (44.2 % of the 3 MB partition). The final CSS build could not be re-flashed because `/dev/ttyUSB0` disappeared; the device still runs the previous UI build.

## 0.2.0 — 2026-11-22

Sensors, servos, SD logging, threshold alerts; the embedded UI now speaks MQTT over WSS.

### Added

- MLX90614 (`0x5A`) and DS3231 (`0x68`) on `SDA=21` / `SCL=22`, sampled every `telemetryMs` (default 2 s) from `loop()`.
- microSD CSV logging to `/echo_log.csv` on the ESP32 VSPI pins (`SCK=18, MISO=19, MOSI=23, CS=5`).
- Two MG995 servos (pan `16`, tilt `17`) driven by core LEDC at 50 Hz / 16-bit, controlled from `echo/cmd` `pan`/`tilt`.
- `echo/telemetry` (every 2 s), `echo/config` (retained, persisted to NVS) and `echo/alert` topics.
- Threshold upload: an upward crossing of `thresholdC` (default 50 °C, 2 °C hysteresis) publishes `echo/alert` and `PATCH`es JSON to the configured Firebase node (default `missions/team17.json`).
- `epoch` on `echo/config` sets the DS3231 clock.
- `echo-worker` FreeRTOS task: SD appends and the TLS `PATCH` run off the control loop through an 8-slot queue.
- Dashboard: temperature/RTC/SD panel, pan/tilt sliders, alert and logging config, alert banner, and a YouTube-style fullscreen button that requests landscape orientation.
- `web/vercel.json` for deploying the dashboard.

### Changed

- The embedded dashboard dropped `/api/status` polling and `/api/cmd`; it connects to EMQX over WSS `8084`, publishes `echo/cmd`, and subscribes to `echo/state`, `echo/telemetry` and `echo/alert`.
- Broker credentials come from `ECHO_MQTT_*` build-time env vars, with local fallbacks.
- `echo/cmd` treats `move`/`speed` as optional, so a servo-only message no longer stops the motors.

### Fixed

- `emqxsl-ca.crt` was tracked in git; it is now ignored.
- `HTTPClient::PATCH` requires a non-const buffer; the alert upload casts accordingly.

### Verified

- `pio test -e native`: existing assertions plus servo pulse/duty mapping and threshold hysteresis.
- `pio run`: 1 384 015 B (44.0 % of the 3 MB partition); RAM 52 292 B (16.0 %).
- `pnpm build`: 349.95 kB JS (108.97 kB gzip).
- Not hardware-verified: LEDC servo/motor coexistence, servo travel, SD file contents, and a live Firebase `PATCH` result.

## 0.1.0 — 2026-11-22

Initial single-binary rover firmware.

### Decisions

- Rule 1: all motion commands travel over the internet through EMQX MQTT (TLS 8883). HTTP and WebSocket are not control channels. The embedded UI currently calls `/api/cmd` over HTTP and must migrate to MQTT over WSS 8084; until then it is a diagnostic UI. If the broker is unreachable, the rover stays stopped.

### Added

- Vite + Tailwind CSS 4 mobile-first control UI (hold-to-drive D-pad, speed slider, live telemetry, latency readout).
- `tools/build_web.py`: PlatformIO pre-build script that runs `pnpm build` and `svelteesp32 -e psychic`, producing `include/svelteesp32.h` with gzip and ETag enabled. Skips when the header is newer than the frontend sources.
- PsychicHttpServer 3.1.2 serving the embedded UI plus `GET /api/status` and `POST /api/cmd`.
- PsychicMqttClient 0.2.4 over `mqtts://…:8883` to EMQX Serverless, with the supplied `emqxsl-ca.crt` embedded as `src/emqx_ca.h`. Topics `echo/cmd`, `echo/state` (retained), `echo/availability` (retained LWT).
- L298N motor control on `IN1=27, IN2=26, IN3=25, IN4=33, ENA=14, ENB=12`, LEDC PWM at 20 kHz, 25 %/15 ms ramp.
- Non-blocking `loop()`: `millis()`-gated ramping, WiFi retry, MQTT telemetry and a 1200 ms hold-to-drive safety stop.
- Setup AP fallback (`echo-setup` / `echo-setup`) when `src/secrets.h` is absent, so the UI is reachable on real hardware without credentials.
- `src/echo_core.h` pure control logic with host unit tests (`pio test -e native`).
- `tools/bench.py` latency evaluation for HTTP and MQTT round trips.

### Fixed during bring-up on hardware

- `TG1WDT_SYS_RESET` boot loop caused by a year-long loop period: `loopHz` mixed a `millis()` timestamp with a `micros()` one. Now uses a smoothed `micros()` period.
- Hang in the first loop iteration from calling `WiFi.mode()` at runtime; WiFi mode is now fixed in `setup()`.
- Server never starting when WiFi was not yet connected: `PsychicHttpServer::begin()` refuses to run without a netif, so it is now started lazily from `loop()`.
- Duplicate `SVELTEESP32_onFileServed` symbol: the generated header defines the weak hook inline, so the firmware no longer overrides it.
- MQTT client re-registering its event handlers every loop iteration; it now starts once and relies on auto-reconnect.
- `safetyStop()` republishing state on every pass after a timeout; it now acts only while a nonzero target remains.
- Frontend build failing with `exit 127` under pnpm 12: the implicit install before `pnpm build` was rejected by the new supply-chain release-age gate and by `ERR_PNPM_IGNORED_BUILDS` for esbuild. pnpm 12 ignores `.npmrc`, so the settings now live in `web/pnpm-workspace.yaml` (`minimumReleaseAge: 0`, `allowBuilds: {esbuild: true}`).
- Non-deterministic `.css` bundle size: Tailwind's scan scope is now pinned in `web/src/style.css` with `source(none)` and explicit `@source` lines.
- LAN latency of about 1 s per request: WiFi modem sleep was on by default. `WiFi.setSleep(false)` in STA mode drops ping from 247 ms to 6.7 ms and `POST /api/cmd` p50 from 1035 ms to 38.7 ms.
- MQTT state arriving about 435 ms after the command it answered: `PsychicMqttClient::publish()` defaults to `async=true`, which queues through the outbox. Passing `async=false` brings `echo/cmd` → `echo/state` p50 from 2824 ms to 72.3 ms.

### Measured on hardware

DOIT ESP32 DevKit V1, LAN (host and device on the same AP, RSSI about −73 dBm), n=20: `POST /api/cmd` p50 38.7 ms / p95 45.9 ms, server-side handling ~1.0–1.3 ms, MQTT broker-only RTT p50 18.8 ms, `echo/cmd` → `echo/state` p50 72.3 ms / p95 268.4 ms, device rx → state publish 4 ms, ~6 kHz loop rate with a 306 ms boot-only max gap, ~103 kB free heap, 1,137,407 B firmware (36.2 % of the 3 MB app partition). The embedded UI is 6,505 B gzipped. Before the two latency fixes the same setup measured 1035 ms HTTP p50 and 2824 ms MQTT p50.
