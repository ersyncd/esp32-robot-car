import tailwindcss from '@tailwindcss/vite';
import { existsSync, readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { defineConfig } from 'vite';

// Broker credentials come from the environment (ECHO_MQTT_*) so none of them live in
// source. A local build falls back to the git-ignored src/secrets.h the firmware already
// uses; a Vercel build has neither and needs the variables set in the project settings.
function secretsHeader(): string {
  for (const candidate of ['../src/secrets.h', 'src/secrets.h']) {
    const path = resolve(process.cwd(), candidate);
    if (existsSync(path)) return readFileSync(path, 'utf8');
  }
  return '';
}

const secrets = secretsHeader();

function defineFrom(name: string, fallback: string): string {
  const fromEnv = process.env[name];
  if (fromEnv) return fromEnv;
  const match = new RegExp(`^#define\\s+${name}\\s+"([^"]*)"`, 'm').exec(secrets);
  return match?.[1] ?? fallback;
}

const mqttPass = defineFrom('ECHO_MQTT_PASS', '');
if (!mqttPass) {
  console.warn('[vite] ECHO_MQTT_PASS is empty, the built dashboard cannot log in to the broker');
}

export default defineConfig({
  plugins: [tailwindcss()],
  build: { target: 'es2020', sourcemap: false },
  define: {
    'process.env.ECHO_MQTT_BROKER': JSON.stringify(
      process.env.ECHO_MQTT_BROKER ?? 'wss://z16bf613.ala.asia-southeast1.emqxsl.com:8084/mqtt'
    ),
    'process.env.ECHO_MQTT_USER': JSON.stringify(defineFrom('ECHO_MQTT_USER', 'echo-team')),
    'process.env.ECHO_MQTT_PASS': JSON.stringify(mqttPass)
  }
});
