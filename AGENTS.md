# AGENTS.md

Guidance for agents working in this repository.

## What this is

ESP32 Arduino firmware (`src/main.cpp`) that serves a Vite + Tailwind frontend from flash and accepts commands over HTTP and MQTT. The frontend is embedded as a generated C++ header, so firmware and UI ship as one `.bin`.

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
- Pin map is fixed: `IN1=27, IN2=26, IN3=25, IN4=33, ENA=14, ENB=12`.
- `src/echo_core.h` must stay free of Arduino headers so the native test can compile it.

## Credentials

`src/secrets.h` is git-ignored; `src/secrets.h.example` is the template. Do not commit real WiFi or MQTT credentials, and do not print the MQTT password to serial.

## Scope rules

This project directory is read-write. Paths outside it are read-only: inspect and copy from them, never modify them.

## Verifying changes

1. `pio test -e native` for control-logic changes.
2. `pio run` for firmware changes; expect flash ~1.02 MB / 32 % of 3 MB.
3. On hardware, `curl /api/status` and check `loopHz` and `loopMaxGapMs` stay sane, and that a command still expires to `stop`.

Report measured numbers from tool output. Do not claim a fix without a build, test, or device result behind it.
