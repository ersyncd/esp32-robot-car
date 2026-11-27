import './style.css';
import mqtt from 'mqtt';

type Move = 'fwd' | 'back' | 'left' | 'right' | 'stop';
type Mode = 'split' | 'stick';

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
  throttle: number;
  steer: number;
  turnPct: number;
  rampStep: number;
  rampMs: number;
  brakePct: number;
  coastMs: number;
  coasting?: boolean;
  move: Move;
  arm: number;
  grip: number;
  servoStep: number;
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
  arm: number;
  grip: number;
  servoStep: number;
  telemetryMs: number;
  logMs: number;
  turnPct: number;
  rampStep: number;
  rampMs: number;
  brakePct: number;
  coastMs: number;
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
  loopHz: $('loop-hz'),
  heap: $('heap'),
  rssi: $('rssi'),
  motorL: $('motor-l'),
  motorR: $('motor-r'),
  barL: $('bar-l'),
  barR: $('bar-r'),
  speed: $<HTMLInputElement>('speed'),
  speedLabel: $('speed-label'),
  stop: $<HTMLButtonElement>('stop'),
  fs: $<HTMLButtonElement>('fs'),
  splitPad: $('split-pad'),
  stickPad: $('stick-pad'),
  coastInd: $('coast-ind'),
  thrVal: $('thr-val'),
  steerVal: $('steer-val'),
  lblUp: $('lbl-up'),
  lblDown: $('lbl-down'),
  lblLeft: $('lbl-left'),
  lblRight: $('lbl-right'),
  revThr: $<HTMLButtonElement>('rev-thr'),
  revSteer: $<HTMLButtonElement>('rev-steer'),
  stick: $('stick'),
  knob: $('knob'),
  stickThr: $('stick-thr'),
  stickSteer: $('stick-steer'),
  armLabel: $('arm-label'),
  gripLabel: $('grip-label'),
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
  cfgTurn: $<HTMLInputElement>('cfg-turn'),
  cfgTurnLabel: $('cfg-turn-label'),
  cfgRStep: $<HTMLInputElement>('cfg-rstep'),
  cfgRms: $<HTMLInputElement>('cfg-rms'),
  cfgServoStep: $<HTMLInputElement>('cfg-servo-step'),
  cfgCoast: $<HTMLInputElement>('cfg-coast'),
  cfgCoastLabel: $('cfg-coast-label'),
  cfgBrake: $<HTMLInputElement>('cfg-brake'),
  cfgBrakeLabel: $('cfg-brake-label'),
  cfgApply: $<HTMLButtonElement>('cfg-apply'),
  cfgClock: $<HTMLButtonElement>('cfg-clock'),
  viewDrive: $('view-drive'),
  viewSettings: $('view-settings'),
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
    els.mqttDot.className = 'status-dot ok';
    els.mqttLabel.textContent = 'LIVE';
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

// Split mode drives two independent axes: throttle (forward/back) and steer
// (left/right). The reverse toggles flip the sign on the way out, so the same
// pads can be remapped without touching the firmware.
let mode: Mode = store.get('echo-mode') === 'stick' ? 'stick' : 'split';
let revThr = store.get('echo-rev-thr') === '1';
let revSteer = store.get('echo-rev-steer') === '1';
type Dir = 'up' | 'down' | 'left' | 'right';

let axes = { throttle: 0, steer: 0 };
let stickVec = { dx: 0, dy: 0 };
let stickDrive = { throttle: 0, steer: 0 };
let stickPointer: number | null = null;
let keepalive: number | undefined;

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

// Throttle magnitude follows the Max speed slider; steering keeps full authority.
function recomputeAxes() {
  const cap = speedCap();
  const up = held.up.size ? 1 : 0;
  const down = held.down.size ? 1 : 0;
  const left = held.left.size ? 1 : 0;
  const right = held.right.size ? 1 : 0;
  axes.throttle = (up - down) * cap;
  axes.steer = (right - left) * 100;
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
  syncKeepalive();
  if (!isActive()) publishCmd({ throttle: 0, steer: 0 });
}

function clearHeld() {
  for (const dir of ['up', 'down', 'left', 'right'] as const) held[dir].clear();
  paintHeld();
  axes = { throttle: 0, steer: 0 };
  renderAxes();
}

function sendCurrent(measured = false) {
  if (mode === 'split') {
    publishCmd({ throttle: effThrottle(), steer: effSteer() }, measured);
  } else {
    publishCmd({ ...stickDrive }, measured);
  }
}

const isActive = () =>
  mode === 'split' ? effThrottle() !== 0 || effSteer() !== 0 : stickPointer !== null;

function syncKeepalive() {
  if (isActive()) {
    if (keepalive === undefined) {
      keepalive = window.setInterval(() => sendCurrent(), 200);
    }
  } else {
    window.clearInterval(keepalive);
    keepalive = undefined;
  }
}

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
    syncKeepalive();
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
  if (mode === 'split' && isActive()) sendCurrent(true);
  navigator.vibrate?.(8);
});

els.revSteer.addEventListener('click', () => {
  revSteer = !revSteer;
  store.set('echo-rev-steer', revSteer ? '1' : '0');
  renderAxes();
  if (mode === 'split' && isActive()) sendCurrent(true);
  navigator.vibrate?.(8);
});

// ---- mode switch -----------------------------------------------------------

function paintMode() {
  els.splitPad.classList.toggle('hidden', mode !== 'split');
  els.stickPad.classList.toggle('hidden', mode !== 'stick');
  for (const btn of document.querySelectorAll<HTMLButtonElement>('.seg-btn')) {
    btn.setAttribute('aria-selected', String(btn.dataset.mode === mode));
  }
}

function setMode(next: Mode) {
  if (next === mode) return;
  if (mode === 'stick') {
    endStick(false);
  } else {
    clearHeld();
  }
  mode = next;
  store.set('echo-mode', next);
  paintMode();
  window.clearInterval(keepalive);
  keepalive = undefined;
  // Make sure the rover is stopped while the operator switches handles.
  publishCmd({ throttle: 0, steer: 0, brake: true });
  navigator.vibrate?.(8);
}

for (const btn of document.querySelectorAll<HTMLButtonElement>('.seg-btn')) {
  btn.addEventListener('click', () => setMode(btn.dataset.mode as Mode));
}

// ---- joystick --------------------------------------------------------------
// The stick is a vector: up/down is throttle, left/right is steering. The device
// keeps the outer wheel at the throttle speed and scales the inner wheel by the
// turnPct setting, so pushing sideways with no throttle spins in place.

function paintKnob(dx: number, dy: number, radius: number) {
  els.knob.style.transform = `translate(calc(-50% + ${dx * radius}px), calc(-50% + ${dy * radius}px))`;
}

function updateStick(event: PointerEvent) {
  const rect = els.stick.getBoundingClientRect();
  const radius = rect.width * 0.34;
  let dx = (event.clientX - (rect.left + rect.width / 2)) / radius;
  let dy = (event.clientY - (rect.top + rect.height / 2)) / radius;

  const length = Math.hypot(dx, dy);
  if (length > 1) {
    dx /= length;
    dy /= length;
  }

  if (Math.hypot(dx, dy) < 0.08) {
    dx = 0;
    dy = 0;
  }

  stickVec = { dx, dy };
  paintKnob(dx, dy, radius);
  stickDrive = {
    throttle: Math.round(-dy * speedCap()),
    steer: Math.round(dx * 100),
  };
  els.stickThr.textContent = String(stickDrive.throttle);
  els.stickSteer.textContent = String(stickDrive.steer);
}

function startStick(event: PointerEvent) {
  event.preventDefault();
  stickPointer = event.pointerId;
  els.stick.setPointerCapture(event.pointerId);
  els.knob.classList.add('active');
  updateStick(event);
  sendCurrent(true);
  syncKeepalive();
}

function endStick(send = true) {
  if (stickPointer !== null) {
    try {
      els.stick.releasePointerCapture(stickPointer);
    } catch {
      // The pointer may already be gone (cancel, page hide).
    }
  }
  stickPointer = null;
  stickVec = { dx: 0, dy: 0 };
  stickDrive = { throttle: 0, steer: 0 };
  els.knob.classList.remove('active');
  els.knob.style.transform = 'translate(-50%, -50%)';
  els.stickThr.textContent = '0';
  els.stickSteer.textContent = '0';
  syncKeepalive();
  if (send) publishCmd({ throttle: 0, steer: 0 });
}

els.stick.addEventListener('pointerdown', startStick);
els.stick.addEventListener('pointermove', (event) => {
  if (event.pointerId !== stickPointer) return;
  event.preventDefault();
  updateStick(event);
});
for (const type of ['pointerup', 'pointercancel', 'lostpointercapture'] as const) {
  els.stick.addEventListener(type, (event) => {
    if (event.pointerId === stickPointer || type === 'lostpointercapture') endStick();
  });
}

// ---- stop / speed ----------------------------------------------------------

function stopAll() {
  if (mode === 'stick') endStick(false);
  clearHeld();
  stopJointHold();
  syncKeepalive();
  // brake:true skips the inertia glide; STOP is a hard stop.
  publishCmd({ throttle: 0, steer: 0, brake: true });
}

els.stop.addEventListener('pointerdown', (event) => {
  event.preventDefault();
  stopAll();
});

els.speed.addEventListener('input', () => {
  els.speedLabel.textContent = `${els.speed.value}%`;
  store.set('echo-speed', els.speed.value);
  if (mode === 'split') {
    recomputeAxes();
  } else if (stickPointer !== null) {
    stickDrive = {
      throttle: Math.round(-stickVec.dy * speedCap()),
      steer: Math.round(stickVec.dx * 100),
    };
    els.stickThr.textContent = String(stickDrive.throttle);
    els.stickSteer.textContent = String(stickDrive.steer);
  }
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
  if (view !== 'drive' || mode !== 'split' || isFormField(event)) return;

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
  syncKeepalive();
}

function onKeyUp(event: KeyboardEvent) {
  if (mode !== 'split' || isFormField(event)) return;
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

function applyTelemetry(t: Telemetry) {
  els.tObj.textContent = t.tObj === null ? '–' : `${t.tObj.toFixed(1)}°C`;
  els.tAmb.textContent = t.tAmb === null ? 'amb –' : `amb ${t.tAmb.toFixed(1)}°C`;
  els.clock.textContent = t.rtc ?? (t.rtcOk ? '–' : 'no RTC');
  els.sdState.textContent = t.sdOk ? `${t.logLines} rows` : 'no card';
  els.drops.textContent = `drops ${t.drops}`;

  seedInput(els.cfgThreshold, t.thresholdC.toFixed(1));
  seedInput(els.cfgTelemetry, String(t.telemetryMs));
  seedInput(els.cfgLog, String(t.logMs));
  seedInput(els.cfgRStep, String(t.rampStep));
  seedInput(els.cfgRms, String(t.rampMs));
  seedInput(els.cfgServoStep, String(t.servoStep));
  seedInput(els.cfgUrl, t.alertUrl);
  if (document.activeElement !== els.cfgAlert) els.cfgAlert.checked = t.alertEnabled;

  if (Date.now() >= configLockUntil && document.activeElement !== els.cfgTurn) {
    els.cfgTurn.value = String(t.turnPct);
    els.cfgTurnLabel.textContent = `${t.turnPct}%`;
  }
  if (document.activeElement !== els.cfgCoast) {
    seedInput(els.cfgCoast, String(t.coastMs));
    els.cfgCoastLabel.textContent = `${els.cfgCoast.value} ms`;
  }
  if (document.activeElement !== els.cfgBrake) {
    seedInput(els.cfgBrake, String(t.brakePct));
    els.cfgBrakeLabel.textContent = `${els.cfgBrake.value}%`;
  }

  setAlert(t.alert || Date.now() < alertUntil, t.tObj, t.thresholdC);
}

function applyState(s: StateMsg) {
  els.host.textContent = s.ip || 'offline';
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

  // A hold is stepping locally; a state echo that arrives mid-hold is older than
  // the value the operator is producing, so it must not fight the buttons.
  if (!jointHold && Number.isFinite(s.arm) && Number.isFinite(s.grip)) {
    arm = s.arm;
    grip = s.grip;
    paintJoint('arm');
    paintJoint('grip');
    paintJointButtons();
  }
}

// ---- arm & grip ------------------------------------------------------------
// Both joints are momentary buttons: one tap is one step, holding repeats. The
// step size is a device setting, so it survives a reload and a different phone.

type Joint = 'arm' | 'grip';

const JOINT_REPEAT_MS = 50;
// Locked travel, mirrored by the firmware clamps: ARM 0 (down) .. 180 (up),
// GRIP 0 (open) .. 70 (closed).
const JOINT_MAX: Record<Joint, number> = { arm: 180, grip: 70 };

let arm = 90;
let grip = 0;
let jointHold: { joint: Joint; dir: number; token: string } | null = null;
let jointTimer: number | undefined;

const jointBtns = [...document.querySelectorAll<HTMLButtonElement>('.joint-btn')];
const jointValue = (joint: Joint) => (joint === 'arm' ? arm : grip);

function paintJoint(joint: Joint) {
  const label = joint === 'arm' ? els.armLabel : els.gripLabel;
  label.textContent = `${jointValue(joint)}°`;
}

// A direction with no travel left gets dimmed, so a dead button is obvious.
function paintJointButtons() {
  for (const btn of jointBtns) {
    const joint = btn.dataset.joint as Joint;
    const value = jointValue(joint);
    btn.classList.toggle('at-limit', Number(btn.dataset.step) > 0 ? value >= JOINT_MAX[joint] : value <= 0);
  }
}

function servoStepSize(): number {
  const step = Number(els.cfgServoStep.value);
  return Number.isFinite(step) && step >= 1 ? Math.min(45, Math.round(step)) : 5;
}

function stepJoint(joint: Joint, dir: number) {
  const next = Math.max(0, Math.min(JOINT_MAX[joint], jointValue(joint) + dir * servoStepSize()));
  if (next === jointValue(joint)) return;
  if (joint === 'arm') arm = next;
  else grip = next;
  paintJoint(joint);
  paintJointButtons();
  // An arm/grip-only message leaves the motors untouched on the device.
  publishCmd({ [joint]: next });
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
    jointTimer = window.setInterval(() => stepJoint(joint, dir), JOINT_REPEAT_MS);
  });

  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture'] as const) {
    btn.addEventListener(type, (event) => stopJointHold(`p${event.pointerId}`));
  }

  btn.addEventListener('contextmenu', (event) => event.preventDefault());
}

// ---- config ----------------------------------------------------------------

els.cfgTurn.addEventListener('input', () => {
  els.cfgTurnLabel.textContent = `${els.cfgTurn.value}%`;
});

els.cfgCoast.addEventListener('input', () => {
  els.cfgCoastLabel.textContent = `${els.cfgCoast.value} ms`;
});

els.cfgBrake.addEventListener('input', () => {
  els.cfgBrakeLabel.textContent = `${els.cfgBrake.value}%`;
});

els.cfgApply.addEventListener('click', () => {
  configLockUntil = Date.now() + 3000;
  publishConfig({
    thresholdC: Number(els.cfgThreshold.value),
    telemetryMs: Number(els.cfgTelemetry.value),
    logMs: Number(els.cfgLog.value),
    turnPct: Number(els.cfgTurn.value),
    rampStep: Number(els.cfgRStep.value),
    rampMs: Number(els.cfgRms.value),
    servoStep: Number(els.cfgServoStep.value),
    coastMs: Number(els.cfgCoast.value),
    brakePct: Number(els.cfgBrake.value),
    alertEnabled: els.cfgAlert.checked,
    alertUrl: els.cfgUrl.value.trim(),
  });
});

els.cfgClock.addEventListener('click', () => {
  // Not retained: a stale epoch on every reconnect would keep resetting the clock.
  publishConfig({ epoch: Math.floor(Date.now() / 1000) }, false);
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

// ---- touch UX --------------------------------------------------------------
// A long press on a pad used to raise the browser's own menu and to start
// selecting the button label. Neither belongs on a controller, so both are
// suppressed. Text fields keep their menu, because paste still matters there.

document.addEventListener('contextmenu', (event) => {
  const target = event.target as HTMLElement | null;
  if (target && (target.tagName === 'INPUT' || target.tagName === 'TEXTAREA' || target.isContentEditable)) {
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
els.cfgCoastLabel.textContent = `${els.cfgCoast.value} ms`;
els.cfgBrakeLabel.textContent = `${els.cfgBrake.value}%`;
renderAxes();
paintJoint('arm');
paintJoint('grip');
paintJointButtons();
paintMode();
connectMqtt();