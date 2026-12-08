# AGENTS.md

Working notes for coding agents in this repository. `README.md` is the human-facing overview;
implementation detail, invariants and interface tables live here. Keep the split that way.

## Absolute rules

- Do only what the user asked. No extra refactors, files, docs, renames or "improvements".
- Move fast. One build, one test, one flash attempt. Do not loop retries or re-diagnose the same failure.
- Be the smart lazy person: take the shortest path that satisfies the request. Ask only when truly blocked.

## What this is

ESP32 Arduino firmware (`src/main.cpp`) that serves a Vite + Tailwind frontend from flash and accepts
control over MQTT. The frontend is embedded as a generated C++ header, so firmware and UI ship as one
`.bin`. Competition target: Firebase `missions/team07.json`, team id `team07` ("Echo").

## Map

| Path | Contents |
| --- | --- |
| `src/main.cpp` | the whole firmware: HTTP routes, MQTT wiring, motors, servos, sensors, SD log, alert worker |
| `src/echo_core.h` | pure control logic (mixing, turn gain, ramp, clamp, brake target). Shared with the host test; must stay free of Arduino headers |
| `src/emqx_ca.h` | EMQX root CA as a C string, generated from `emqxsl-ca.crt` |
| `src/secrets.h.example` | template for the git-ignored `src/secrets.h` |
| `web/src/main.ts` | the entire dashboard: MQTT client, Drive / Setup / Log pages, dialogs, Firebase fallback |
| `web/index.html` | markup and element ids (ids use hyphens: `fb-test`, `cfg-autoreport`) |
| `web/src/style.css` | flat dark theme, Inter / JetBrains Mono, Tailwind 4 `@theme` |
| `web/vite.config.ts` | broker settings injected at build time (see Credentials) |
| `tools/build_web.py` | PlatformIO pre-script: `pnpm build` → `svelteesp32` → `include/svelteesp32.h` |
| `tools/bench.py` | HTTP + MQTT latency bench |
| `test/test_core.cpp` | host unit tests for `src/echo_core.h` |
| `include/`, `web/dist/` | generated and git-ignored; never hand-edit |

## Commands

| Task | Command |
| --- | --- |
| Build + flash (also builds the UI) | `pio run -t upload` |
| Build only | `pio run` |
| Host unit tests | `pio test -e native` |
| Frontend dev server | `cd web && pnpm dev` |
| Frontend build only | `cd web && pnpm build` |
| Latency evaluation | `python3 tools/bench.py --host <ip>` |
| Serial log | `pio device monitor -b 115200` (`pio device monitor` is broken on this host; use `stty -F /dev/ttyUSB0 115200 raw -echo; timeout N cat /dev/ttyUSB0`) |

Use `pnpm` in `web/`. pnpm 12 reads its settings from `web/pnpm-workspace.yaml`; `web/.npmrc` is ignored
by that version. The lockfile pins exact versions, so `minimumReleaseAge: 0` only relaxes the default age
gate. `allowBuilds: {esbuild: true}` is required because esbuild's postinstall unpacks its platform
binary, and installs fail with `ERR_PNPM_IGNORED_BUILDS` without it.

## Build pipeline

`extra_scripts = pre:tools/build_web.py` runs before compilation. It skips when `include/svelteesp32.h`
is newer than every watched file under `web/` (`index.html`, `package.json`, `pnpm-lock.yaml`,
`pnpm-workspace.yaml`, `vite.config.ts`, `src/`), otherwise it runs `pnpm install` (only if
`node_modules` is missing), `pnpm build`, then `svelteesp32 -e psychic` into `include/`.
`include/svelteesp32.h` and `web/dist/` are generated and git-ignored — never hand-edit them.

## Rule 1 — control path

All motion commands travel over the internet to the MQTT broker. The rover is controllable only while
its MQTT session to EMQX (`mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883`) is up.

- MQTT is the control protocol: publish `echo/cmd`, subscribe `echo/state`, `echo/telemetry`,
  `echo/config`, `echo/wifi`, `echo/log` and `echo/availability`. Threshold notices go out on
  `echo/alert`.
- HTTP and WebSocket are not control channels. `POST /api/cmd` is a bring-up diagnostic and is slated
  for removal. Do not add a LAN-only control fallback.
- A browser dashboard (embedded or Vercel-hosted) reaches the broker with MQTT over WSS on port `8084`.
  That is still MQTT; WSS only substitutes for raw TCP in the browser. Do not implement a custom
  WebSocket or HTTP command channel.
- When the internet or the broker is down, the rover must stay stopped. The 1200 ms command timeout
  zeroes the motors; keep that behaviour.
- The setup AP (`echo-setup`) exists to collect WiFi credentials only. In AP mode the Drive controls
  are hidden and there is no command channel over it. The WiFi manager may move the device between
  networks with `WiFi.begin()`; it must not add a control path.

## Invariants

### Loop and tasks

- `loop()` must stay non-blocking. No `delay()`, no `while` waits, no synchronous network calls. Gate
  work with `millis()` and keep each pass short. Existing budgets: ramp tick 50 ms, command timeout
  1200 ms, state publish on change plus a 5 s heartbeat, WiFi retry 5 s.
- Blocking I/O — SD appends and the TLS `PATCH` — runs in the `echo-worker` FreeRTOS task. `loop()` only
  enqueues onto the 8-slot queue; dropping a job when it is full is intended, and the drop count is
  published in `echo/telemetry` as `drops`.
- Shared state between the HTTP task, the MQTT task and `loop()` is guarded by `sharedMux`
  (`portENTER_CRITICAL`). Keep critical sections free of I/O and logging.
- WiFi scan state (`scanRunning`, `scanReady`, `scanFailed`, `scanDeadlineMs`) belongs to `loop()`;
  other tasks only call `requestWifiScan()`. A sweep started from an HTTP or MQTT task races the poll
  that reads it, and `WIFI_SCAN_RUNNING` is `-1` while `WIFI_SCAN_FAILED` is `-2`, so a naive
  `!= WIFI_SCAN_RUNNING` test reports a failure as a result.

### WiFi

- WiFi mode is chosen once in `setup()`. Changing STA/AP mode at runtime blocks the loop task and
  triggers `TG1WDT_SYS_RESET`.
- `WiFi.setSleep(false)` in STA mode is required. Modem sleep added 100–500 ms to every packet; with it
  on, LAN HTTP p50 was about 1 s.
- The setup AP rises only when the station never connects within ~10 s of boot. In AP mode, an empty
  `apPass` is the open-AP setting and is kept on purpose.
- A station drop retries every 5 s (skipped while a sweep runs) and reboots into the boot path after
  `staRebootSec` (default 90 s, `0` disables it), unless a phone is still on the setup AP.

### MQTT

- MQTT `publish()` calls pass `async=false`. The library default (`async=true`) enqueues to the outbox
  and delayed state delivery by about 435 ms on this stack.
- `attachMqtt()` starts the client exactly once; the library auto-reconnects. Calling `connect()`
  repeatedly re-registers event handlers.
- `echo/config` is retained. Anything that changes the stored tuning — a factory reset above all — must
  republish the new values with `retain=true`, or the broker hands the old tuning back on the next
  connect.
- The UI re-sends a held throttle/steer every `keepaliveMs`; a message with only `arm`/`grip` must leave
  the motors untouched.

### Motors and servos

- Pin map is fixed. Motors: `IN1=27, IN2=26, IN3=25, IN4=33, ENA=14, ENB=12`. I2C: `SDA=21, SCL=22`
  (MLX90614 `0x5A`, DS3231 `0x68`, shared bus). microSD: `SCK=18, MISO=19, MOSI=23, CS=5`. Servos: ARM
  `16`, GRIP `17`.
- Servo PWM uses the core LEDC at 50 Hz / 16-bit on its own timer; the motors stay at 20 kHz / 8-bit.
  Confirm the two frequencies coexist on hardware before trusting the servo output.
- Servo pulse endpoints are per joint and trimmable (`armMinUs`/`armMaxUs`, `gripMinUs`/`gripMaxUs`).
  GRIP spreads 0–70° over ~800 μs (11.4 μs/degree); stretching it over the full 2500 μs span drives the
  claw past its mechanical stop well before 70° and strips the gear. `gripMaxDeg` (default 30) is the
  operating ceiling, 70 stays the hard lock in `clampGrip`.
- ARM travels 0 (down) to 180 (up); GRIP travels 0 (open) to 70 (closed) and 70 is the mechanical stop.
  Both ranges are locked by `clampArm`/`clampGrip` and each joint maps its own range across the 500–2500
  µs span. `servoStep` is the dashboard's per-tick step in degrees; the UI steps, the device only clamps.
- Pin the L298N enable jumpers off; the ESP32 drives `ENA`/`ENB`. Power the MG995s from an external
  5–6 V supply with a common ground, never from the board's 5 V pin.

### Tuning

- Every value worth changing during a test lives in `struct Tuning`: declared in one place, bounded in
  `clampTuning`, persisted with `tuningSave`, echoed by `tuningToJson` and exposed in the Setup panel.
  Add new knobs there rather than as loose fields in `Shared`.
- `autoReport` gates the arm-bucket joint `PATCH` and defaults to `false`: the panitia Firebase node
  takes the hotspot column alone. Turning it on makes the device write its own extra keys again.

### Sensors and storage

- Sensor and SD failures are non-fatal: set `i2cOk`/`sdOk` false and keep driving. Never block the loop
  waiting for a card or a sensor.
- Sampling runs every `telemetryMs` (default 2 s); SD rows every `logMs` (default 1 s) into the current
  boot's `logDDMMYYYYNN.csv`. A failing sensor writes an empty column, not a zero.

### UI

- The UI uses its own dialogs only: `toast()` for non-blocking confirmations, `confirmDialog()` for
  blocking yes/no. Never `alert`, `confirm` or `prompt`.

## Hardware

| L298N | ESP32 GPIO | Notes |
| --- | --- | --- |
| IN1 / IN2 | 27 / 26 | left motor direction |
| IN3 / IN4 | 25 / 33 | right motor direction |
| ENA / ENB | 14 / 12 | left / right speed, LEDC 20 kHz, 8 bit |
| GND | GND | common ground with the ESP32 |

| Device | Signal | GPIO | Notes |
| --- | --- | --- | --- |
| MLX90614 | I2C | 21 / 22 | object + ambient temperature, `0x5A` |
| DS3231 RTC | I2C | 21 / 22 | clock, `0x68`, same bus |
| microSD | SPI | 18 / 19 / 23 / 5 | VSPI defaults, card on 3V3 |
| MG995 ARM | PWM | 16 | 0 = down, 180 = up |
| MG995 GRIP | PWM | 17 | 0 = open, 70 = closed (mechanical stop) |

## Tuning keys

All keys travel as JSON on `echo/config` and appear in `echo/state`, `echo/telemetry` and `/api/status`.
Defaults and the clamp in `clampTuning` are the source of truth; this table mirrors them.

| Key | Default | Range | Meaning |
| --- | --- | --- | --- |
| `thresholdC` | 45 | — | object temperature that raises the alert (°C) |
| `telemetryMs` | 2000 | ≥250 | telemetry publish interval |
| `logMs` | 1000 | ≥250 | SD row interval |
| `logEnabled` | true | bool | SD logging; off means drive without touching the card |
| `turnPct` | 60 | ±300 | inner-wheel gain; 0 pivots, 100 straight, negative counter-rotates |
| `rampStepPwm` | 5 | 1–255 | PWM counts per ramp tick, 8-bit scale |
| `rampMs` | 50 | 5–200 | ms between ramp ticks |
| `brakePct` | 60 | 0–100 | counter-drive strength relative to the speed at release |
| `brakeMs` | 90 | 0–500 | length of the counter-drive pulse (0 disables) |
| `coastMs` | 150 | 0–800 | glide kept after release, before the brake fires |
| `armStepDeg` / `gripStepDeg` | 5 | 1–90 | degrees per hold tick |
| `jointTickMs` | 50 | 10–500 | hold repeat interval for both pads |
| `armInterpMs` / `gripInterpMs` | 20 | 0–200 | ms per degree; 0 lands the whole step at once |
| `keepaliveMs` | 200 | 50–1000 | how often a held throttle/steer is re-sent |
| `cmdTimeoutMs` | 1200 | 400–5000 | fail-safe stop when commands stop arriving |
| `gripMaxDeg` | 30 | 1–70 | GRIP operating ceiling (70 stays the hard lock) |
| `armMinUs` / `armMaxUs` | 500 / 2500 | 300–1500 / 1500–2700 | pulse at ARM 0° / 180° |
| `gripMinUs` / `gripMaxUs` | 500 / 1300 | 300–1500 / 800–2700 | pulse at GRIP 0° / 70° |
| `alertEnabled` | true | bool | threshold notices and uploads |
| `alertCooldownMs` | 30000 | ≤600000 | minimum gap between two alerts |
| `autoReport` | false | bool | arm-bucket joint `PATCH`; off keeps the node to the hotspot column |
| `alertUrl` | `missions/team07.json` on `garudaoperationiot-default-rtdb` | ≤159 chars | upload target |
| `staRebootSec` | 90 | 0–3600 | restart after this long without a station (0 = never) |
| `apSsid` / `apPass` | `echo-setup` / empty | 31 / 63 chars | setup AP name and password (empty = open) |
| `motorHz` / `motorBits` / `motorDutyPct` | 20000 / 8 / 100 | 1000–40000 / 8–14 / 1–100 | H-bridge PWM |
| `servoHz` | 50 | 50–400 | servo timer frequency |

## MQTT interface

EMQX Serverless, `mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883`, TLS validated against the CA in
`src/emqx_ca.h`. Username `echo-team`. Port `8084` is the MQTT-over-WSS endpoint the browser uses.

| Topic | Direction | Payload |
| --- | --- | --- |
| `echo/cmd` | subscribe, QoS 1 | `{"move":"fwd\|back\|left\|right\|stop","speed":0-100}` or analog `{"throttle":-100..100,"steer":-100..100}`; `"brake":true` stops without the glide. `"arm":0-180` / `"grip":0-gripMaxDeg` move the joints and leave the motors untouched. `"wifiScan":true` starts a sweep. `"logList":true`, `"logRead":"<file>","offset":N`, `"logDelete":"<file>"` drive the SD log tab. `"fbTest":true` posts one hotspot body. `"probe":true` returns an `echo/probe` metrics message |
| `echo/state` | publish, retained | attitude of the rover: motor outputs plus `coasting`/`braking`, `arm`/`grip` with `armPulse`/`gripPulse`, the network block, the whole tuning table, and the last Firebase result (`fbCode`, `fbMsg`, `fbBody`, `fbKind`, `fbVerdict`, `fbSent`, `fbOk`, `fbAgeMs`). Also served at `/api/status` |
| `echo/telemetry` | publish, QoS 0 | `{tObj,tAmb,rtc,rtcOk,i2cOk,sdOk,logLines,alert,arm,grip,armPulse,gripPulse,heap,rssi,drops}` plus the tuning table, every `telemetryMs` |
| `echo/config` | subscribe, QoS 1, retained | the tuning table saved to NVS, plus `{reboot:true}`, `{reset:true}`, `{wifiSsid,wifiPass}` and `{epoch}`. WiFi credentials are applied and stored but never echoed or retained |
| `echo/wifi` | publish, retained | last sweep: `{apMode,staUp,staSsid,apSsid,ip,rssi,scanning,scanFailed,networks[{ssid,rssi,secure}]}` |
| `echo/log` | publish, QoS 0 | SD log answers: `{type:"list",sdOk,current,lines,files[{name,size}]}`, `{type:"chunk",file,offset,next,size,eof,data}` (1 kB per message, ask again with `next`), `{type:"deleted",file,ok}` |
| `echo/alert` | publish, QoS 1 | `{device,temperature,ambient,threshold,rtc,uptimeMs}` once per upward crossing, plus the hotspot `PATCH` |
| `echo/availability` | publish, retained, LWT | `online` / `offline` |
| `echo/probe` | publish, non-retained | `{cmdCount,rxUs,parseUs,applyUs,loopWaitUs,statusUs,pubUs,pubRet,loopGapUs,heap,rssi}`, one per matched probe command |

## HTTP API

| Method | Path | Purpose |
| --- | --- | --- |
| `GET` | `/api/status` | the `echo/state` document: uptime, RSSI, IP, mDNS name, MQTT state, heap, loop rate, max loop gap, command count, motor outputs, `apMode`/`staSsid`/`apIp`, joint pulses, full tuning |
| `POST` | `/api/cmd` | diagnostic only, never a control path (rule 1) |
| `GET` `POST` | `/api/wifi/scan` | `GET` returns the cached sweep and starts one if there is none; `POST` always starts a fresh one. The result arrives on `echo/wifi` |
| `GET` | `/api/wifi/status` | `apMode`, `staUp`, `staSsid`, `apSsid`, `ip`, `rssi`, `scanning`, `scanFailed`, `networks[{ssid,rssi,secure}]` |
| `POST` | `/api/wifi` | `{ssid,pass}` save to NVS and re-join; an empty `ssid` clears the stored pair |
| `POST` | `/api/reboot` | restart after the reply; needs `{"confirm":true}` |
| `POST` | `/api/reset` | factory reset (clear NVS, defaults, republish the retained config) then restart; needs `{"confirm":true}` |
| `GET` | `/` and `/assets/*` | embedded UI, gzip + `ETag` |

`POST` to a static asset path returns `405`; unknown paths fall through to `index.html`.

### mDNS

The device answers to `echo.local` (`ESPmDNS`, instance `ECHO Rover`, `_http._tcp` on port 80). The
responder is started once from `loop()` right after the HTTP server begins — `PsychicHttpServer::begin()`
fails until a netif is up, which is why the server starts from `loop()` via `startServerOnce()` rather
than from `setup()`. `mdnsStarted` resets when `MDNS.begin()` fails so the next pass retries. `.local`
resolution needs an mDNS client on the querying machine (Avahi, macOS/iOS, Android 12+; Windows needs
Bonjour); otherwise use the IP from `/api/status`.

## Network management

Credentials live in NVS under `ssid`/`pass` and fall back to `secrets.h`; both are editable from the
WiFi manager without reflashing. Three ways in, all ending in `WiFi.begin()` with no mode change:

- **Drive page popup.** The "Jaringan" button opens the manager: scan list with RSSI, password field,
  REBOOT / RESET, each behind a blocking confirm.
- **MQTT, from anywhere.** `echo/cmd {"wifiScan":true}` sweeps and answers on `echo/wifi`;
  `echo/config {"wifiSsid":…,"wifiPass":…}` moves the rover to another network.
- **Setup AP.** Raised at boot when the station never connects, serving the manager at
  `http://192.168.4.1/` with the Drive controls hidden.

Saved networks are joined by SSID alone (up to 6 remembered); a password is looked up on the device and
never leaves it. A sweep is asynchronous: `requestWifiScan()` only raises a flag, `loop()` starts and
polls it, and the UI is told `scanFailed` when the driver gives no result within 12 s.

## Threshold alert and the Firebase hotspot column

- Trigger: object temperature crossing `thresholdC` (default 45 °C) upward, with a 2 °C hysteresis and
  `alertCooldownMs` between alerts. `alertEnabled:false` suppresses the notice and the upload.
- On a crossing the device publishes `echo/alert` and `PATCH`es the body from `buildAlertBody` to
  `alertUrl`. That body is exactly `{"hotspot":true}` — the panitia node is column-locked, `PATCH`
  merges, and any extra key is what earns a 401 or stores junk.
- `autoReport` (default false) also gates the arm-bucket joint `PATCH`; leave it off unless the
  organiser asks for the joint record.
- The upload is skipped when free heap is below `ALERT_MIN_FREE_HEAP` (70000 B). Each TLS session pins
  two 16,384 B mbedTLS record buffers, so a second handshake beside a live MQTT session fails with
  "X509 - Allocation of memory failed" — refusing immediately keeps the worker responsive.
- The upload uses `WiFiClientSecure::setInsecure()` because that endpoint's chain rotates. Do not copy
  that pattern for anything carrying credentials.
- The dashboard is the fallback: when the device reports no 2xx for the event, or a 2xx whose `fbBody`
  carries no `hotspot` key, the browser sends `{"hotspot":true}` itself from the broker's retained
  state. The test button (`fb-test`) publishes the same body and can set the value to `true` or `false`.
- The device's own result is surfaced verbatim in `echo/state` (`fbCode`, `fbMsg`, `fbBody`, `fbKind`) and
  shown in the Setup panel, so "Permission denied" is visible rather than guessed.

## Latency baseline

Measured 2026-11-22 on a DOIT ESP32 DevKit V1 sharing a 2.4 GHz AP with the host. Control path p50 is
**44 ms** end-to-end (TCP publisher ↔ device), p95 **~180–240 ms**. Host↔broker TCP RTT alone: p50 7 ms,
p95 100 ms; the MQTT PUBACK adds ~1 ms.

Device internal, from `echo/probe` metrics published alongside the state:

| Phase | p50 | p95 | Notes |
| --- | --- | --- | --- |
| JSON parse (`deserializeJson`) | 0.50 ms | 0.58 ms | ~30 B payload |
| Apply (mixMove + clamp + motor set) | 0.23 ms | 0.40 ms | |
| Loop pickup (apply → next `publishState`) | 3.9 ms | 5.4 ms | MQTT task priority 5 pre-empting the loop task at 1; structural |
| Build state JSON | 2.40 ms | 2.79 ms | calls `WiFi.RSSI()`, `heap_caps_get_free_size()` |
| TLS write (`publish`, async=false) | 2.00 ms | 4.30 ms | synchronous into lwIP/TLS |
| **Device total** | **~9 ms** | **17 ms** | far below the 1200 ms safety timeout |

Network remainder:

| Path | p50 | p95 |
| --- | --- | --- |
| Host↔broker (TCP) | 6 ms | 70–85 ms |
| Device↔broker (WiFi, channel 1, RSSI −66…−70) | ~23 ms | 70–170 ms |
| Full cmd→state | 44 ms | 180–240 ms |

MQTT-over-WSS (the browser transport, port `8084`): connect ~265 ms vs ~30 ms on TCP, per-message echo
p50 25 ms vs 7 ms. A browser command therefore carries ~18 ms p50 extra. Payload size (8 B … 4096 B) made
no consistent difference, and QoS 0 vs QoS 1 did not change steady state delivery.

Next steps that are worth trying: move the AP to channel 6 (channel 1 had three co-channel neighbours),
improve RSSI (move closer or add an antenna), keep `WiFi.setSleep(false)` and `async=false`, compact the
state JSON if CPU or flash gets tight, and drop the `echo/probe` topic from production builds.

Other measured values: flash **1 410 779 B** (44.8 % of the 3 MB app partition) as of 0.2.3, static RAM
**52 756 B**, ~50 kB heap free at runtime, `loopHz` 4–6 kHz idle, max loop gap 20 ms over a 45 s run,
embedded UI ~123 kB gzipped (dominated by the MQTT-over-WSS client), state payload 219–223 B.

## Verifying changes

1. `pio test -e native` for control-logic changes.
2. `pio run` for firmware changes; expect flash ~1.4 MB (45 % of the 3 MB app partition).
3. On hardware, `curl /api/status` and check `loopHz` and `loopMaxGapMs` stay sane. Verify control
   through MQTT (`echo/cmd` → `echo/state`) and that a command still expires to `stop`. A release with
   `brake` must show `braking:true` and wheel values whose sign is opposite the motion, then `0`. Check
   `echo/telemetry` for plausible temperatures, an RTC string, `sdOk`, and that `echo/probe` gaps do not
   grow while the SD worker is busy. The HTTP `/api/cmd` row is a diagnostic only. Trigger
   `echo/cmd {"wifiScan":true}` and confirm `echo/wifi` arrives with a network list and `scanFailed:false`;
   send `echo/config {"reset":true}` and confirm the device returns with a small `uptimeMs` and default
   tuning, with the retained config overwritten.
4. When benchmarking latency, use a **single-threaded** MQTT client (call `c.loop()` directly instead of
   `c.loop_start()`). A threaded paho client delays callbacks and inflates measured RTTs by ~90 ms p50
   and ~1 s p95 on this stack. Report only sync measurements.

`echo/probe` is the diagnostics path: set `"probe":true` in a command and the device publishes
microsecond timestamps for every phase of that command's pipeline. Use it to tell a device-side
regression (parse / apply / build / TLS) from the network leg. Remove the instrumentation from
production builds with `#ifdef ECHO_PROBE` once satisfied.

Report measured numbers from tool output. Do not claim a fix without a build, test, or device result
behind it.

## Credentials and repository hygiene

- `src/secrets.h` holds the WiFi and MQTT credentials and is git-ignored; `src/secrets.h.example` is the
  template. Never commit real credentials, and never print the MQTT password to serial or a log.
- The dashboard needs the broker password at runtime (the browser connects to EMQX directly), so
  `web/vite.config.ts` injects it at build time from `ECHO_MQTT_*` in the environment, falling back to the
  git-ignored `src/secrets.h`. No credential may be written into tracked source: the deployed bundle
  carries it either way, and a copy in git is a second leak with no upside.
- `web/` builds on Vercel with `ECHO_MQTT_BROKER`, `ECHO_MQTT_USER` and `ECHO_MQTT_PASS` set in the
  project's environment. A missing password builds a dashboard that cannot log in; vite warns on it.
- `.gitignore` also covers `.env*`, `experiments/` and reference sketches. `experiments/` holds firmware
  dumps and bench scripts that embed credentials — never `git add -A` without checking what it picks up.
- The repo ships the firmware, the UI and their tools only. Keep it that way.

## Scope rules

This project directory is read-write. Paths outside it are read-only: inspect and copy from them, never
modify them.

## Docs

- `README.md` — human entry point: what it is, quick start, how to drive. Keep it short.
- `AGENTS.md` — this file: rules, invariants, interfaces, measured numbers.
- `CHANGELOG.md` — what changed per release. Add an entry when behaviour changes.
- `DESIGN.md` listed a "DoodlePad" crayon design system that the flat dark UI never used; it was deleted.
  The look lives in `web/src/style.css`. Do not reintroduce a design-system doc unless the UI adopts one.
