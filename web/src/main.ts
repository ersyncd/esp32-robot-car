import './style.css';
import mqtt from 'mqtt';

type Move = 'fwd' | 'back' | 'left' | 'right' | 'stop';

interface Status {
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
}

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;

const speedEl = $<HTMLInputElement>('speed');
const speedLabel = $('speed-label');
const latEl = $('lat');
const loopEl = $('loop');
const heapEl = $('heap');
const motorL = $('motor-l');
const motorR = $('motor-r');
const uptimeEl = $('uptime');
const cmdEl = $('cmd-count');
const hostEl = $('host');
const mqttDot = $('mqtt-dot');
const mqttLabel = $('mqtt-label');

const latencies: number[] = [];
let held: Move | null = null;
let keepAlive: number | undefined;
let client: ReturnType<typeof connect> | null = null;
let connected = false;

const roundtrip = (values: number[], p: number) =>
  values.length ? values[Math.min(values.length - 1, Math.floor((p / 100) * values.length))] : NaN;

// Injected at build time by vite.config.ts (Vercel env vars ECHO_MQTT_*).
// ponytail: broker endpoint is public (EMQX Serverless) so a hardcoded fallback
// is fine; credentials could be moved to a build-only define later if rotated.
const MQTT_BROKER = process.env.ECHO_MQTT_BROKER ?? 'wss://z16bf613.ala.asia-southeast1.emqxsl.com:8084/mqtt';
const MQTT_USER = process.env.ECHO_MQTT_USER ?? 'echo-team';
const MQTT_PASS = process.env.ECHO_MQTT_PASS ?? '***REMOVED***';
const TOPIC_CMD = 'echo/cmd';
const TOPIC_STATE = 'echo/state';

function connectMqtt() {
  client = mqtt.connect(MQTT_BROKER, {
    username: MQTT_USER,
    password: MQTT_PASS,
    clientId: `echo-web-${Math.random().toString(36).slice(2)}`,
    clean: true,
    reconnectPeriod: 0, // we handle reconnection manually
  });

  client.on('connect', () => {
    console.log('[MQTT] Connected');
    connected = true;
    mqttDot.className = 'size-2 rounded-full bg-emerald-400';
    mqttLabel.textContent = 'MQTT live';
    client?.subscribe(TOPIC_STATE, { qos: 1 });
  });

  client.on('message', (topic, message) => {
    if (topic !== TOPIC_STATE) return;
    try {
      const status = JSON.parse(message.toString()) as Status;
      apply(status);
    } catch (e) {
      console.error('[MQTT] Failed to parse state:', e);
    }
  });

  client.on('error', (err) => {
    console.error('[MQTT] Error:', err.message);
    mqttDot.className = 'size-2 rounded-full bg-red-500';
    mqttLabel.textContent = 'MQTT error';
  });

  client.on('close', () => {
    console.log('[MQTT] Closed');
    connected = false;
    mqttDot.className = 'size-2 rounded-full bg-slate-600';
    mqttLabel.textContent = 'MQTT offline';
  });

  client.on('reconnect', () => {
    console.log('[MQTT] Reconnecting...');
    mqttDot.className = 'size-2 rounded-full bg-yellow-400';
    mqttLabel.textContent = 'MQTT reconnecting';
  });
}

function publishMove(move: Move) {
  if (!connected || !client) return;
  const payload = JSON.stringify({ move, speed: Number(speedEl.value) });
  client.publish(TOPIC_CMD, payload, { qos: 1 });
}

async function send(move: Move, measure = false): Promise<number | undefined> {
  const t0 = performance.now();
  publishMove(move);
  if (measure) {
    const ms = performance.now() - t0;
    latencies.push(ms);
    if (latencies.length > 20) latencies.shift();
    latEl.textContent = ms.toFixed(0);
  }
  return performance.now() - t0;
}

function startHold(move: Move) {
  held = move;
  void send(move, true);
  // Repeat command while held (device stops when no commands arrive after timeout)
  keepAlive = window.setInterval(() => held && void send(held), 400);
}

function endHold() {
  if (!held) return;
  held = null;
  window.clearInterval(keepAlive);
  publishMove('stop');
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

$('stop').addEventListener('pointerdown', () => {
  held = null;
  window.clearInterval(keepAlive);
  void send('stop', true);
});

speedEl.addEventListener('input', () => {
  speedLabel.textContent = `${speedEl.value}%`;
  if (held) void send(held);
});
speedLabel.textContent = `${speedEl.value}%`;
window.addEventListener('blur', endHold);
window.addEventListener('pagehide', endHold);

function apply(status: Status) {
  hostEl.textContent = `${status.ip || 'offline'} · ${status.rssi} dBm · ${Math.round(status.loopHz)} Hz`;
  mqttDot.className = `size-2 rounded-full ${status.mqtt ? 'bg-emerald-400' : 'bg-slate-600'}`;
  mqttLabel.textContent = status.mqtt ? 'MQTT live' : 'MQTT';
  loopEl.textContent = status.loopMaxGapMs.toFixed(0);
  heapEl.textContent = (status.heap / 1024).toFixed(0);
  motorL.textContent = String(status.left);
  motorR.textContent = String(status.right);
  uptimeEl.textContent = `uptime ${Math.floor(status.uptimeMs / 1000)}s`;
  cmdEl.textContent = `cmds ${status.cmdCount}`;
  latEl.title = `p50 ${roundtrip([...latencies].sort((a, b) => a - b), 50).toFixed(0)} ms · p95 ${roundtrip([...latencies].sort((a, b) => a - b), 95).toFixed(0)} ms`;
}

// Start MQTT connection immediately
connectMqtt();
