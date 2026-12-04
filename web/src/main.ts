import './style.css';
import mqtt from 'mqtt';

type Move = 'fwd' | 'back' | 'left' | 'right' | 'stop';
type Joint = 'arm' | 'grip';
type Dir = 'up' | 'down' | 'left' | 'right';

interface TuningFields {
  thresholdC: number;
  telemetryMs: number;
  logMs: number;
  /** SD logging switch; off means the rover drives without touching the card. */
  logEnabled: boolean;
  turnPct: number;
  rampStepPwm: number;
  rampMs: number;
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
  /** logDDMMYYYYNN.csv written by this boot; empty when no card is mounted. */
  logFile?: string;
  apMode: boolean;
  staUp: boolean;
  staSsid: string;
  drops?: number;
  // Firebase result of the most recent upload, straight from the device.
  team: string;
  fbCode: number;
  /** "diterima" | "ditolak" | "error server" | ... as the device read the status code. */
  fbVerdict?: string;
  fbMsg: string;
  fbBody: string;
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
  logFile?: string;
  alert: boolean;
  heap: number;
  rssi: number;
  drops: number;
}

/** One entry of echo/log's file listing. */
interface LogFileInfo {
  name: string;
  size: number;
}

/** A stored CSV row, parsed. A missing reading arrives as null. */
interface LogRow {
  time: string;
  tObj: number | null;
  tAmb: number | null;
  move: string;
  arm: number;
  grip: number;
  alert: boolean;
}

interface LogListMsg {
  type: 'list';
  sdOk: boolean;
  current: string;
  lines: number;
  files: LogFileInfo[];
}

interface LogChunkMsg {
  type: 'chunk';
  file: string;
  offset?: number;
  next?: number;
  size?: number;
  eof?: boolean;
  data?: string;
  error?: string;
}

interface LogDeletedMsg {
  type: 'deleted';
  file: string;
  ok: boolean;
}

type LogMsg = LogListMsg | LogChunkMsg | LogDeletedMsg;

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
  /** True when the setup AP has no password, which is how it ships. */
  apOpen?: boolean;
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
  robotDot: $('robot-dot'),
  robotLabel: $('robot-label'),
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
  viewLog: $('view-log'),

  // Settings: tuning inputs, all of them persisted on the device.
  cfgTurn: $<HTMLInputElement>('cfg-turn'),
  cfgTurnLabel: $('cfg-turn-label'),
  cfgRstep: $<HTMLInputElement>('cfg-rstep'),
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
  cfgLogEnabled: $<HTMLInputElement>('cfg-log-enabled'),
  logCurrent: $('log-current'),
  logLiveRows: $('log-live-rows'),
  logFetch: $<HTMLButtonElement>('log-fetch'),
  logReload: $<HTMLButtonElement>('log-reload'),
  logProgress: $('log-progress'),
  logChart: $('log-chart'),
  logChartInfo: $('log-chart-info'),
  logFiles: $('log-files'),
  logSetupFiles: $('log-setup-files'),
  logSetupFile: $('log-setup-file'),
  logSetupRows: $('log-setup-rows'),
  logSetupState: $('log-setup-state'),
  logOpen: $<HTMLButtonElement>('log-open'),
  logRefresh: $<HTMLButtonElement>('log-refresh'),
  logStatus: $('log-status'),
  logRows: $('log-rowlist'),
  logRowCount: $('log-row-count'),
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
  cfgBurstMs: $<HTMLInputElement>('cfg-burstms'),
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
  fbVerdict: $('fb-verdict'),
  fbKind: $('fb-kind'),
  fbOk: $('fb-ok'),
  fbAge: $('fb-age'),
  fbMsg: $('fb-msg'),
  fbHttp: $('fb-http'),
  fbSentBody: $('fb-sent-body'),
  fbLive: $('fb-live'),
  fbLiveAge: $('fb-live-age'),
  fbTest: $<HTMLButtonElement>('fb-test'),
  fbHotspot: $<HTMLInputElement>('fb-hotspot'),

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
// Log listing, CSV chunks and delete results. Published by the device's worker task.
const TOPIC_LOG = 'echo/log';

// The endpoint the firmware ships with, used only until the device reports its own
// through echo/config. The browser probe needs the same URL the device PATCHes.
const FB_URL_FALLBACK =
  'https://garudaoperationiot-default-rtdb.asia-southeast1.firebasedatabase.app/missions/team07.json';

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
// Fields the operator has edited but not applied yet. Focus used to be the only shield,
// so a value typed and then left (tab away, click another field) was snapped back to the
// device's value by the next state echo, before the Save button was ever pressed.
const dirtyFields = new Set<HTMLInputElement>();
let alertUntil = 0;
// Last time the device published state. The ROBOT chip goes dark once it stops.
let lastStateAt = 0;
const ROBOT_STALE_MS = 6000;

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
    els.mqttLabel.textContent = 'MQTT LIVE';
    client?.subscribe(TOPIC_STATE, { qos: 0 });
    client?.subscribe(TOPIC_TELEMETRY, { qos: 0 });
    client?.subscribe(TOPIC_ALERT, { qos: 1 });
    // Retained, so the WiFi panel has data even before anyone opens it.
    client?.subscribe(TOPIC_WIFI, { qos: 0 });
    client?.subscribe(TOPIC_LOG, { qos: 0 });
    // One time sync per session, so the device's RTC and the CSV timestamps follow the
    // browser's clock after every reconnect. Not retained: a stale epoch would keep
    // resetting the clock on each connect.
    publishConfig({ epoch: Math.floor(Date.now() / 1000) }, false);
    // The LOG tab shows what is on the card; refresh the listing on every session.
    requestLogList();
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
    } else if (topic === TOPIC_LOG) {
      applyLog(payload as LogMsg);
    }
  });

  client.on('error', (err) => {
    console.error('[mqtt]', err.message);
    els.mqttDot.className = 'status-dot bad';
    els.mqttLabel.textContent = 'MQTT ERR';
  });

  client.on('close', () => {
    connected = false;
    els.mqttDot.className = 'status-dot';
    els.mqttLabel.textContent = 'MQTT OFF';
  });
}

// ---- views -----------------------------------------------------------------

type ViewName = 'drive' | 'settings' | 'log';

let view: ViewName = 'drive';

function showView(name: ViewName) {
  view = name;
  const drive = name === 'drive';
  els.viewDrive.classList.toggle('hidden', !drive);
  els.viewSettings.classList.toggle('hidden', name !== 'settings');
  els.viewLog.classList.toggle('hidden', name !== 'log');

  for (const tab of document.querySelectorAll<HTMLButtonElement>('[data-view]')) {
    tab.setAttribute('aria-selected', String(tab.dataset.view === name));
  }
  // A drive that stays latched while another tab is open would be a bug.
  if (!drive) stopAll();
  // Opening the tab is the moment the card contents matter, so ask once per visit.
  if (name === 'log') requestLogList();
}

for (const tab of document.querySelectorAll<HTMLButtonElement>('[data-view]')) {
  tab.addEventListener('click', () => showView(tab.dataset.view as ViewName));
}

// ---- setup sub-tabs --------------------------------------------------------
// The Setup page carries a lot of panels, so they are grouped into categories: one
// is visible at a time and the page stops stretching far down the screen.

const subPanes = [...document.querySelectorAll<HTMLElement>('[data-pane]')];

function showSubTab(name: string) {
  for (const pane of subPanes) pane.classList.toggle('hidden', pane.dataset.pane !== name);
  for (const btn of document.querySelectorAll<HTMLButtonElement>('.subtab-btn')) {
    btn.setAttribute('aria-selected', String(btn.dataset.sub === name));
  }
}

for (const btn of document.querySelectorAll<HTMLButtonElement>('.subtab-btn')) {
  btn.addEventListener('click', () => showSubTab(btn.dataset.sub ?? 'kendali'));
}
showSubTab('kendali');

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

// BURST repeats the command every X ms while a pad is held. The same period is
// stored on the device as keepaliveMs, so one knob keeps both ends agreed.
const burstMs = () => num(els.cfgBurstMs, 200, 50, 1000);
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
  if (dirtyFields.has(input)) return;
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
  { key: 'rampStepPwm', el: els.cfgRstep },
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
  { key: 'logEnabled', el: els.cfgLogEnabled },
];

const STR_FIELDS: { key: keyof TuningFields; el: HTMLInputElement }[] = [
  { key: 'alertUrl', el: els.cfgUrl },
  { key: 'apSsid', el: els.cfgApSsid },
  { key: 'apPass', el: els.cfgApPass },
];

// An edit marks its field, and only the Save button clears the mark, so every field can
// sit half-finished for as long as the operator needs. Seeding writes values straight to
// `.value` and fires no event, so it never marks a field by itself.
function trackEdits(el: HTMLInputElement) {
  const mark = () => dirtyFields.add(el);
  el.addEventListener('input', mark);
  el.addEventListener('change', mark);
}
for (const field of NUM_FIELDS) trackEdits(field.el);
for (const field of BOOL_FIELDS) trackEdits(field.el);
for (const field of STR_FIELDS) trackEdits(field.el);
trackEdits(els.cfgBurstMs);

function syncRangeLabels() {
  // turnPct is a signed percent on the device; the panel shows it as a multiplier.
  els.cfgTurnLabel.textContent = `${(Number(els.cfgTurn.value) / 100).toFixed(1)}×`;
  els.cfgCoastLabel.textContent = `${els.cfgCoast.value} ms`;
  els.cfgBrakeLabel.textContent = `${els.cfgBrake.value}%`;
}

function seedTuning(t: Partial<TuningFields>) {
  for (const field of NUM_FIELDS) {
    const value = t[field.key];
    if (typeof value !== 'number' || !Number.isFinite(value)) continue;
    if (field.el.type === 'range') {
      if (!dirtyFields.has(field.el) && document.activeElement !== field.el) {
        field.el.value = String(value);
      }
      continue;
    }
    seedInput(field.el, String(value));
  }
  // keepaliveMs is the same period the burst panel asks for.
  if (typeof t.keepaliveMs === 'number' && t.keepaliveMs > 0) {
    seedInput(els.cfgBurstMs, String(clamp(Math.round(t.keepaliveMs), 50, 1000)));
  }
  for (const field of BOOL_FIELDS) {
    const value = t[field.key];
    if (typeof value !== 'boolean') continue;
    if (!dirtyFields.has(field.el) && document.activeElement !== field.el) {
      field.el.checked = value;
    }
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
  // The threshold decides which stored rows are marked, so it follows the device.
  if (typeof t.thresholdC === 'number' && t.thresholdC > 0) logThreshold = t.thresholdC;
  if (t.logFile) {
    logCurrentName = t.logFile;
    els.logCurrent.textContent = t.logFile;
    els.logSetupFile.textContent = t.logFile;
  }
  logCurrentLines = t.logLines;
  els.logLiveRows.textContent = `${t.logLines} baris`;
  els.logSetupRows.textContent = String(t.logLines);
  els.logSetupState.textContent = t.sdOk ? (t.rtcOk ? 'kartu ok · RTC ok' : 'kartu ok · RTC mati') : 'tanpa kartu';
  seedTuning(t);
  setAlert(t.alert || Date.now() < alertUntil, t.tObj, t.thresholdC);
  maybeSendHotspot(t);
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

// Falls back when the device predates fbVerdict: the same reading as its classifyAlert().
// A 2xx means the server stored the write, 401/403 means it answered but refused, and a
// 5xx (or a code of 0, meaning no reply at all) means the write did not land.
function verdictFor(code: number): string {
  if (code <= 0) return 'gagal kirim';
  if (code >= 200 && code < 300) return 'diterima';
  if (code === 401 || code === 403) return 'ditolak';
  if (code >= 500) return 'error server';
  return 'permintaan salah';
}

function applyFirebase(s: StateMsg) {
  const sent = s.fbSent ?? 0;
  const ok = s.fbOk ?? 0;
  const code = s.fbCode ?? 0;
  const recent = sent > 0;
  const age = Math.round((s.fbAgeMs ?? 0) / 1000);

  // Timestamp the device's own threshold write on this browser's clock, so the hotspot
  // fallback can tell whether the device already went to Firebase for the current event.
  // A device too old to report fbKind leaves this alone and the fallback covers it.
  if (s.fbSent && s.fbKind === 'alert') {
    devAttemptAt = Date.now() - (s.fbAgeMs ?? 0);
    devAttemptCode = code;
    devAttemptBody = s.fbBody ?? '';
  }

  els.fbTeam.textContent = s.team || 'team07';
  els.fbCode.textContent = recent ? (code > 0 ? String(code) : 'tanpa balasan') : '–';
  els.fbVerdict.textContent = recent ? s.fbVerdict || verdictFor(code) : '–';
  els.fbKind.textContent = recent && s.fbKind ? FB_KIND[s.fbKind] ?? s.fbKind : '–';
  els.fbOk.textContent = `${ok} / ${sent}`;
  els.fbAge.textContent = recent ? `${age} s lalu` : '–';
  els.fbMsg.textContent = recent ? s.fbMsg || '(badan balasan kosong)' : 'belum ada kiriman';
  els.fbSentBody.textContent = s.fbBody || '–';

  // The same result, one line, on the drive view: no status code means the request
  // never got an answer, a code means a server did answer.
  els.fbLive.textContent = !recent ? '–' : code > 0 ? String(code) : 'gagal';
  els.fbLiveAge.textContent = recent ? `${verdictFor(code)} · ${ok}/${sent}` : 'belum kirim';

  // TERKIRIM: an HTTP answer came back, so the packet left the device and a
  // server replied. SERVER: that answer was a 2xx, meaning the write was stored.
  els.fbDotSent.className = `fb-dot${!recent ? '' : code > 0 ? ' ok' : ' warn'}`;
  els.fbDotServer.className = `fb-dot${
    !recent ? '' : code >= 200 && code < 300 ? ' ok' : ' bad'
  }`;
}

// ---- hotspot write ----------------------------------------------------------
// The panitia dashboard reads one key per mission flag, and the >=45 C event is the
// `hotspot` key. Measured against a column-locked rule set on a database of the same
// shape, a PATCH that carries any key beyond those mission columns is refused with
// "401 Permission denied" and the hotspot flag never lands, so both senders here put
// exactly one key on the wire: {"hotspot":true}. PATCH merges, so score/phase/logs on
// our node survive; PUT would wipe them.
//
// The device goes first, and this panel is the fallback: the device holds its MQTT TLS
// session and the second handshake to Firebase dies allocating memory ("X509 -
// Allocation of memory failed"), so its own PATCH often cannot reach the server's rules.
// The panel gives the device FB_HOTSPOT_GRACE_MS to report its attempt, then writes the
// same key itself and retries until one write is accepted. It never waits for its own
// 45 C reading: the device's crossing is the trigger, and the panel only covers for a
// device that cannot deliver.

const FB_HOTSPOT_GRACE_MS = 4000;  // let the device's own PATCH go first
const FB_HOTSPOT_RESEND_MS = 5000;  // the organiser's write window is short

let hotspotAbove = false;
let hotspotSinceMs = 0;  // this browser's clock at the rising edge past the threshold
let hotspotSentMs = 0;
let hotspotDelivered = false;
let hotspotLastVerdict = '';
// The device's last Firebase attempt and its status code, on this browser's clock.
let devAttemptAt = 0;
let devAttemptCode = 0;
let devAttemptBody = '';  // what the device reported sending

async function sendHotspotFromBrowser(value: boolean) {
  const url = els.cfgUrl.value.trim() || FB_URL_FALLBACK;
  const head = `PATCH ${url}`;
  els.fbHttp.textContent = `${head}\nmengirim {"hotspot":${value}}...`;
  try {
    const res = await fetch(url, {
      method: 'PATCH',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ hotspot: value }),
    });
    const body = await res.text();
    const verdict = verdictFor(res.status);
    hotspotDelivered = res.ok;
    els.fbHttp.textContent =
      `${head}\nHTTP ${res.status} ${res.statusText} · ${verdict}\n` +
      (body.trim() || '(badan balasan kosong)');
    // A refused write repeats every few seconds while the object stays hot. One toast per
    // verdict keeps the screen readable without hiding the change.
    if (verdict !== hotspotLastVerdict) {
      hotspotLastVerdict = verdict;
      toast(`hotspot ${verdict} · HTTP ${res.status}`, {
        type: res.ok ? 'ok' : 'error',
        ms: 4000,
      });
    }
  } catch (err) {
    hotspotDelivered = false;
    els.fbHttp.textContent = `${head}\ngagal: ${String(err)}`;
    if (hotspotLastVerdict !== 'gagal jaringan') {
      hotspotLastVerdict = 'gagal jaringan';
      toast('hotspot gagal: browser tidak menjangkau server', { type: 'error', ms: 4000 });
    }
  }
}

// The device triggers the write and this panel only covers for it: the object going past
// the threshold starts the event, the device's own attempt gets FB_HOTSPOT_GRACE_MS to
// report a 2xx, and a reported failure (or no report at all) hands the write to the
// browser, which retries every FB_HOTSPOT_RESEND_MS until the server accepts one. The
// object dropping back below the threshold re-arms it for the next hotspot.
function maybeSendHotspot(t: Telemetry) {
  const above = t.alert || (typeof t.tObj === 'number' && t.tObj >= t.thresholdC);
  if (!above) {
    hotspotAbove = false;
    hotspotDelivered = false;
    hotspotLastVerdict = '';
    return;
  }
  const now = Date.now();
  if (!hotspotAbove) {
    hotspotAbove = true;
    hotspotSinceMs = now;
    hotspotSentMs = 0;
  }
  if (hotspotDelivered) return;

  if (devAttemptAt >= hotspotSinceMs) {
    // The device has been to Firebase for this event. A 2xx counts only when the body it
    // reported actually carried the hotspot key: firmware older than the hotspot-only body
    // PATCHes its own extra keys, and a 200 on that stores junk beside the mission columns
    // while hotspot stays false. Anything else, including a code of 0 for no reply, leaves
    // the write ours to make.
    if (devAttemptCode >= 200 && devAttemptCode < 300 && devAttemptBody.includes('hotspot')) {
      hotspotDelivered = true;
      els.fbHttp.textContent = `PATCH oleh ESP32 · HTTP ${devAttemptCode} · diterima\ndashboard tidak perlu mengirim`;
      return;
    }
  } else if (now - hotspotSinceMs < FB_HOTSPOT_GRACE_MS) {
    return;  // the device has not had its turn yet
  }

  if (hotspotSentMs && now - hotspotSentMs < FB_HOTSPOT_RESEND_MS) return;
  hotspotSentMs = now;
  // This path is the safety net for a real event, so it always asks for true.
  void sendHotspotFromBrowser(true);
}

function applyState(s: StateMsg) {
  els.host.textContent = s.mdns || s.ip || 'offline';
  // The MQTT chip is this browser's socket to the broker; the ROBOT chip is the
  // ESP32 still publishing state. A device that stops talking is offline even while
  // the broker session stays up.
  lastStateAt = performance.now();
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
  if (typeof s.thresholdC === 'number' && s.thresholdC > 0) logThreshold = s.thresholdC;
  if (s.logFile) {
    logCurrentName = s.logFile;
    els.logCurrent.textContent = s.logFile;
    els.logSetupFile.textContent = s.logFile;
  }

  seedTuning(s);
  applyFirebase(s);

  syncJointFromDevice('arm', s.arm);
  syncJointFromDevice('grip', s.grip);
}

// ---- arm & grip ------------------------------------------------------------
// One tap is one step, holding repeats every jointTickMs. ARM and GRIP carry
// separate step sizes, and each walks its travel one degree at a time so it never
// jumps the whole step at once.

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
const jointDegMs = (joint: Joint) =>
  joint === 'arm' ? num(els.cfgAInterp, 20, 0, 200) : num(els.cfgGInterp, 20, 0, 200);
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
  // A per-degree interval of 0 lands the whole step at once; otherwise the frame
  // loop walks it one degree at a time.
  if (jointDegMs(joint) === 0) setJointValue(joint, next);
}

// The frame loop walks a queued step one degree at a time: degMs is the time a
// single degree takes, so 20 ms/degree moves a 5 degree step in about 100 ms.
let lastFrameMs = 0;

function animateJoints(now: number) {
  requestAnimationFrame(animateJoints);
  const dt = lastFrameMs ? Math.min(120, now - lastFrameMs) : 0;
  lastFrameMs = now;
  if (dt <= 0) return;

  for (const joint of ['arm', 'grip'] as const) {
    const state = joints[joint];
    const degMs = jointDegMs(joint);
    if (degMs <= 0 || state.value === state.target) {
      state.acc = 0;
      continue;
    }
    state.acc += dt / degMs;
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
  els.wifiAp.textContent = w.apMode
    ? `${w.apSsid || 'aktif'}${w.apOpen ? ' · terbuka' : ''}`
    : 'nonaktif';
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
// travel to the browser; a password stays on the device, so tapping a saved row can
// connect with the stored password and no typing at all — the only practical way to
// reach a network that does not broadcast its SSID.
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
    row.className = `saved-item${active ? ' active' : ''}${active ? '' : ' tappable'}`;
    const name = document.createElement('span');
    name.textContent = ssid;
    const tag = document.createElement('b');
    tag.textContent = active ? 'AKTIF' : 'KETUK';
    const forget = document.createElement('button');
    forget.type = 'button';
    forget.textContent = 'LUPAKAN';
    forget.addEventListener('click', (event) => {
      event.stopPropagation();  // the row itself connects; forgetting must not
      void forgetWifi(ssid);
    });
    row.append(name, tag, forget);
    if (!active) row.addEventListener('click', () => void connectSavedWifi(ssid));
    els.wifiSaved.append(row);
  }
}

// One tap on a saved network: the password never leaves the device, so the request
// carries the SSID only and the firmware looks the credential up in NVS.
async function connectSavedWifi(ssid: string) {
  els.wifiSsid.value = ssid;
  els.wifiPass.value = '';
  await joinWifi();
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
    body: pass
      ? `Device akan menyambung ke "${ssid}". Sambungan MQTT terputus sebentar saat itu.`
      : `Device akan menyambung ke "${ssid}" memakai password yang tersimpan di device. Sambungan MQTT terputus sebentar saat itu.`,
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
  // The device comes back on its defaults, so nothing typed in the panel still counts.
  dirtyFields.clear();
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

// ---- stored log ------------------------------------------------------------
// The device keeps one CSV per boot (logDDMMYYYYNN.csv, in the card root) and serves it
// over echo/log in 1024-byte chunks, so a long run never has to fit in one MQTT message:
// the tab asks for the next slice only after the previous one has parsed.

const LOG_ROW_LIMIT = 6000; // rows held in memory; a longer run keeps its tail
const LOG_RENDER_LIMIT = 300; // rows painted at once, newest first
const LOG_MAX_CHUNKS = 600; // ~600 kB per fetch, which is many hours of logging
const LOG_CHUNK_TIMEOUT_MS = 5000;

let logFiles: LogFileInfo[] = [];
let logCurrentName = '';
let logCurrentLines = 0;
let logLoadedName = '';
let logRows: LogRow[] = [];
let logPartial = '';
let logOffset = 0;
let logSize = 0;
let logChunks = 0;
let logTimeout = 0;
let logThreshold = 45;

function requestLogList() {
  publishCmd({ logList: true });
}

function parseCsvNumber(text: string): number | null {
  if (!text) return null;
  const value = Number(text);
  return Number.isFinite(value) ? value : null;
}

/** Appends a chunk to the row table, keeping a line split across chunks intact. */
function ingestLogChunk(text: string) {
  logPartial += text;
  const lines = logPartial.split('\n');
  logPartial = lines.pop() ?? '';
  for (const raw of lines) {
    const line = raw.trim();
    if (!line || line.startsWith('timestamp')) continue; // the single header row
    const parts = line.split(',');
    if (parts.length < 8) continue;
    logRows.push({
      time: parts[0] ?? '',
      tObj: parseCsvNumber(parts[1] ?? ''),
      tAmb: parseCsvNumber(parts[2] ?? ''),
      move: parts[3] || '–',
      arm: Number(parts[5]) || 0,
      grip: Number(parts[6]) || 0,
      alert: parts[7] === '1',
    });
  }
  if (logRows.length > LOG_ROW_LIMIT) logRows = logRows.slice(-LOG_ROW_LIMIT);
}

/** A row counts as hot when the device latched it or the reading itself is at the limit. */
function logRowHot(row: LogRow): boolean {
  return row.alert || (row.tObj !== null && row.tObj >= logThreshold);
}

function loadLog(name: string) {
  if (!connected) {
    toast('MQTT belum tersambung', { type: 'warn' });
    return;
  }
  logLoadedName = name;
  logRows = [];
  logPartial = '';
  logOffset = 0;
  logSize = 0;
  logChunks = 0;
  els.logProgress.textContent = 'memuat 0%';
  renderLogFiles();
  renderLogRows();
  renderLogChart();
  publishCmd({ logRead: name, logOffset: 0 });
  armLogTimeout();
}

function armLogTimeout() {
  window.clearTimeout(logTimeout);
  logTimeout = window.setTimeout(() => {
    els.logProgress.textContent = `berhenti di ${logRows.length} baris (device tidak menjawab)`;
    renderLogRows();
    renderLogChart();
  }, LOG_CHUNK_TIMEOUT_MS);
}

function applyLog(msg: LogMsg) {
  if (msg.type === 'list') {
    logFiles = Array.isArray(msg.files) ? msg.files : [];
    logCurrentName = msg.current || '';
    logCurrentLines = msg.lines ?? 0;
    els.logCurrent.textContent = logCurrentName || (msg.sdOk ? '–' : 'tanpa kartu');
    els.logLiveRows.textContent = `${logCurrentLines} baris`;
    els.logSetupFile.textContent = logCurrentName || '–';
    els.logSetupRows.textContent = String(logCurrentLines);
    els.logSetupState.textContent = msg.sdOk ? 'kartu ok' : 'tanpa kartu';
    els.logStatus.textContent = `${logFiles.length} file di kartu`;
    renderLogFiles();
    // Opening the tab shows today's run without another tap.
    if (!logLoadedName && logCurrentName && view === 'log') loadLog(logCurrentName);
    return;
  }

  if (msg.type === 'deleted') {
    toast(`${msg.file} ${msg.ok ? 'dihapus' : 'gagal dihapus'}`, { type: msg.ok ? 'ok' : 'error' });
    if (msg.ok && msg.file === logLoadedName) {
      logLoadedName = '';
      logRows = [];
      logPartial = '';
      els.logProgress.textContent = 'siap';
      renderLogRows();
      renderLogChart();
    }
    requestLogList();
    return;
  }

  // Chunk. A late slice of a file the operator already moved past is dropped.
  if (msg.file !== logLoadedName) return;
  window.clearTimeout(logTimeout);
  if (msg.error) {
    els.logProgress.textContent = `gagal: ${msg.error}`;
    return;
  }
  ingestLogChunk(msg.data ?? '');
  logOffset = msg.next ?? logOffset;
  logSize = msg.size ?? logSize;
  logChunks++;
  const percent = logSize ? Math.min(100, Math.round((logOffset / logSize) * 100)) : 100;
  if (msg.eof) {
    els.logProgress.textContent = `${logRows.length} baris · ${percent}%`;
  } else if (logChunks >= LOG_MAX_CHUNKS) {
    els.logProgress.textContent = `${logRows.length} baris (dipotong di ${Math.round(logOffset / 1024)} kB)`;
  } else {
    els.logProgress.textContent = `memuat ${percent}%`;
    publishCmd({ logRead: logLoadedName, logOffset });
    armLogTimeout();
  }
  renderLogRows();
  renderLogChart();
}

async function removeLog(name: string) {
  const ok = await confirmDialog({
    title: 'HAPUS FILE LOG',
    body: `${name} akan dihapus dari kartu SD. Data di dalamnya tidak bisa dikembalikan.`,
    confirmLabel: 'HAPUS',
    danger: true,
  });
  if (!ok) return;
  publishCmd({ logDelete: name });
}

function sizeText(bytes: number): string {
  if (bytes >= 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
  if (bytes >= 1024) return `${(bytes / 1024).toFixed(1)} kB`;
  return `${bytes} B`;
}

function renderLogFiles() {
  const paint = (host: HTMLElement) => {
    host.replaceChildren();
    if (!logFiles.length) {
      const empty = document.createElement('div');
      empty.className = 'log-empty';
      empty.textContent = 'belum ada file';
      host.append(empty);
      return;
    }
    for (const file of logFiles) {
      const item = document.createElement('div');
      item.className = 'log-item';
      if (file.name === logLoadedName) item.classList.add('active');
      const open = document.createElement('button');
      open.type = 'button';
      open.className = 'log-open-btn';
      const name = document.createElement('span');
      name.textContent = file.name;
      const meta = document.createElement('b');
      meta.textContent = `${sizeText(file.size)}${file.name === logCurrentName ? ' · aktif' : ''}`;
      open.append(name, meta);
      open.addEventListener('click', () => loadLog(file.name));
      const del = document.createElement('button');
      del.type = 'button';
      del.className = 'log-del';
      del.textContent = 'HAPUS';
      del.addEventListener('click', () => void removeLog(file.name));
      item.append(open, del);
      host.append(item);
    }
  };
  paint(els.logFiles);
  paint(els.logSetupFiles);
}

function renderLogRows() {
  els.logRows.replaceChildren();
  els.logRowCount.textContent = logRows.length
    ? `${logRows.length} baris${logLoadedName ? ` · ${logLoadedName}` : ''}`
    : '';
  if (!logRows.length) {
    const empty = document.createElement('div');
    empty.className = 'log-empty';
    empty.textContent = 'belum ada data dimuat';
    els.logRows.append(empty);
    return;
  }
  const cell = (text: string, className: string) => {
    const el = document.createElement('span');
    el.className = className;
    el.textContent = text;
    return el;
  };
  let shown = 0;
  for (let i = logRows.length - 1; i >= 0 && shown < LOG_RENDER_LIMIT; i--, shown++) {
    const row = logRows[i];
    const hot = logRowHot(row);
    const line = document.createElement('div');
    line.className = hot ? 'log-line hot' : 'log-line';
    line.append(
      cell(row.time || '–', 'log-t'),
      cell(row.tObj === null ? '–' : `${row.tObj.toFixed(1)}°`, 'log-o'),
      cell(row.tAmb === null ? '–' : `${row.tAmb.toFixed(1)}°`, 'log-a'),
      cell(row.move, 'log-m'),
      cell(`${row.arm}°/${row.grip}°`, 'log-j'),
    );
    if (hot) line.append(cell(`≥ ${logThreshold}°`, 'log-flag'));
    els.logRows.append(line);
  }
  if (logRows.length > shown) {
    const more = document.createElement('div');
    more.className = 'log-empty';
    more.textContent = `+${logRows.length - shown} baris lebih lama tidak digambar`;
    els.logRows.append(more);
  }
}

/** Temperature trace: one filled series for the object, a thin line for ambient, and a
 *  dashed marker at the alert threshold with the rows that crossed it dotted in red. */
function renderLogChart() {
  els.logChart.replaceChildren();
  const rows = logRows.filter((row) => row.tObj !== null || row.tAmb !== null);
  if (rows.length < 2) {
    els.logChartInfo.textContent = rows.length ? 'butuh minimal 2 titik' : 'belum ada data';
    return;
  }

  const W = 600;
  const H = 160;
  const padTop = 12;
  const padBottom = 16;
  const innerH = H - padTop - padBottom;

  // One sample per pixel column at most, so a long run draws fast and stays readable.
  const step = Math.max(1, Math.ceil(rows.length / W));
  const sample: LogRow[] = [];
  for (let i = 0; i < rows.length; i += step) sample.push(rows[i]);
  if (sample[sample.length - 1] !== rows[rows.length - 1]) sample.push(rows[rows.length - 1]);

  const values = sample.flatMap((row) => [row.tObj, row.tAmb]).filter((v): v is number => v !== null);
  values.push(logThreshold);
  let min = Math.min(...values);
  let max = Math.max(...values);
  if (max - min < 4) {
    // A flat trace still needs to show the threshold in frame.
    min -= 1;
    max += 1;
  }
  const span = max - min;
  const x = (i: number) => (i / (sample.length - 1)) * W;
  const y = (value: number) => padTop + (1 - (value - min) / span) * innerH;

  const path = (pick: (row: LogRow) => number | null) => {
    let d = '';
    let open = false;
    sample.forEach((row, i) => {
      const value = pick(row);
      if (value === null) {
        open = false;
        return;
      }
      d += `${open ? 'L' : 'M'}${x(i).toFixed(1)} ${y(value).toFixed(1)}`;
      open = true;
    });
    return d;
  };

  const objPath = path((row) => row.tObj);
  const ambPath = path((row) => row.tAmb);
  const areaPath = objPath ? `${objPath}L${W} ${y(min)}L0 ${y(min)}Z` : '';
  const thresholdY = y(logThreshold);

  const dots: string[] = [];
  sample.forEach((row, i) => {
    if (row.tObj !== null && row.tObj >= logThreshold) {
      dots.push(`<circle class="log-dot" cx="${x(i).toFixed(1)}" cy="${y(row.tObj).toFixed(1)}" r="3" />`);
    }
  });

  els.logChart.innerHTML = `
    <svg viewBox="0 0 ${W} ${H}" preserveAspectRatio="none" role="img" aria-label="Grafik suhu tersimpan">
      <defs>
        <linearGradient id="logFill" x1="0" y1="0" x2="0" y2="1">
          <stop offset="0%" stop-color="var(--thr)" stop-opacity="0.42" />
          <stop offset="100%" stop-color="var(--thr)" stop-opacity="0" />
        </linearGradient>
      </defs>
      <line class="log-grid" x1="0" y1="${padTop}" x2="${W}" y2="${padTop}" />
      <line class="log-grid" x1="0" y1="${(padTop + H - padBottom) / 2}" x2="${W}" y2="${(padTop + H - padBottom) / 2}" />
      <line class="log-grid" x1="0" y1="${H - padBottom}" x2="${W}" y2="${H - padBottom}" />
      <line class="log-thr" x1="0" y1="${thresholdY.toFixed(1)}" x2="${W}" y2="${thresholdY.toFixed(1)}" />
      ${areaPath ? `<path class="log-area" d="${areaPath}" fill="url(#logFill)" />` : ''}
      ${ambPath ? `<path class="log-amb" d="${ambPath}" vector-effect="non-scaling-stroke" />` : ''}
      ${objPath ? `<path class="log-obj" d="${objPath}" vector-effect="non-scaling-stroke" />` : ''}
      ${dots.join('')}
    </svg>
    <span class="log-axis top">${max.toFixed(1)}°</span>
    <span class="log-axis bottom">${min.toFixed(1)}°</span>
    <span class="log-axis thr">${logThreshold.toFixed(1)}° ambang</span>`;

  const hot = logRows.filter(logRowHot).length;
  const first = logRows[0]?.time ?? '';
  const last = logRows[logRows.length - 1]?.time ?? '';
  els.logChartInfo.textContent =
    `${logRows.length} baris · ${first.slice(11) || first} → ${last.slice(11) || last}` +
    (hot ? ` · ${hot} baris ≥ ${logThreshold}°` : '');
}

// ---- config ----------------------------------------------------------------

function buildConfigPayload(): Record<string, unknown> {
  const payload: Record<string, unknown> = {};
  for (const field of NUM_FIELDS) {
    const value = Number(field.el.value);
    if (!Number.isFinite(value)) continue;
    payload[field.key] = value;
  }
  // The burst period travels to the device as keepaliveMs.
  payload.keepaliveMs = burstMs();
  for (const field of BOOL_FIELDS) payload[field.key] = field.el.checked;
  for (const field of STR_FIELDS) payload[field.key] = field.el.value.trim();
  return payload;
}

els.cfgTurn.addEventListener('input', syncRangeLabels);
els.cfgCoast.addEventListener('input', syncRangeLabels);
els.cfgBrake.addEventListener('input', syncRangeLabels);

els.cfgApply.addEventListener('click', () => {
  // Hold incoming echoes off for a moment so a stale value cannot snap the fields back
  // while the device applies what was just sent.
  configLockUntil = Date.now() + 3000;
  publishConfig(buildConfigPayload());
  // Nothing is pending any more; from here the device's own echo owns the fields.
  dirtyFields.clear();
  toast('Config tersimpan di device', { type: 'ok' });
});

els.fbTest.addEventListener('click', () => {
  publishCmd({ fbTest: true });
  const value = els.fbHotspot.checked;
  void sendHotspotFromBrowser(value);
  toast(`hotspot: ESP32 dan browser sama-sama kirim {"hotspot":${value}}`, {
    type: 'ok',
    ms: 4000,
  });
});

// Retime a live hold when the burst period or the timeout moves under it.
els.cfgBurstMs.addEventListener('input', () => {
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

// ---- stored log controls ---------------------------------------------------

els.logFetch.addEventListener('click', () => {
  if (!logCurrentName) {
    toast('Belum ada file aktif, daftar dulu', { type: 'warn' });
    requestLogList();
    return;
  }
  loadLog(logCurrentName);
});
els.logReload.addEventListener('click', () => requestLogList());
els.logRefresh.addEventListener('click', () => requestLogList());
els.logOpen.addEventListener('click', () => showView('log'));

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
// The device publishes state at least every 5 s; 6 s without one is offline.
window.setInterval(() => {
  const fresh = lastStateAt !== 0 && performance.now() - lastStateAt < ROBOT_STALE_MS;
  els.robotDot.className = `status-dot${fresh ? ' ok' : ''}`;
  els.robotLabel.textContent = fresh ? 'ROBOT LIVE' : 'ROBOT OFF';
}, 1000);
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
