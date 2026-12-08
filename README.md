# Echo Rover

**An ESP32 rover whose control dashboard lives inside its own firmware.**

One `pio run -t upload` flashes the firmware *and* the web app: the Vite build is gzipped into a
generated header, so there is no filesystem partition and no second upload step. Motion commands travel
over MQTT to EMQX with TLS, and the rover stops by itself when commands stop arriving.

![ESP32](https://img.shields.io/badge/ESP32-DevKit%20V1-E7352C?logo=espressif&logoColor=white)
![PlatformIO](https://img.shields.io/badge/PlatformIO-Arduino-F5822B?logo=platformio&logoColor=white)
![MQTT](https://img.shields.io/badge/MQTT-EMQX%20Serverless-3C5280?logo=mqtt&logoColor=white)
![TypeScript](https://img.shields.io/badge/TypeScript-5-3178C6?logo=typescript&logoColor=white)
![Vite](https://img.shields.io/badge/Vite-7-646CFF?logo=vite&logoColor=white)
![Tailwind CSS](https://img.shields.io/badge/Tailwind-4-38BDF8?logo=tailwindcss&logoColor=white)

```mermaid
flowchart LR
  UI["Browser dashboard"] -->|"echo/cmd"| B["EMQX broker"]
  B -->|"state · telemetry · log"| UI
  B <-->|"echo/cmd · echo/state"| D["ESP32 rover"]
  D -->|"PWM"| M["L298N motors"]
  D -->|"PWM"| J["MG995 arm and grip"]
  D -->|"hotspot PATCH at 45 C"| F["Firebase node"]
```

MQTT is the only control path. HTTP and WebSocket carry no commands, so the rover is drivable only while
its broker session is up — and it fails safe when that session drops.

## Features

**Drive**

- Split throttle/steer hold pads, landscape-first cockpit with the deck where the thumbs land.
- 1200 ms fail-safe: the motors zero out when commands stop, whether the link drops or a phone dies.
- Real brake: a 150 ms glide, then a short counter-drive pulse into the direction of travel.
- Adjustable speed cap, turn gain and ramp; every live readout stays on the Drive page.

**Arm and grip**

- Two MG995 joints on round hold pads, per-joint step and interpolation speed.
- Trimmable pulse spans per joint, with GRIP clamped to its mechanical stop.

**Sensors and logging**

- MLX90614 object/ambient temperature and a DS3231 clock, sampled twice a second.
- ISO-8601 rows to microSD, one `logDDMMYYYYNN.csv` per boot, each row carrying the drive and joint state.
- A Log tab that lists the card and reads a file over MQTT in 1 kB chunks.

**Remote, safety and alerts**

- WiFi manager from the dashboard or over MQTT; an open setup AP when no network is reachable.
- mDNS `echo.local`, reboot and factory reset behind blocking confirmations.
- At the temperature threshold the device PATCHes `{"hotspot":true}` to the competition node, and the
  dashboard repeats that write if the device's own attempt does not land.
- `echo/probe` reports microsecond timings for every phase of a command when you need to find where the
  milliseconds went.

## Quick start

```bash
git clone git@github.com:ersyncd/esp32-robot-car.git
cd esp32-robot-car
cp src/secrets.h.example src/secrets.h    # WiFi + MQTT credentials
pio run -t upload                         # builds the UI, then flashes firmware and UI together
pio device monitor -b 115200              # boot log, WiFi and MQTT state
```

The pre-build script installs the frontend dependencies if they are missing, builds the UI and
regenerates `include/svelteesp32.h`. Without `src/secrets.h` the firmware still builds and boots into the
open `echo-setup` access point with the UI at `http://192.168.4.1/`, which is enough to look at the
interface on real hardware.

Working on the UI on its own:

```bash
cd web
pnpm install
pnpm dev        # hot reload; the dashboard talks to the broker directly, no proxy
pnpm build      # writes dist/, which the PlatformIO script embeds
```

## Driving it

| Action | How |
| --- | --- |
| Forward / back | hold the left pad up or down |
| Turn | push the right pad left or right; `turnPct` sets the inner-wheel gain |
| Stop | release. The rover glides for `coastMs`, then counter-drives for `brakeMs` |
| ARM / GRIP | hold the round pads; each tick adds `armStepDeg` / `gripStepDeg` |
| Speed cap | MAX SPEED on the Drive page |
| Everything else | the Setup panel writes the tuning table over `echo/config` |

The dashboard shows the phases of a stop as `coasting` and `braking`, so a brake can be watched instead
of guessed. A command that expires on the safety timeout skips both phases: with the link gone there is
no operator to see a reversal, so the target goes straight to zero.

## Dashboard and broker

| Where | URL | Transport |
| --- | --- | --- |
| On the rover | `http://<device-ip>/` or `http://echo.local/` | served from flash |
| Deployed | <https://echo-carbot.vercel.app/> | static build on Vercel |
| Broker | `mqtts://z16bf613.ala.asia-southeast1.emqxsl.com:8883` | MQTT over TLS for the device |
| Broker, browser | `wss://…:8084/mqtt` | the same MQTT, WSS instead of raw TCP |

Both dashboards speak MQTT directly to EMQX; the WebSocket port only replaces raw TCP inside a browser.
Broker settings are injected at build time from the environment, falling back to the git-ignored
`src/secrets.h` on a developer machine. No credential is stored in tracked source — see `AGENTS.md`.

## Repository layout

```
src/main.cpp        firmware: HTTP routes, MQTT wiring, motors, servos, sensors, SD log, alert worker
src/echo_core.h     pure control logic, shared with the host unit test
src/emqx_ca.h       EMQX root CA as a C string
web/                Vite + Tailwind dashboard (index.html, src/main.ts, src/style.css)
tools/build_web.py  PlatformIO pre-script: pnpm build to svelteesp32 header
tools/bench.py      HTTP and MQTT latency bench
test/test_core.cpp  host unit tests for src/echo_core.h
include/            generated svelteesp32.h (git-ignored)
```

## Testing

```bash
pio test -e native                                          # control logic on the host
python3 tools/bench.py --host <ip>                          # HTTP latency (LAN diagnostic)
ECHO_MQTT_PASSWORD=… python3 tools/bench.py --host <ip>     # MQTT round trip (the control path)
```

Control-path latency on our bench setup is p50 **44 ms** and p95 **~180–240 ms** end-to-end, of which the
device spends about 9 ms. Measure it with a single-threaded MQTT client; a threaded one inflates the
numbers by roughly 90 ms.

## Documentation

- `AGENTS.md` — the full detail: invariants, pin map, tuning keys, MQTT and HTTP interfaces, measured
  latency, and how to verify a change.
- `CHANGELOG.md` — what changed per release.
