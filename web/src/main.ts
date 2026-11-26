import './style.css';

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

const roundtrip = (values: number[], p: number) =>
  values.length ? values[Math.min(values.length - 1, Math.floor((p / 100) * values.length))] : NaN;

async function send(move: Move, measure = false): Promise<number | undefined> {
  const t0 = performance.now();
  try {
    const res = await fetch('/api/cmd', {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ move, speed: Number(speedEl.value) }),
      signal: AbortSignal.timeout(1500)
    });
    if (!res.ok) throw new Error(String(res.status));
    if (measure) {
      const ms = performance.now() - t0;
      latencies.push(ms);
      if (latencies.length > 20) latencies.shift();
      latEl.textContent = ms.toFixed(0);
    }
    return performance.now() - t0;
  } catch {
    latEl.textContent = '×';
    return undefined;
  }
}

function startHold(move: Move) {
  held = move;
  void send(move, true);
  // The device stops itself when commands stop arriving; repeat while the finger is down.
  keepAlive = window.setInterval(() => held && void send(held), 400);
}

function endHold() {
  if (!held) return;
  held = null;
  window.clearInterval(keepAlive);
  const body = JSON.stringify({ move: 'stop', speed: Number(speedEl.value) });
  void fetch('/api/cmd', { method: 'POST', headers: { 'content-type': 'application/json' }, body, keepalive: true }).catch(() => {});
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

async function poll() {
  try {
    const res = await fetch('/api/status', { signal: AbortSignal.timeout(1500) });
    apply((await res.json()) as Status);
  } catch {
    hostEl.textContent = 'device unreachable';
    mqttDot.className = 'size-2 rounded-full bg-red-500';
  }
  window.setTimeout(poll, 1000);
}

void poll();
