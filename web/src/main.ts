import './style.css';
import mqtt from 'mqtt';

type Move = 'fwd' | 'back' | 'left' | 'right' | 'stop';

interface StateMsg {
  uptimeMs: number;
  rssi: number;
  ip: string;
  mqtt: boolean;
  heap: number;
  loopHz: number;
  loopMaxGapMs: number;
  cmdCount: number;
  left: number;
  right: number;
  speed: number;
  move: Move;
  pan: number;
  tilt: number;
  sdOk: boolean;
  i2cOk: boolean;
  logLines: number;
}

interface Telemetry {
  tObj: number | null;
  tAmb: number | null;
  rtc: string | null;
  rtcOk: boolean;
  i2cOk: boolean;
  sdOk: boolean;
  logLines: number;
  alert: boolean;
  thresholdC: number;
  alertEnabled: boolean;
  pan: number;
  tilt: number;
  telemetryMs: number;
  logMs: number;
  alertUrl: string;
  heap: number;
  rssi: number;
  drops: number;
}

interface AlertMsg {
  temperature: number | null;
  ambient: number | null;
  threshold: number;
  rtc?: string;
  uptimeMs: number;
}

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;

const els = {
  host: $('host'),
  mqttDot: $('mqtt-dot'),
  mqttLabel: $('mqtt-label'),
  banner: $('alert-banner'),
  bannerText: $('alert-text'),
  lat: $('lat'),
  loop: $('loop'),
  heap: $('heap'),
  console: $('console'),
  fs: $<HTMLButtonElement>('fs'),
  speed: $<HTMLInputElement>('speed'),
  speedLabel: $('speed-label'),
  motorL: $('motor-l'),
  motorR: $('motor-r'),
  pan: $<HTMLInputElement>('pan'),
  panLabel: $('pan-label'),
  tilt: $<HTMLInputElement>('tilt'),
  tiltLabel: $('tilt-label'),
  tObj: $('t-obj'),
  tAmb: $('t-amb'),
  clock: $('clock'),
  sdState: $('sd-state'),
  uptime: $('uptime'),
  drops: $('drops'),
  cmdCount: $('cmd-count'),
  cfgThreshold: $<HTMLInputElement>('cfg-threshold'),
  cfgTelemetry: $<HTMLInputElement>('cfg-telemetry'),
  cfgLog: $<HTMLInputElement>('cfg-log'),
  cfgAlert: $<HTMLInputElement>('cfg-alert'),
  cfgUrl: $<HTMLInputElement>('cfg-url'),
  cfgApply: $<HTMLButtonElement>('cfg-apply'),
  cfgClock: $<HTMLButtonElement>('cfg-clock'),
};

// Broker credentials are injected by vite.config.ts from Vercel env vars at build
// time; the fallbacks keep `pnpm dev` working without configuring anything.
const MQTT_BROKER =
  process.env.ECHO_MQTT_BROKER ?? 'wss://z16bf613.ala.asia-southeast1.emqxsl.com:8084/mqtt';
const MQTT_USER = process.env.ECHO_MQTT_USER ?? 'echo-team';
const MQTT_PASS = process.env.ECHO_MQTT_PASS ?? '***REMOVED***';
const TOPIC_CMD = 'echo/cmd';
const TOPIC_STATE = 'echo/state';
const TOPIC_TELEMETRY = 'echo/telemetry';
const TOPIC_CONFIG = 'echo/config';
const TOPIC_ALERT = 'echo/alert';

let client: ReturnType<typeof mqtt.connect> | null = null;
let connected = false;

const latencies: number[] = [];
let held: Move | null = null;
let keepAlive: number | undefined;
// Set when a measured command goes out so the next state message closes the round trip.
let pendingCmdAt: number | null = null;
let servoTimer: number | undefined;
let configLockUntil = 0;
let alertUntil = 0;

const roundtrip = (values: number[], p: number) =>
  values.length ? values[Math.min(values.length - 1, Math.floor((p / 100) * values.length))] : NaN;

function publishCmd(payload: Record<string, unknown>, measured = false) {
  if (!client || !connected) return;
  if (measured) pendingCmdAt = performance.now();
  client.publish(TOPIC_CMD, JSON.stringify(payload), { qos: 1 });
}

function publishConfig(payload: Record<string, unknown>, retain = true) {
  if (!client || !connected) return;
  client.publish(TOPIC_CONFIG, JSON.stringify(payload), { qos: 1, retain });
}

function noteLatency() {
  if (pendingCmdAt === null) return;
  const ms = performance.now() - pendingCmdAt;
  pendingCmdAt = null;
  latencies.push(ms);
  if (latencies.length > 20) latencies.shift();
  els.lat.textContent = ms.toFixed(0);
  const p50 = roundtrip([...latencies].sort((a, b) => a - b), 50);
  const p95 = roundtrip([...latencies].sort((a, b) => a - b), 95);
  els.lat.title = `p50 ${p50.toFixed(0)} ms · p95 ${p95.toFixed(0)} ms`;
}

function connectMqtt() {
  client = mqtt.connect(MQTT_BROKER, {
    username: MQTT_USER,
    password: MQTT_PASS,
    clientId: `echo-web-${Math.random().toString(36).slice(2)}`,
    clean: true,
    keepalive: 30,
    reconnectPeriod: 2000,
    connectTimeout: 8000,
  });

  client.on('connect', () => {
    connected = true;
    els.mqttDot.className = 'size-2 rounded-full bg-emerald-400';
    els.mqttLabel.textContent = 'MQTT live';
    client?.subscribe(TOPIC_STATE, { qos: 0 });
    client?.subscribe(TOPIC_TELEMETRY, { qos: 0 });
    client?.subscribe(TOPIC_ALERT, { qos: 1 });
  });

  client.on('message', (topic, message) => {
    let payload: unknown;
    try {
      payload = JSON.parse(message.toString());
    } catch {
      return;
    }
    if (topic === TOPIC_STATE) {
      applyState(payload as StateMsg);
      noteLatency();
    } else if (topic === TOPIC_TELEMETRY) {
      applyTelemetry(payload as Telemetry);
    } else if (topic === TOPIC_ALERT) {
      raiseBanner(payload as AlertMsg);
    }
  });

  client.on('error', (err) => {
    console.error('[mqtt]', err.message);
    els.mqttDot.className = 'size-2 rounded-full bg-red-500';
    els.mqttLabel.textContent = 'MQTT error';
  });

  client.on('close', () => {
    connected = false;
    els.mqttDot.className = 'size-2 rounded-full bg-slate-600';
    els.mqttLabel.textContent = 'MQTT offline';
  });
}

function setAlert(show: boolean, temperature: number | null, threshold: number) {
  els.banner.classList.toggle('hidden', !show);
  els.banner.classList.toggle('flex', show);
  if (show) {
    els.bannerText.textContent =
      temperature === null
        ? `${threshold.toFixed(1)}°C`
        : `${temperature.toFixed(1)}°C ≥ ${threshold.toFixed(1)}°C`;
  }
}

function raiseBanner(alert: AlertMsg) {
  alertUntil = Date.now() + 15000;
  setAlert(true, alert.temperature, alert.threshold);
}

function seedInput(input: HTMLInputElement, value: string) {
  if (Date.now() < configLockUntil) return;
  if (document.activeElement === input) return;
  input.value = value;
}

function applyTelemetry(t: Telemetry) {
  els.tObj.textContent = t.tObj === null ? '–' : `${t.tObj.toFixed(1)}°C`;
  els.tAmb.textContent = t.tAmb === null ? '–' : `${t.tAmb.toFixed(1)}°C`;
  els.clock.textContent = t.rtc ?? (t.rtcOk ? '–' : 'no RTC');
  els.sdState.textContent = t.sdOk ? `${t.logLines} rows` : 'no card';
  els.drops.textContent = `drops ${t.drops}`;

  seedInput(els.cfgThreshold, t.thresholdC.toFixed(1));
  seedInput(els.cfgTelemetry, String(t.telemetryMs));
  seedInput(els.cfgLog, String(t.logMs));
  seedInput(els.cfgUrl, t.alertUrl);
  if (document.activeElement !== els.cfgAlert) els.cfgAlert.checked = t.alertEnabled;

  setAlert(t.alert || Date.now() < alertUntil, t.tObj, t.thresholdC);
}

function applyState(s: StateMsg) {
  els.host.textContent = `${s.ip || 'offline'} · ${s.rssi} dBm · ${Math.round(s.loopHz)} Hz`;
  els.mqttDot.className = `size-2 rounded-full ${s.mqtt ? 'bg-emerald-400' : 'bg-slate-600'}`;
  els.mqttLabel.textContent = s.mqtt ? 'MQTT live' : 'MQTT';
  els.loop.textContent = s.loopMaxGapMs.toFixed(0);
  els.heap.textContent = (s.heap / 1024).toFixed(0);
  els.motorL.textContent = String(s.left);
  els.motorR.textContent = String(s.right);
  els.uptime.textContent = `uptime ${Math.floor(s.uptimeMs / 1000)}s`;
  els.cmdCount.textContent = `cmds ${s.cmdCount}`;

  if (document.activeElement !== els.pan) {
    els.pan.value = String(s.pan);
    els.panLabel.textContent = `${s.pan}°`;
  }
  if (document.activeElement !== els.tilt) {
    els.tilt.value = String(s.tilt);
    els.tiltLabel.textContent = `${s.tilt}°`;
  }
}

function startHold(move: Move) {
  held = move;
  publishCmd({ move, speed: Number(els.speed.value) }, true);
  // The device stops itself when commands stop arriving; repeat while the finger is down.
  keepAlive = window.setInterval(() => {
    if (held) publishCmd({ move: held, speed: Number(els.speed.value) });
  }, 400);
}

function endHold() {
  if (!held) return;
  held = null;
  window.clearInterval(keepAlive);
  // The firmware also stops on its own after 1200 ms without commands, so this is
  // the fast path; firing it while the page unloads is best-effort.
  publishCmd({ move: 'stop', speed: Number(els.speed.value) });
}

for (const button of document.querySelectorAll<HTMLButtonElement>('[data-move]')) {
  const move = button.dataset.move as Move;
  button.addEventListener('pointerdown', (event) => {
    event.preventDefault();
    button.setPointerCapture(event.pointerId);
    startHold(move);
  });
  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture'] as const) {
    button.addEventListener(type, endHold);
  }
}

els.fs.addEventListener('click', async () => {
  try {
    if (document.fullscreenElement) {
      await document.exitFullscreen();
    } else {
      await els.console.requestFullscreen({ navigationUI: 'hide' });
    }
  } catch (err) {
    console.warn('fullscreen unavailable', err);
  }
});

document.addEventListener('fullscreenchange', async () => {
  const active = !!document.fullscreenElement;
  els.fs.textContent = active ? '⤢' : '⛶';
  try {
    const orientation = screen.orientation as ScreenOrientation & {
      lock?: (orientation: string) => Promise<void>;
      unlock?: () => void;
    };
    if (active) await orientation.lock?.('landscape');
    else orientation.unlock?.();
  } catch {
    // iOS Safari has no orientation lock; plain fullscreen still works.
  }
});

for (const [input, label] of [
  [els.pan, els.panLabel],
  [els.tilt, els.tiltLabel],
] as const) {
  input.addEventListener('input', () => {
    label.textContent = `${input.value}°`;
    // Throttle: the firmware ramps servos anyway, so a burst of messages adds nothing.
    if (servoTimer !== undefined) return;
    servoTimer = window.setTimeout(() => {
      servoTimer = undefined;
      publishCmd({ pan: Number(els.pan.value), tilt: Number(els.tilt.value) });
    }, 80);
  });
}

$<HTMLButtonElement>('stop').addEventListener('pointerdown', () => {
  held = null;
  window.clearInterval(keepAlive);
  publishCmd({ move: 'stop', speed: Number(els.speed.value) }, true);
});

els.speed.addEventListener('input', () => {
  els.speedLabel.textContent = `${els.speed.value}%`;
  if (held) publishCmd({ move: held, speed: Number(els.speed.value) });
});
els.speedLabel.textContent = `${els.speed.value}%`;

els.cfgApply.addEventListener('click', () => {
  configLockUntil = Date.now() + 3000;
  publishConfig({
    thresholdC: Number(els.cfgThreshold.value),
    telemetryMs: Number(els.cfgTelemetry.value),
    logMs: Number(els.cfgLog.value),
    alertEnabled: els.cfgAlert.checked,
    alertUrl: els.cfgUrl.value.trim(),
  });
});

els.cfgClock.addEventListener('click', () => {
  // Not retained: a stale epoch on every reconnect would keep resetting the clock.
  publishConfig({ epoch: Math.floor(Date.now() / 1000) }, false);
});

window.addEventListener('blur', endHold);
window.addEventListener('pagehide', endHold);

connectMqtt();
