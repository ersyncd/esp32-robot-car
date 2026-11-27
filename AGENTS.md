# AGENTS.md

Guidance for agents working in this repository.

## Absolute rules

- Do only what the user asked. No extra refactors, files, docs, renames or "improvements".
- Move fast. One build, one test, one flash attempt. Do not loop retries or re-diagnose the same failure.
- Be the smart lazy person: take the shortest path that satisfies the request. Ask only when truly blocked.

## What this is

ESP32 Arduino firmware (`src/main.cpp`) that serves a Vite + Tailwind frontend from flash and accepts control over MQTT. The frontend is embedded as a generated C++ header, so firmware and UI ship as one `.bin`.

## Rule 1 — control path

All motion commands travel over the internet to the MQTT broker. The rover is controllable only while its MQTT session to EMQX (`mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883`) is up.

- MQTT is the control protocol: publish `echo/cmd`, subscribe `echo/state`, `echo/telemetry`, `echo/config` and `echo/availability`. Threshold alerts go out on `echo/alert`.
- HTTP and WebSocket are not control channels. `POST /api/cmd` is a bring-up diagnostic and is slated for removal. Do not add a LAN-only control fallback.
- A browser dashboard (embedded or Vercel-hosted) reaches the broker with MQTT over WSS on port `8084`. That is still MQTT; WSS only substitutes for raw TCP in the browser. Do not implement a custom WebSocket or HTTP command channel.
- When the internet or the broker is down, the rover must stay stopped. The 1200 ms command timeout zeroes the motors; keep that behaviour.
- The embedded UI (`web/src/main.ts`) uses MQTT over WSS `8084`. Evaluate control latency from the MQTT bench row, never from the HTTP row.
- The setup AP (`echo-setup`) exists to collect WiFi credentials only. In AP mode the Drive controls are hidden and there is no command channel over it. The WiFi manager may move the device between networks with `WiFi.begin()`; it must not add a control path.

## Commands

| Task | Command |
| --- | --- |
| Build + flash (also builds the UI) | `pio run -t upload` |
| Build only | `pio run` |
| Host unit tests | `pio test -e native` |
| Frontend dev server | `cd web && pnpm dev` |
| Frontend build only | `cd web && pnpm build` |
| Latency evaluation | `python3 tools/bench.py --host <ip>` |
| Serial log | `pio device monitor -b 115200` |

Use `pnpm` in `web/`. pnpm 12 reads its settings from `web/pnpm-workspace.yaml`; `web/.npmrc` is ignored by that version. The lockfile pins exact versions, so `minimumReleaseAge: 0` only relaxes the default age gate. `allowBuilds: {esbuild: true}` is required because esbuild's postinstall unpacks its platform binary, and installs fail with `ERR_PNPM_IGNORED_BUILDS` without it.

## Build pipeline

`extra_scripts = pre:tools/build_web.py` runs before compilation. It skips when `include/svelteesp32.h` is newer than every watched file under `web/` (`index.html`, `package.json`, `pnpm-lock.yaml`, `pnpm-workspace.yaml`, `vite.config.ts`, `src/`), otherwise it runs `pnpm install` (only if `node_modules` is missing), `pnpm build`, then `svelteesp32 -e psychic` into `include/`. `include/svelteesp32.h` and `web/dist/` are generated and git-ignored — never hand-edit them.

## Invariants

- `loop()` must stay non-blocking. No `delay()`, no `while` waits, no synchronous network calls. Gate work with `millis()` and keep each pass short. Existing budgets: ramp 15 ms, command timeout 1200 ms, state publish 1200 ms min / 5 s heartbeat, WiFi retry 5 s.
- `WiFi.setSleep(false)` in STA mode is required. Modem sleep added 100–500 ms to every packet; with it on, LAN HTTP p50 was about 1 s.
- MQTT `publish()` calls pass `async=false`. The library default (`async=true`) enqueues to the outbox and delayed state delivery by about 435 ms on this stack.
- WiFi mode is chosen once in `setup()`. Changing STA/AP mode at runtime blocks the loop task and triggers `TG1WDT_SYS_RESET`.
- `PsychicHttpServer::begin()` fails until a netif is up, so the server is started from `loop()` via `startServerOnce()`. Keep that ordering.
- `attachMqtt()` starts the client exactly once; the library auto-reconnects. Calling `connect()` repeatedly re-registers event handlers.
- Shared state between the HTTP task, the MQTT task and `loop()` is guarded by `sharedMux` (`portENTER_CRITICAL`). Keep critical sections free of I/O and logging.
- The generated header defines a weak `SVELTEESP32_onFileServed` in the same translation unit, so defining it again in `main.cpp` is a duplicate-symbol error.
- Pin map is fixed. Motors: `IN1=27, IN2=26, IN3=25, IN4=33, ENA=14, ENB=12`. I2C: `SDA=21, SCL=22` (MLX90614 `0x5A`, DS3231 `0x68`, shared bus). microSD: `SCK=18, MISO=19, MOSI=23, CS=5`. Servos: ARM `16`, GRIP `17`.
- Blocking I/O — SD appends and the TLS `PATCH` — runs in the `echo-worker` FreeRTOS task. `loop()` only enqueues onto the 8-slot queue; dropping a job when it is full is intended, and the drop count is published in `echo/telemetry`.
- Servo PWM uses the core LEDC at 50 Hz / 16-bit on its own timer; the motors stay at 20 kHz. Confirm the two frequencies coexist on hardware before trusting the servo output.
- Servo pulse endpoints are per joint and trimmable (`armMinUs`/`armMaxUs`, `gripMinUs`/`gripMaxUs`). GRIP spreads 0–70° over ~800 μs (11.4 μs/degree); stretching it over the full 2500 μs span drives the claw past its mechanical stop well before 70° and strips the gear. `gripMaxDeg` (default 30) is the operating ceiling, 70 stays the hard lock in `clampGrip`.
- Every value worth changing during a test lives in `struct Tuning`: declared in one place, bounded in `clampTuning`, persisted with `tuningSave`, echoed by `tuningToJson` and exposed in the Setup panel. Add new knobs there rather than as loose fields in `Shared`.
- WiFi scan state (`scanRunning`, `scanReady`, `scanFailed`, `scanDeadlineMs`) belongs to `loop()`; other tasks only call `requestWifiScan()`. A sweep started from an HTTP or MQTT task races the poll that reads it, and `WIFI_SCAN_RUNNING` is `-1` while `WIFI_SCAN_FAILED` is `-2`, so a naive `!= WIFI_SCAN_RUNNING` test reports a failure as a result.
- `echo/config` is retained. Anything that changes the stored tuning — a factory reset above all — must republish the new values with `retain=true`, or the broker hands the old tuning back on the next connect.
- The UI uses its own dialogs only: `toast()` for non-blocking confirmations, `confirmDialog()` for blocking yes/no. Never `alert`, `confirm` or `prompt`.
- ARM travels 0 (down) to 180 (up); GRIP travels 0 (open) to 70 (closed) and 70 is the mechanical stop. Both ranges are locked by `clampArm`/`clampGrip` and each joint maps its own range across the full 500-2500 us span. `servoStep` is the dashboard's per-tick step in degrees; the UI steps, the device only clamps.
- Sensor and SD failures are non-fatal: set `i2cOk`/`sdOk` false and keep driving. Never block the loop waiting for a card or a sensor.
- The threshold upload uses `WiFiClientSecure::setInsecure()` because the Firebase chain rotates. Do not copy that pattern for anything carrying credentials.
- `src/echo_core.h` must stay free of Arduino headers so the native test can compile it.

## Credentials

`src/secrets.h` is git-ignored; `src/secrets.h.example` is the template. Do not commit real WiFi or MQTT credentials, and do not print the MQTT password to serial.

## Scope rules

This project directory is read-write. Paths outside it are read-only: inspect and copy from them, never modify them.

## Verifying changes

1. `pio test -e native` for control-logic changes.
2. `pio run` for firmware changes; expect flash ~1.38 MB / 44 % of 3 MB.
3. On hardware, `curl /api/status` and check `loopHz` and `loopMaxGapMs` stay sane. Verify control through MQTT (`echo/cmd` → `echo/state`) and that a command still expires to `stop`. A release with `brake` must show `braking:true` and wheel values whose sign is opposite the motion, then `0`. Check `echo/telemetry` for plausible temperatures, an RTC string, `sdOk`, and that `echo/probe` gaps do not grow while the SD worker is busy. The HTTP `/api/cmd` row is a diagnostic only. Trigger `echo/cmd {"wifiScan":true}` and confirm `echo/wifi` arrives with a network list and `scanFailed:false`; send `echo/config {"reset":true}` and confirm the device returns with a small `uptimeMs` and default tuning, with the retained config overwritten.
4. When benchmarking latency, use a **single-threaded** MQTT client (call `c.loop()` directly instead of `c.loop_start()`). A threaded paho client delays callbacks and inflates measured RTTs by ~90 ms p50 and ~1 s p95 on this stack — we confirmed it several times and then switched to the sync pattern (`/tmp/mqtt_sync.py` / `/tmp/device_probe.py` used in this session). Report only sync measurements.

The device firmware includes an optional `echo/probe` diagnostics path (set `"probe":true` in the command). Each matching command causes the device to publish a small metrics message carrying microsecond timestamps for every phase of the command pipeline. Use it whenever you need to know whether a regression lives on the device (parse / apply / build / TLS) versus the network/WiFi leg. Remove the instrumentation from production builds with `#ifdef ECHO_PROBE` once you're satisfied.

Report measured numbers from tool output. Do not claim a fix without a build, test, or device result behind it.

## Latency baseline (see README for the full breakdown)

Control-path latency p50 is currently **44 ms** end-to-end (TCP publisher ↔ device), with a p95 of **~180–240 ms**. The device itself spends **~9 ms** (parse 0.5, apply 0.2, loop-pickup 3.9, JSON build 2.4, TLS write 2.0). The remaining ~35 ms is the device's 2.4 GHz link and the internet path to EMQX Singapore. Recommendations recorded in README include switching the AP to channel 6 and improving RSSI; those are infrastructure actions, not code changes.
