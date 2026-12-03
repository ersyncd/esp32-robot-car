import './style.css';
import mqtt from 'mqtt';

type Move = 'fwd' | 'back' | 'left' | 'right' | 'stop';
type Joint = 'arm' | 'grip';
type Dir = 'up' | 'down' | 'left' | 'right';

interface TuningFields {
  thresholdC: number;
  telemetryMs: number;
  logMs: number;
  turnPct: number;
  rampStep: number;
  rampMs: number;
  rampFullMs: number;
  brakePct: number;
  brakeMs: number;
  coastMs: number;
  armStepDeg: number;
  gripStepDeg: number;
  jointTickMs: number;
  armInterpMs: number;
  gripInterpMs: number;
  keepaliveMs: number;
  cmdTimeoutMs: number;
  gripMaxDeg: number;
  armMinUs: number;
  armMaxUs: number;
  gripMinUs: number;
  gripMaxUs: number;
  alertCooldownMs: number;
  staRebootSec: number;
  motorHz: number;
  motorBits: number;
  motorDutyPct: number;
  servoHz: number;
  alertEnabled: boolean;
  autoReport: boolean;
  apSsid: string;
  apPass: string;
  alertUrl: string;
}

interface StateMsg extends TuningFields {
  uptimeMs: number;
  rssi: number;
  ip: string;
  mdns: string;
  mqtt: boolean;
  heap: number;
  loopHz: number;
  loopMaxGapMs: number;
  cmdCount: number;
  left: number;
  right: number;
  speed: number;
  throttle: number;
  steer: number;
  coasting?: boolean;
  braking?: boolean;
  move: Move;
  arm: number;
  grip: number;
  armPulse: number;
  gripPulse: number;
  sdOk: boolean;
  i2cOk: boolean;
  logLines: number;
  apMode: boolean;
  staUp: boolean;
  staSsid: string;
  drops?: number;
  // Firebase result of the most recent upload, straight from the device.
  team: string;
  fbCode: number;
  fbMsg: string;
  fbKind: string;
  fbSent: number;
  fbOk: number;
  fbAgeMs: number;
}

interface Telemetry extends TuningFields {
  tObj: number | null;
  tAmb: number | null;
  rtc: string | null;
  rtcOk: boolean;
  i2cOk: boolean;
  sdOk: boolean;
  logLines: number;
  alert: boolean;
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

interface WifiNetwork {
  ssid: string;
  rssi: number;
  secure: boolean;
}

interface WifiStatus {
  apMode: boolean;
  staUp: boolean;
  staSsid: string;
  apSsid: string;
  apIp?: string;
  ip: string;
  rssi?: number;
  mdns?: string;
  networks?: WifiNetwork[];
  /** SSIDs saved in NVS on the device. Passwords never leave it. */
  known?: string[];
}

// The scan progress fields travel only over echo/wifi; the state topic carries the
// same payload minus these, so a state echo must not overwrite a fresh result.
interface WifiMsg extends WifiStatus {
  scanning?: boolean;
  scanFailed?: boolean;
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
  loopHz: $('loop-hz'),
  heap: $('heap'),
  rssi: $('rssi'),
  motorL: $('motor-l'),
  motorR: $('motor-r'),
  barL: $('bar-l'),
  barR: $('bar-r'),
  speed: $<HTMLInputElement>('speed'),
  speedLabel: $('speed-label'),
  fs: $<HTMLButtonElement>('fs'),
  splitPad: $('split-pad'),
  coastInd: $('coast-ind'),
  brakeInd: $('brake-ind'),
  modeInd: $('mode-ind'),
  thrVal: $('thr-val'),
  steerVal: $('steer-val'),
  lblUp: $('lbl-up'),
  lblDown: $('lbl-down'),
  lblLeft: $('lbl-left'),
  lblRight: $('lbl-right'),
  revThr: $<HTMLButtonElement>('rev-thr'),
  revSteer: $<HTMLButtonElement>('rev-steer'),
  armLabel: $('arm-label'),
  gripLabel: $('grip-label'),
  tObj: $('t-obj'),
  tAmb: $('t-amb'),
  clock: $('clock'),
  sdState: $('sd-state'),
  uptime: $('uptime'),
  drops: $('drops'),
  cmdCount: $('cmd-count'),
  pulseRead: $('pulse-read'),
  viewDrive: $('view-drive'),
  viewSettings: $('view-settings'),

  // Settings: tuning inputs, all of them persisted on the device.
  cfgTurn: $<HTMLInputElement>('cfg-turn'),
  cfgTurnLabel: $('cfg-turn-label'),
  cfgRstep: $<HTMLInputElement>('cfg-rstep'),
  cfgRfull: $<HTMLInputElement>('cfg-rfull'),
  cfgRms: $<HTMLInputElement>('cfg-rms'),
  cfgCoast: $<HTMLInputElement>('cfg-coast'),
  cfgCoastLabel: $('cfg-coast-label'),
  cfgBrake: $<HTMLInputElement>('cfg-brake'),
  cfgBrakeLabel: $('cfg-brake-label'),
  cfgBrakeMs: $<HTMLInputElement>('cfg-brakems'),
  cfgArmStep: $<HTMLInputElement>('cfg-armstep'),
  cfgGripStep: $<HTMLInputElement>('cfg-gripstep'),
  cfgJTick: $<HTMLInputElement>('cfg-jtick'),
  cfgAInterp: $<HTMLInputElement>('cfg-ainterp'),
  cfgGInterp: $<HTMLInputElement>('cfg-ginterp'),
  cfgGripMax: $<HTMLInputElement>('cfg-gripmax'),
  cfgAMin: $<HTMLInputElement>('cfg-amin'),
  cfgAMax: $<HTMLInputElement>('cfg-amax'),
  cfgGMin: $<HTMLInputElement>('cfg-gmin'),
  cfgGMax: $<HTMLInputElement>('cfg-gmax'),
  cfgThreshold: $<HTMLInputElement>('cfg-threshold'),
  cfgCool: $<HTMLInputElement>('cfg-cool'),
  cfgTelemetry: $<HTMLInputElement>('cfg-telemetry'),
  cfgLog: $<HTMLInputElement>('cfg-log'),
  cfgAlert: $<HTMLInputElement>('cfg-alert'),
  cfgUrl: $<HTMLInputElement>('cfg-url'),
  cfgTimeout: $<HTMLInputElement>('cfg-timeout'),
  cfgStaLost: $<HTMLInputElement>('cfg-stalost'),
  cfgApSsid: $<HTMLInputElement>('cfg-apssid'),
  cfgApPass: $<HTMLInputElement>('cfg-appass'),
  cfgApply: $<HTMLButtonElement>('cfg-apply'),
  cfgClock: $<HTMLButtonElement>('cfg-clock'),

  // Send mode + motor PWM knobs.
  modeBurst: $<HTMLButtonElement>('mode-burst'),
  modeSingle: $<HTMLButtonElement>('mode-single'),
  cfgBurstHz: $<HTMLInputElement>('cfg-bursthz'),
  cfgMotorHz: $<HTMLInputElement>('cfg-motorhz'),
  cfgMotorBits: $<HTMLInputElement>('cfg-motorbits'),
  cfgMotorDuty: $<HTMLInputElement>('cfg-motorduty'),
  cfgServoHz: $<HTMLInputElement>('cfg-servohz'),

  // Firebase result panel.
  cfgAutoReport: $<HTMLInputElement>('cfg-autoreport'),
  fbDotSent: $('fb-dot-sent'),
  fbDotServer: $('fb-dot-server'),
  fbTeam: $('fb-team'),
  fbCode: $('fb-code'),
  fbKind: $('fb-kind'),
  fbOk: $('fb-ok'),
  fbAge: $('fb-age'),
  fbMsg: $('fb-msg'),
  fbTest: $<HTMLButtonElement>('fb-test'),

  // Network + system.
  netBtn: $<HTMLButtonElement>('net-btn'),
  sysNet: $('sys-net'),
  sysOpen: $<HTMLButtonElement>('sys-open'),
  sysReboot: $<HTMLButtonElement>('sys-reboot'),
  sysReset: $<HTMLButtonElement>('sys-reset'),
  wifiModal: $('wifi-modal'),
  wifiClose: $<HTMLButtonElement>('wifi-close'),
  wifiSta: $('wifi-sta'),
  wifiAp: $('wifi-ap'),
  wifiIp: $('wifi-ip'),
  wifiScan: $<HTMLButtonElement>('wifi-scan'),
  wifiNote: $('wifi-note'),
  wifiList: $('wifi-list'),
  wifiSaved: $('wifi-saved'),
  wifiSsid: $<HTMLInputElement>('wifi-ssid'),
  wifiPass: $<HTMLInputElement>('wifi-pass'),
  wifiJoin: $<HTMLButtonElement>('wifi-join'),
  wifiReboot: $<HTMLButtonElement>('wifi-reboot'),
  wifiReset: $<HTMLButtonElement>('wifi-reset'),

  dialog: $('dialog'),
  dialogTitle: $('dialog-title'),
  dialogBody: $('dialog-body'),
  dialogInput: $<HTMLInputElement>('dialog-input'),
  dialogOk: $<HTMLButtonElement>('dialog-ok'),
  dialogCancel: $<HTMLButtonElement>('dialog-cancel'),
  toasts: $('toasts'),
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
const TOPIC_WIFI = 'echo/wifi';

// localStorage throws in some private-browsing modes; settings persistence is
// a nicety, so a failure must not break the controller.
const store = {
  get(key: string): string | null {
    try {
      return localStorage.getItem(key);
    } catch {
      return null;
    }
  },
  set(key: string, value: string) {
    try {
      localStorage.setItem(key, value);
    } catch {
      // ignore
    }
  },
};

let client: ReturnType<typeof mqtt.connect> | null = null;
let connected = false;

const latencies: number[] = [];
let pendingCmdAt: number | null = null;
let configLockUntil = 0;
let alertUntil = 0;

const roundtrip = (values: number[], p: number) =>
  values.length ? values[Math.min(values.length - 1, Math.floor((p / 100) * values.length))] : NaN;

const speedCap = () => Number(els.speed.value);

function num(el: HTMLInputElement, fallback: number, min: number, max: number): number {
  const value = Number(el.value);
  if (!Number.isFinite(value)) return fallback;
  return Math.min(max, Math.max(min, value));
}

const clamp = (value: number, min: number, max: number) => Math.min(max, Math.max(min, value));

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

// ---- custom dialogs --------------------------------------------------------
// No native alert/confirm/prompt: a toast for notices, a blocking card when the
// answer has to come from a person.

type ToastKind = 'info' | 'ok' | 'warn' | 'error';

function toast(text: string, opts: { type?: ToastKind; ms?: number } = {}) {
  const ms = opts.ms ?? 3200;
  const el = document.createElement('div');
  el.className = `toast ${opts.type ?? 'info'}`;
  el.textContent = text;
  const bar = document.createElement('div');
  bar.className = 'toast-bar';
  bar.style.animationDuration = `${ms}ms`;
  el.append(bar);
  els.toasts.append(el);

  let done = false;
  const dismiss = () => {
    if (done) return;
    done = true;
    window.clearTimeout(timer);
    el.classList.add('out');
    window.setTimeout(() => el.remove(), 200);
  };
  const timer = window.setTimeout(dismiss, ms);
  el.addEventListener('click', dismiss);
}

interface ConfirmOptions {
  title: string;
  body?: string;
  confirmLabel?: string;
  cancelLabel?: string;
  danger?: boolean;
  requireText?: string;
}

let dialogResolve: ((answer: boolean) => void) | null = null;

function confirmDialog(opts: ConfirmOptions): Promise<boolean> {
  return new Promise((resolve) => {
    dialogResolve?.(false);
    dialogResolve = resolve;

    els.dialogTitle.textContent = opts.title;
    els.dialogBody.textContent = opts.body ?? '';
    els.dialogOk.textContent = opts.confirmLabel ?? 'YA';
    els.dialogCancel.textContent = opts.cancelLabel ?? 'BATAL';
    els.dialogOk.className = opts.danger ? 'btn-danger' : 'btn-primary';

    const need = opts.requireText ?? '';
    els.dialogInput.classList.toggle('hidden', !need);
    els.dialogInput.value = '';
    els.dialogInput.placeholder = need;
    els.dialogOk.disabled = need.length > 0;
    els.dialog.classList.remove('hidden');
    if (need) els.dialogInput.focus();
    else els.dialogCancel.focus();
  });
}

function closeDialog(answer: boolean) {
  if (dialogResolve === null) return;
  els.dialog.classList.add('hidden');
  const resolve = dialogResolve;
  dialogResolve = null;
  resolve(answer);
}

els.dialogOk.addEventListener('click', () => closeDialog(true));
els.dialogCancel.addEventListener('click', () => closeDialog(false));
els.dialog.addEventListener('pointerdown', (event) => {
  if (event.target === els.dialog) closeDialog(false);
});
els.dialogInput.addEventListener('input', () => {
  els.dialogOk.disabled = els.dialogInput.value.trim().toUpperCase() !== els.dialogInput.placeholder;
});
els.dialogInput.addEventListener('keydown', (event) => {
  if (event.key === 'Enter' && !els.dialogOk.disabled) closeDialog(true);
});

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
    els.mqttDot.className = 'status-dot ok';
    els.mqttLabel.textContent = 'LIVE';
    client?.subscribe(TOPIC_STATE, { qos: 0 });
    client?.subscribe(TOPIC_TELEMETRY, { qos: 0 });
    client?.subscribe(TOPIC_ALERT, { qos: 1 });
    // Retained, so the WiFi panel has data even before anyone opens it.
    client?.subscribe(TOPIC_WIFI, { qos: 0 });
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
    } else if (topic === TOPIC_WIFI) {
      applyWifi(payload as WifiMsg);
    }
  });

  client.on('error', (err) => {
    console.error('[mqtt]', err.message);
    els.mqttDot.className = 'status-dot bad';
    els.mqttLabel.textContent = 'ERROR';
  });

  client.on('close', () => {
    connected = false;
    els.mqttDot.className = 'status-dot';
    els.mqttLabel.textContent = 'OFF';
  });
}

// ---- views -----------------------------------------------------------------

let view: 'drive' | 'settings' = 'drive';

function showView(name: 'drive' | 'settings') {
  view = name;
  const drive = name === 'drive';
  els.viewDrive.classList.toggle('hidden', !drive);
  els.viewSettings.classList.toggle('hidden', drive);

  for (const tab of document.querySelectorAll<HTMLButtonElement>('[data-view]')) {
    tab.setAttribute('aria-selected', String(tab.dataset.view === name));
  }
  // A drive that stays latched while the settings tab is open would be a bug.
  if (!drive) stopAll();
}

for (const tab of document.querySelectorAll<HTMLButtonElement>('[data-view]')) {
  tab.addEventListener('click', () => showView(tab.dataset.view as 'drive' | 'settings'));
}

// ---- drive state -----------------------------------------------------------
// Two independent axes: throttle (forward/back) and steer (left/right). The
// reverse toggles flip the sign on the way out, so the same pads can be remapped
// without touching the firmware.

let revThr = store.get('echo-rev-thr') === '1';
let revSteer = store.get('echo-rev-steer') === '1';

let axes = { throttle: 0, steer: 0 };
let burstTimer: number | undefined;
let singleTimer: number | undefined;

// Two ways to keep the rover moving while a pad is held. BURST repeats the
// command at a rate the operator picks; SINGLE sends one command and a single
// re-send before the device fail-safe expires, so a hold that outlives the
// command timeout still drives. Either way the release sends a stop.
type SendMode = 'burst' | 'single';
let sendMode: SendMode = store.get('echo-mode') === 'single' ? 'single' : 'burst';

// The burst rate is stored on the device as keepaliveMs, so one knob keeps both
// ends agreed: 5 per second is 200 ms between commands.
const burstMs = () => {
  const hz = num(els.cfgBurstHz, 5, 1, 20);
  return clamp(Math.round(1000 / hz), 50, 1000);
};
const cmdTimeoutMs = () => num(els.cfgTimeout, 1200, 400, 5000);

// Every direction is a momentary button: hold to drive, release to stop. Tokens
// are prefixed so a pointer and a keyboard key never cancel each other.
const held: Record<Dir, Set<string>> = {
  up: new Set(),
  down: new Set(),
  left: new Set(),
  right: new Set(),
};

const effThrottle = () => (revThr ? -axes.throttle : axes.throttle);
const effSteer = () => (revSteer ? -axes.steer : axes.steer);

function renderAxes() {
  els.thrVal.textContent = String(effThrottle());
  els.steerVal.textContent = String(effSteer());
  els.revThr.setAttribute('aria-pressed', String(revThr));
  els.revSteer.setAttribute('aria-pressed', String(revSteer));
  els.lblUp.textContent = revThr ? 'MUNDUR' : 'MAJU';
  els.lblDown.textContent = revThr ? 'MAJU' : 'MUNDUR';
  els.lblLeft.textContent = revSteer ? 'KANAN' : 'KIRI';
  els.lblRight.textContent = revSteer ? 'KIRI' : 'KANAN';
}

// Both axes follow the main speed: a turn at 40% uses the same wheel speeds as a
// straight run at 40%, with the inner wheel at the "Roda dalam" percentage of it.
function recomputeAxes() {
  const cap = speedCap();
  const up = held.up.size ? 1 : 0;
  const down = held.down.size ? 1 : 0;
  const left = held.left.size ? 1 : 0;
  const right = held.right.size ? 1 : 0;
  axes.throttle = (up - down) * cap;
  axes.steer = (right - left) * cap;
  renderAxes();
}

function paintHeld() {
  for (const btn of els.splitPad.querySelectorAll<HTMLButtonElement>('.pad')) {
    const dir = btn.dataset.hold as Dir;
    btn.classList.toggle('held', held[dir].size > 0);
  }
}

function releaseDir(dir: Dir, token: string) {
  if (!held[dir].delete(token)) return;
  paintHeld();
  recomputeAxes();
  syncSend();
  // A plain stop, not brake:true -- the device glides through its inertia window
  // and then drives the wheels backwards to actually stop them.
  if (!isActive()) publishCmd({ throttle: 0, steer: 0 });
}

function clearHeld() {
  for (const dir of ['up', 'down', 'left', 'right'] as const) held[dir].clear();
  paintHeld();
  axes = { throttle: 0, steer: 0 };
  renderAxes();
}

function sendCurrent(measured = false) {
  publishCmd({ throttle: effThrottle(), steer: effSteer() }, measured);
}

const isActive = () => effThrottle() !== 0 || effSteer() !== 0;

function clearSendTimers() {
  window.clearInterval(burstTimer);
  window.clearTimeout(singleTimer);
  burstTimer = undefined;
  singleTimer = undefined;
}

function syncSend() {
  clearSendTimers();
  if (!isActive()) return;
  if (sendMode === 'burst') {
    burstTimer = window.setInterval(() => sendCurrent(), burstMs());
    return;
  }
  // SINGLE: exactly one repeat, timed to land before the device fail-safe zeroes
  // the motors. A short tap never reaches it.
  const delay = cmdTimeoutMs() - 300;
  if (delay <= 0) return;
  singleTimer = window.setTimeout(() => {
    singleTimer = undefined;
    if (isActive()) sendCurrent();
  }, delay);
}

function setSendMode(mode: SendMode) {
  sendMode = mode;
  store.set('echo-mode', mode);
  els.modeBurst.setAttribute('aria-pressed', String(mode === 'burst'));
  els.modeSingle.setAttribute('aria-pressed', String(mode === 'single'));
  els.modeInd.textContent = mode === 'burst' ? 'BURST' : 'SEKALI';
  syncSend();
}

els.modeBurst.addEventListener('click', () => setSendMode('burst'));
els.modeSingle.addEventListener('click', () => setSendMode('single'));

for (const btn of els.splitPad.querySelectorAll<HTMLButtonElement>('.pad')) {
  const dir = btn.dataset.hold as Dir;

  btn.addEventListener('pointerdown', (event) => {
    event.preventDefault();
    try {
      btn.setPointerCapture(event.pointerId);
    } catch {
      // Synthetic pointers have no capture target; hold/release still work.
    }
    held[dir].add(`p${event.pointerId}`);
    paintHeld();
    recomputeAxes();
    sendCurrent(true);
    syncSend();
  });

  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture'] as const) {
    btn.addEventListener(type, (event) => {
      releaseDir(dir, `p${event.pointerId}`);
      btn.classList.toggle('held', held[dir].size > 0);
    });
  }

  btn.addEventListener('contextmenu', (event) => event.preventDefault());
}

els.revThr.addEventListener('click', () => {
  revThr = !revThr;
  store.set('echo-rev-thr', revThr ? '1' : '0');
  renderAxes();
  if (isActive()) sendCurrent(true);
  navigator.vibrate?.(8);
});

els.revSteer.addEventListener('click', () => {
  revSteer = !revSteer;
  store.set('echo-rev-steer', revSteer ? '1' : '0');
  renderAxes();
  if (isActive()) sendCurrent(true);
  navigator.vibrate?.(8);
});

// ---- stop / speed ----------------------------------------------------------
// There is no STOP button: releasing the pads stops the rover. This path exists
// for blur, tab switches, page hide and Space, and it brakes hard on purpose.

function stopAll() {
  clearHeld();
  stopJointHold();
  syncSend();
  publishCmd({ throttle: 0, steer: 0, brake: true });
}

els.speed.addEventListener('input', () => {
  els.speedLabel.textContent = `${els.speed.value}%`;
  store.set('echo-speed', els.speed.value);
  recomputeAxes();
  if (isActive()) sendCurrent();
});

// ---- keyboard --------------------------------------------------------------
// Desktop: hold WASD or the arrow keys to drive, space stops.

const KEY_DIRS: Record<string, Dir> = {
  arrowup: 'up',
  w: 'up',
  arrowdown: 'down',
  s: 'down',
  arrowleft: 'left',
  a: 'left',
  arrowright: 'right',
  d: 'right',
};

function isFormField(event: KeyboardEvent): boolean {
  const target = event.target as HTMLElement | null;
  if (!target) return false;
  return target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.isContentEditable;
}

function onKeyDown(event: KeyboardEvent) {
  if (view !== 'drive' || isFormField(event)) return;

  if (event.key === ' ' || event.key === 'Escape') {
    event.preventDefault();
    stopAll();
    return;
  }

  const dir = KEY_DIRS[event.key.toLowerCase()];
  if (!dir) return;
  event.preventDefault();
  if (event.repeat) return;

  held[dir].add(`k${dir}`);
  paintHeld();
  recomputeAxes();
  sendCurrent(true);
  syncSend();
}

function onKeyUp(event: KeyboardEvent) {
  if (isFormField(event)) return;
  const dir = KEY_DIRS[event.key.toLowerCase()];
  if (!dir) return;
  releaseDir(dir, `k${dir}`);
}

window.addEventListener('keydown', onKeyDown);
window.addEventListener('keyup', onKeyUp);

// ---- state -----------------------------------------------------------------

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

function setBar(el: HTMLElement, value: number) {
  el.style.width = `${Math.min(100, Math.abs(value))}%`;
  el.classList.toggle('rev', value < 0);
}

function formatUptime(ms: number): string {
  const total = Math.floor(ms / 1000);
  const h = Math.floor(total / 3600);
  const m = Math.floor((total % 3600) / 60);
  const s = total % 60;
  if (h) return `${h}h ${m}m`;
  if (m) return `${m}m ${s}s`;
  return `${s}s`;
}

// ---- tuning fields ---------------------------------------------------------
// One declarative table drives both directions: seed the inputs from whatever the
// device reports, and build the echo/config payload from the inputs.

interface NumField {
  key: keyof TuningFields;
  el: HTMLInputElement;
}

const NUM_FIELDS: NumField[] = [
  { key: 'thresholdC', el: els.cfgThreshold },
  { key: 'alertCooldownMs', el: els.cfgCool },
  { key: 'telemetryMs', el: els.cfgTelemetry },
  { key: 'logMs', el: els.cfgLog },
  { key: 'turnPct', el: els.cfgTurn },
  { key: 'rampFullMs', el: els.cfgRfull },
  { key: 'rampStep', el: els.cfgRstep },
  { key: 'rampMs', el: els.cfgRms },
  { key: 'coastMs', el: els.cfgCoast },
  { key: 'brakePct', el: els.cfgBrake },
  { key: 'brakeMs', el: els.cfgBrakeMs },
  { key: 'armStepDeg', el: els.cfgArmStep },
  { key: 'gripStepDeg', el: els.cfgGripStep },
  { key: 'jointTickMs', el: els.cfgJTick },
  { key: 'armInterpMs', el: els.cfgAInterp },
  { key: 'gripInterpMs', el: els.cfgGInterp },
  { key: 'gripMaxDeg', el: els.cfgGripMax },
  { key: 'armMinUs', el: els.cfgAMin },
  { key: 'armMaxUs', el: els.cfgAMax },
  { key: 'gripMinUs', el: els.cfgGMin },
  { key: 'gripMaxUs', el: els.cfgGMax },
  { key: 'cmdTimeoutMs', el: els.cfgTimeout },
  { key: 'staRebootSec', el: els.cfgStaLost },
  { key: 'motorHz', el: els.cfgMotorHz },
  { key: 'motorBits', el: els.cfgMotorBits },
  { key: 'motorDutyPct', el: els.cfgMotorDuty },
  { key: 'servoHz', el: els.cfgServoHz },
];

const BOOL_FIELDS: { key: keyof TuningFields; el: HTMLInputElement }[] = [
  { key: 'alertEnabled', el: els.cfgAlert },
  { key: 'autoReport', el: els.cfgAutoReport },
];

const STR_FIELDS: { key: keyof TuningFields; el: HTMLInputElement }[] = [
  { key: 'alertUrl', el: els.cfgUrl },
  { key: 'apSsid', el: els.cfgApSsid },
  { key: 'apPass', el: els.cfgApPass },
];

function syncRangeLabels() {
  els.cfgTurnLabel.textContent = `${els.cfgTurn.value}%`;
  els.cfgCoastLabel.textContent = `${els.cfgCoast.value} ms`;
  els.cfgBrakeLabel.textContent = `${els.cfgBrake.value}%`;
}

function seedTuning(t: Partial<TuningFields>) {
  for (const field of NUM_FIELDS) {
    const value = t[field.key];
    if (typeof value !== 'number' || !Number.isFinite(value)) continue;
    if (field.el.type === 'range') {
      if (document.activeElement !== field.el) field.el.value = String(value);
      continue;
    }
    seedInput(field.el, String(value));
  }
  // keepaliveMs is a period; the panel asks for a rate.
  if (typeof t.keepaliveMs === 'number' && t.keepaliveMs > 0) {
    seedInput(els.cfgBurstHz, String(clamp(Math.round(1000 / t.keepaliveMs), 1, 20)));
  }
  for (const field of BOOL_FIELDS) {
    const value = t[field.key];
    if (typeof value !== 'boolean') continue;
    if (document.activeElement !== field.el) field.el.checked = value;
  }
  for (const field of STR_FIELDS) {
    const value = t[field.key];
    if (typeof value !== 'string' || !value) continue;
    seedInput(field.el, value);
  }
  syncRangeLabels();
  // The grip ceiling changes what the round buttons treat as the end of travel.
  paintJointButtons();
}

function applyTelemetry(t: Telemetry) {
  els.tObj.textContent = t.tObj === null ? '–' : `${t.tObj.toFixed(1)}°C`;
  els.tAmb.textContent = t.tAmb === null ? 'amb –' : `amb ${t.tAmb.toFixed(1)}°C`;
  els.clock.textContent = t.rtc ?? (t.rtcOk ? '–' : 'no RTC');
  els.sdState.textContent = t.sdOk ? `${t.logLines} rows` : 'no card';
  els.drops.textContent = `drops ${t.drops}`;
  seedTuning(t);
  setAlert(t.alert || Date.now() < alertUntil, t.tObj, t.thresholdC);
}

// ---- firebase result -------------------------------------------------------
// The device reports what the server actually answered, so the panel shows the
// real status code and body instead of a guess. A "Permission denied" rule still
// proves the request reached Firebase; a 2xx proves the write landed.

const FB_KIND: Record<string, string> = {
  alert: 'alert suhu',
  joint: 'sudut ARM',
  test: 'tes manual',
};

function applyFirebase(s: StateMsg) {
  const sent = s.fbSent ?? 0;
  const ok = s.fbOk ?? 0;
  const code = s.fbCode ?? 0;
  const recent = sent > 0;

  els.fbTeam.textContent = s.team || 'team07';
  els.fbCode.textContent = recent ? (code > 0 ? String(code) : 'tanpa balasan') : '–';
  els.fbKind.textContent = recent && s.fbKind ? FB_KIND[s.fbKind] ?? s.fbKind : '–';
  els.fbOk.textContent = `${ok} / ${sent}`;
  els.fbAge.textContent = recent ? `${Math.round((s.fbAgeMs ?? 0) / 1000)} s lalu` : '–';
  els.fbMsg.textContent = recent ? s.fbMsg || '(badan balasan kosong)' : 'belum ada kiriman';

  // TERKIRIM: an HTTP answer came back, so the packet left the device and a
  // server replied. SERVER: that answer was a 2xx, meaning the write was stored.
  els.fbDotSent.className = `fb-dot${!recent ? '' : code > 0 ? ' ok' : ' warn'}`;
  els.fbDotServer.className = `fb-dot${
    !recent ? '' : code >= 200 && code < 300 ? ' ok' : ' bad'
  }`;
}

function applyState(s: StateMsg) {
  els.host.textContent = s.mdns || s.ip || 'offline';
  els.mqttDot.className = `status-dot${s.mqtt ? ' ok' : ''}`;
  els.mqttLabel.textContent = s.mqtt ? 'LIVE' : 'OFF';
  els.loopHz.textContent = String(Math.round(s.loopHz));
  els.loop.textContent = s.loopMaxGapMs.toFixed(0);
  els.heap.textContent = (s.heap / 1024).toFixed(0);
  els.rssi.textContent = String(s.rssi);
  els.motorL.textContent = String(s.left);
  els.motorR.textContent = String(s.right);
  setBar(els.barL, s.left);
  setBar(els.barR, s.right);
  els.uptime.textContent = formatUptime(s.uptimeMs);
  els.cmdCount.textContent = `cmds ${s.cmdCount}`;
  els.coastInd.classList.toggle('on', !!s.coasting);
  els.brakeInd.classList.toggle('on', !!s.braking);
  els.pulseRead.textContent = `${s.armPulse} / ${s.gripPulse} µs`;
  els.sysNet.textContent = s.staUp ? s.staSsid || 'STA' : s.apMode ? `AP ${s.apSsid}` : 'offline';

  seedTuning(s);
  applyFirebase(s);

  syncJointFromDevice('arm', s.arm);
  syncJointFromDevice('grip', s.grip);
}

// ---- arm & grip ------------------------------------------------------------
// One tap is one step, holding repeats every jointTickMs. ARM and GRIP carry
// separate step sizes, and each can spread its step over time so the joint walks
// 1-2-3-4-5 instead of jumping.

const JOINT_MAX: Record<Joint, number> = { arm: 180, grip: 70 };
const JOINT_PUBLISH_MS = 25;

const joints: Record<Joint, { value: number; target: number; acc: number }> = {
  arm: { value: 90, target: 90, acc: 0 },
  grip: { value: 0, target: 0, acc: 0 },
};

let jointHold: { joint: Joint; dir: number; token: string } | null = null;
// A value the operator just produced is newer than any echo already in flight, so
// an echo may only move a joint once the operator has been quiet for this long.
const jointLocalMs: Record<Joint, number> = { arm: 0, grip: 0 };
const JOINT_ECHO_GUARD_MS = 700;
let jointTimer: number | undefined;
const jointDirty = new Set<Joint>();
let jointPublishTimer: number | undefined;

const jointBtns = [...document.querySelectorAll<HTMLButtonElement>('.joint-btn')];

const jointStep = (joint: Joint) =>
  joint === 'arm' ? num(els.cfgArmStep, 5, 1, 90) : num(els.cfgGripStep, 5, 1, 90);
const jointInterp = (joint: Joint) =>
  joint === 'arm' ? num(els.cfgAInterp, 0, 0, 1000) : num(els.cfgGInterp, 0, 0, 1000);
const jointTick = () => num(els.cfgJTick, 50, 10, 500);
// ARM is locked at 180; GRIP has an operating ceiling below its 70 degree stop.
const jointCeiling = (joint: Joint) =>
  joint === 'arm' ? JOINT_MAX.arm : clamp(num(els.cfgGripMax, 30, 1, 70), 1, JOINT_MAX.grip);

function paintJoint(joint: Joint) {
  const label = joint === 'arm' ? els.armLabel : els.gripLabel;
  label.textContent = `${joints[joint].value}°`;
}

// A direction with no travel left gets dimmed, so a dead button is obvious.
function paintJointButtons() {
  for (const btn of jointBtns) {
    const joint = btn.dataset.joint as Joint;
    const value = joints[joint].value;
    const ceiling = jointCeiling(joint);
    btn.classList.toggle('at-limit', Number(btn.dataset.step) > 0 ? value >= ceiling : value <= 0);
  }
}

function flushJointPublish() {
  jointPublishTimer = undefined;
  if (!jointDirty.size) return;
  const payload: Record<string, number> = {};
  for (const joint of jointDirty) payload[joint] = joints[joint].value;
  jointDirty.clear();
  // An arm/grip-only message leaves the motors untouched on the device.
  publishCmd(payload);
}

function setJointValue(joint: Joint, value: number) {
  const state = joints[joint];
  if (state.value === value) return;
  state.value = value;
  jointLocalMs[joint] = performance.now();
  paintJoint(joint);
  paintJointButtons();
  jointDirty.add(joint);
  if (jointPublishTimer === undefined) {
    jointPublishTimer = window.setTimeout(flushJointPublish, JOINT_PUBLISH_MS);
  }
}

function syncJoint(joint: Joint, value: number) {
  if (!Number.isFinite(value)) return;
  const state = joints[joint];
  state.value = value;
  state.target = value;
  state.acc = 0;
  paintJoint(joint);
  paintJointButtons();
}

// A device echo is only allowed to move a joint that the operator is not touching,
// and only after the local value has had time to reach the device. The device
// agrees eventually, and agreement is free: the values already match.
function syncJointFromDevice(joint: Joint, value: number) {
  if (!Number.isFinite(value)) return;
  if (jointHold?.joint === joint) return;
  if (value === joints[joint].value && value === joints[joint].target) return;
  if (performance.now() - jointLocalMs[joint] < JOINT_ECHO_GUARD_MS) return;
  syncJoint(joint, value);
}

function stepJoint(joint: Joint, dir: number) {
  const state = joints[joint];
  const next = clamp(state.target + dir * jointStep(joint), 0, jointCeiling(joint));
  if (next === state.target) return;
  state.target = next;
  // Interpolation 0 lands the whole step at once; otherwise the frame loop walks
  // it one degree at a time.
  if (jointInterp(joint) === 0) setJointValue(joint, next);
}

// The frame loop spreads a queued step into single degrees: interpMs is the time
// one whole step takes, so a 5 degree step with 200 ms moves 1 degree every 40 ms.
let lastFrameMs = 0;

function animateJoints(now: number) {
  requestAnimationFrame(animateJoints);
  const dt = lastFrameMs ? Math.min(120, now - lastFrameMs) : 0;
  lastFrameMs = now;
  if (dt <= 0) return;

  for (const joint of ['arm', 'grip'] as const) {
    const state = joints[joint];
    const interp = jointInterp(joint);
    if (interp <= 0 || state.value === state.target) {
      state.acc = 0;
      continue;
    }
    state.acc += (dt * jointStep(joint)) / interp;
    const whole = Math.floor(state.acc);
    if (whole < 1) continue;
    state.acc -= whole;
    const up = state.target > state.value;
    const next = up ? Math.min(state.target, state.value + whole) : Math.max(state.target, state.value - whole);
    setJointValue(joint, Math.round(next));
  }
}

function stopJointHold(token?: string) {
  if (token !== undefined && jointHold?.token !== token) return;
  window.clearInterval(jointTimer);
  jointTimer = undefined;
  jointHold = null;
  for (const btn of jointBtns) btn.classList.remove('held');
}

for (const btn of jointBtns) {
  const joint = btn.dataset.joint as Joint;
  const dir = Number(btn.dataset.step);

  btn.addEventListener('pointerdown', (event) => {
    event.preventDefault();
    try {
      btn.setPointerCapture(event.pointerId);
    } catch {
      // Synthetic pointers have no capture target; hold/release still work.
    }
    // Only one joint moves at a time: a second finger takes over the hold.
    stopJointHold();
    jointHold = { joint, dir, token: `p${event.pointerId}` };
    btn.classList.add('held');
    stepJoint(joint, dir);
    jointTimer = window.setInterval(() => {
      const state = joints[joint];
      // While a step is still spreading out, hold the next one back; otherwise the
      // target runs away from the value the operator can see.
      if (state.value !== state.target) return;
      stepJoint(joint, dir);
    }, jointTick());
  });

  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture'] as const) {
    btn.addEventListener(type, (event) => stopJointHold(`p${event.pointerId}`));
  }

  btn.addEventListener('contextmenu', (event) => event.preventDefault());
}

// ---- wifi manager ----------------------------------------------------------
// The AP carries no control path, so this panel is the only way to move the device
// to another network. It talks to the device over HTTP when the page is served from
// the device, and over MQTT when the page is the Vercel build.

let wifi: WifiMsg | null = null;
let apOnly = false;
let scanPolls = 0;

async function api(path: string, body?: Record<string, unknown>): Promise<unknown | null> {
  try {
    const res = body
      ? await fetch(path, {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify(body),
          cache: 'no-store',
        })
      : await fetch(path, { cache: 'no-store' });
    if (!res.ok) return null;
    if (!(res.headers.get('content-type') ?? '').includes('json')) return null;
    return await res.json();
  } catch {
    // Vercel-hosted dashboard: no device on this origin, fall back to MQTT.
    return null;
  }
}

function renderWifiList(networks: WifiNetwork[]) {
  els.wifiList.replaceChildren();
  if (!networks.length) {
    const empty = document.createElement('div');
    empty.className = 'wifi-empty';
    empty.textContent = 'Belum ada hasil scan';
    els.wifiList.append(empty);
    return;
  }
  for (const net of networks) {
    const item = document.createElement('button');
    item.type = 'button';
    item.className = 'wifi-item';
    item.setAttribute('role', 'option');
    item.setAttribute('aria-selected', String(net.ssid === els.wifiSsid.value));
    const name = document.createElement('span');
    name.textContent = net.ssid || '(tanpa nama)';
    const meta = document.createElement('b');
    meta.textContent = `${net.rssi} dBm${net.secure ? ' · kunci' : ''}`;
    item.append(name, meta);
    item.addEventListener('click', () => {
      els.wifiSsid.value = net.ssid;
      for (const other of els.wifiList.querySelectorAll('.wifi-item')) {
        other.setAttribute('aria-selected', String(other === item));
      }
      els.wifiPass.focus();
    });
    els.wifiList.append(item);
  }
}

function applyWifi(w: WifiMsg) {
  wifi = w;
  const progress = w.scanning === true || w.scanFailed === true;
  els.wifiSta.textContent = w.staUp ? w.staSsid || 'tersambung' : 'tidak tersambung';
  els.wifiAp.textContent = w.apMode ? w.apSsid || 'aktif' : 'nonaktif';
  els.wifiIp.textContent = w.ip || '–';
  els.sysNet.textContent = w.staUp ? w.staSsid || 'STA' : w.apMode ? `AP ${w.apSsid}` : 'offline';
  if (Array.isArray(w.known)) renderSavedWifi(w.known, w.staUp ? w.staSsid : '');

  // An echo/state update is not a scan result; it must not blank the list a
  // sweep already produced, so only an explicit result (networks present) or a
  // failed sweep touches the list.
  if (Array.isArray(w.networks) || (progress && w.scanFailed)) renderWifiList(Array.isArray(w.networks) ? w.networks : []);
  if (progress && w.scanning) {
    els.wifiNote.textContent = 'memindai...';
    if (scanPolls++ < 12) window.setTimeout(() => void scanWifi(false), 900);
  } else if (progress && w.scanFailed) {
    scanPolls = 0;
    els.wifiNote.textContent = 'scan gagal, tekan SCAN lagi';
  } else if (Array.isArray(w.networks)) {
    scanPolls = 0;
    els.wifiNote.textContent = `${w.networks.length} jaringan`;
  }

  // AP-only means the device never reached a router: controls are unavailable by
  // design, so the panel opens and the drive view steps aside.
  const only = w.apMode && !w.staUp;
  if (only && !apOnly) {
    apOnly = true;
    document.body.classList.add('ap-only');
    openWifi();
    toast('Mode AP setup: pilih WiFi rumah di sini untuk menyambungkan rover', {
      type: 'info',
      ms: 7000,
    });
  } else if (!only && apOnly) {
    apOnly = false;
    document.body.classList.remove('ap-only');
  }
}

// Every network the device has ever joined is stored in its NVS. Only the SSIDs
// travel to the browser; a password stays on the device.
function renderSavedWifi(ssids: string[], activeSsid: string) {
  els.wifiSaved.replaceChildren();
  if (!ssids.length) {
    const empty = document.createElement('div');
    empty.className = 'saved-empty';
    empty.textContent =
      'Belum ada jaringan tersimpan. Sambungkan sekali, kredensialnya disimpan otomatis di device.';
    els.wifiSaved.append(empty);
    return;
  }
  for (const ssid of ssids) {
    const active = activeSsid !== '' && ssid === activeSsid;
    const row = document.createElement('div');
    row.className = `saved-item${active ? ' active' : ''}`;
    const name = document.createElement('span');
    name.textContent = ssid;
    const tag = document.createElement('b');
    tag.textContent = active ? 'AKTIF' : 'TERSIMPAN';
    const forget = document.createElement('button');
    forget.type = 'button';
    forget.textContent = 'LUPAKAN';
    forget.addEventListener('click', () => void forgetWifi(ssid));
    row.append(name, tag, forget);
    els.wifiSaved.append(row);
  }
}

async function forgetWifi(ssid: string) {
  const ok = await confirmDialog({
    title: 'LUPAKAN JARINGAN',
    body: `Kredensial "${ssid}" dihapus dari device. Password jaringan yang berubah cukup dihubungkan sekali lagi dengan password baru, dan simpanannya ikut diperbarui.`,
    confirmLabel: 'LUPAKAN',
    danger: true,
  });
  if (!ok) return;
  const res = await api('/api/wifi/forget', { ssid });
  if (!res) publishConfig({ wifiForget: ssid }, false);
  toast(`Kredensial ${ssid} dihapus dari device`, { type: 'warn', ms: 5000 });
}

function openWifi() {
  els.wifiModal.classList.remove('hidden');
  if (wifi) {
    applyWifi(wifi);
  } else {
    renderWifiList([]);
    renderSavedWifi([], '');
    els.wifiNote.textContent = 'tekan SCAN untuk mencari jaringan';
  }
  void refreshWifi();
}

function closeWifi() {
  els.wifiModal.classList.add('hidden');
}

// One scan in flight: the poll loop re-requests while the sweep runs.
let scanBusy = false;

async function refreshWifi() {
  if (scanBusy) return;
  const status = (await api('/api/wifi/status')) as WifiMsg | null;
  if (status) applyWifi(status);
}

async function scanWifi(force = true) {
  if (scanBusy) return;
  els.wifiNote.textContent = 'memindai...';
  scanPolls = 0;
  scanBusy = true;
  const res = (await api('/api/wifi/scan', force ? {} : undefined)) as WifiMsg | null;
  scanBusy = false;
  if (res) {
    applyWifi(res);
    return;
  }
  // No device on this origin: ask over MQTT. The retained echo/wifi (and the same
  // fields inside every echo/state) carry the result back to this panel.
  publishCmd({ wifiScan: true });
  els.wifiNote.textContent = 'memindai lewat MQTT...';
}

async function joinWifi() {
  const ssid = els.wifiSsid.value.trim();
  const pass = els.wifiPass.value;
  if (!ssid) {
    toast('SSID masih kosong', { type: 'warn' });
    return;
  }
  const ok = await confirmDialog({
    title: 'PINDAH JARINGAN',
    body: `Device akan menyambung ke "${ssid}". Sambungan MQTT terputus sebentar saat itu.`,
    confirmLabel: 'HUBUNGKAN',
  });
  if (!ok) return;
  const res = await api('/api/wifi', { ssid, pass });
  if (!res) publishConfig({ wifiSsid: ssid, wifiPass: pass }, false);
  els.wifiPass.value = '';
  toast(`Menyambung ke ${ssid}...`, { type: 'ok', ms: 5000 });
}

async function rebootDevice() {
  const ok = await confirmDialog({
    title: 'REBOOT DEVICE',
    body: 'ESP32 akan dimatikan lalu dinyalakan lagi. Sambungan MQTT terputus sekitar 5 detik.',
    confirmLabel: 'REBOOT',
  });
  if (!ok) return;
  const res = await api('/api/reboot', { confirm: true });
  if (!res) publishConfig({ reboot: true }, false);
  toast('Perintah reboot terkirim', { type: 'ok', ms: 5000 });
}

async function resetDevice() {
  const ok = await confirmDialog({
    title: 'RESET KE DEFAULT',
    body: 'Seluruh config kembali ke nilai default: tuning, kalibrasi servo, nama WiFi, dan kredensial STA. Device lalu reboot dan mencoba WiFi bawaan lagi.',
    confirmLabel: 'RESET',
    danger: true,
    requireText: 'RESET',
  });
  if (!ok) return;
  const res = await api('/api/reset', { confirm: true });
  if (!res) publishConfig({ reset: true }, false);
  toast('Reset terkirim, device akan kembali ke default', { type: 'warn', ms: 6000 });
}

els.netBtn.addEventListener('click', openWifi);
els.sysOpen.addEventListener('click', openWifi);
els.wifiClose.addEventListener('click', closeWifi);
els.wifiModal.addEventListener('pointerdown', (event) => {
  if (event.target === els.wifiModal) closeWifi();
});
els.wifiScan.addEventListener('click', () => void scanWifi(true));
els.wifiJoin.addEventListener('click', () => void joinWifi());
els.wifiReboot.addEventListener('click', () => void rebootDevice());
els.wifiReset.addEventListener('click', () => void resetDevice());
els.sysReboot.addEventListener('click', () => void rebootDevice());
els.sysReset.addEventListener('click', () => void resetDevice());

// ---- config ----------------------------------------------------------------

function buildConfigPayload(): Record<string, unknown> {
  const payload: Record<string, unknown> = {};
  for (const field of NUM_FIELDS) {
    const value = Number(field.el.value);
    if (!Number.isFinite(value)) continue;
    payload[field.key] = value;
  }
  // The burst rate is a UI idea; the device stores the period it implies.
  payload.keepaliveMs = burstMs();
  for (const field of BOOL_FIELDS) payload[field.key] = field.el.checked;
  for (const field of STR_FIELDS) payload[field.key] = field.el.value.trim();
  return payload;
}

els.cfgTurn.addEventListener('input', syncRangeLabels);
els.cfgCoast.addEventListener('input', syncRangeLabels);
els.cfgBrake.addEventListener('input', syncRangeLabels);

els.cfgApply.addEventListener('click', () => {
  // Hold incoming echoes off for a moment so a stale value cannot snap the fields back.
  configLockUntil = Date.now() + 3000;
  publishConfig(buildConfigPayload());
  toast('Config tersimpan di device', { type: 'ok' });
});

els.fbTest.addEventListener('click', () => {
  publishCmd({ fbTest: true });
  toast('Tes kirim dikirim ke device, hasilnya muncul di panel ini', { type: 'ok', ms: 4000 });
});

// Retime a live hold when the rate or the timeout moves under it.
els.cfgBurstHz.addEventListener('input', () => {
  if (sendMode === 'burst' && isActive()) syncSend();
});
els.cfgTimeout.addEventListener('input', () => {
  if (sendMode === 'single' && isActive()) syncSend();
});

els.cfgClock.addEventListener('click', () => {
  // Not retained: a stale epoch on every reconnect would keep resetting the clock.
  publishConfig({ epoch: Math.floor(Date.now() / 1000) }, false);
  toast('Jam device disetel', { type: 'ok' });
});

// ---- fullscreen ------------------------------------------------------------

els.fs.addEventListener('click', async () => {
  try {
    if (document.fullscreenElement) {
      await document.exitFullscreen();
    } else {
      await $('app').requestFullscreen({ navigationUI: 'hide' });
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

window.addEventListener('blur', stopAll);
window.addEventListener('pagehide', stopAll);
document.addEventListener('visibilitychange', () => {
  if (document.hidden) stopAll();
});

// ---- touch UX --------------------------------------------------------------
// A long press on a pad used to raise the browser's own menu and to start
// selecting the button label. Neither belongs on a controller, so both are
// suppressed. Text fields keep their menu, because paste still matters there.

document.addEventListener('contextmenu', (event) => {
  const target = event.target as HTMLElement | null;
  if (
    target &&
    (target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.isContentEditable)
  ) {
    return;
  }
  event.preventDefault();
});

// Two quick taps on the same pad must be two taps, not a zoom gesture.
document.addEventListener('dblclick', (event) => event.preventDefault());

// ---- init ------------------------------------------------------------------

const savedSpeed = store.get('echo-speed');
if (savedSpeed !== null) els.speed.value = savedSpeed;
els.speedLabel.textContent = `${els.speed.value}%`;
syncRangeLabels();
renderWifiList([]);
renderSavedWifi([], '');
renderAxes();
setSendMode(sendMode);
paintJoint('arm');
paintJoint('grip');
paintJointButtons();
requestAnimationFrame(animateJoints);
connectMqtt();

// Ask the device what it is: on the AP there is no control path at all.
void (async () => {
  const status = (await api('/api/status')) as StateMsg | null;
  if (status) {
    applyState(status);
    applyWifi({
      apMode: status.apMode,
      staUp: status.staUp,
      staSsid: status.staSsid,
      apSsid: status.apSsid,
      ip: status.ip,
      mdns: status.mdns,
    });
  }
})();
