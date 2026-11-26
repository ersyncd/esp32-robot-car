import tailwindcss from '@tailwindcss/vite';
import { defineConfig } from 'vite';

// MQTT credentials come from Vercel env vars (ECHO_MQTT_*) so they are never
// hardcoded in source. Defaults keep local dev working without config.
const env = process.env;

export default defineConfig({
  plugins: [tailwindcss()],
  build: { target: 'es2020', sourcemap: false },
  define: {
    'process.env.ECHO_MQTT_BROKER': JSON.stringify(env.ECHO_MQTT_BROKER ?? 'wss://z16bf613.ala.asia-southeast1.emqxsl.com:8084/mqtt'),
    'process.env.ECHO_MQTT_USER': JSON.stringify(env.ECHO_MQTT_USER ?? 'echo-team'),
    'process.env.ECHO_MQTT_PASS': JSON.stringify(env.ECHO_MQTT_PASS ?? '***REMOVED***')
  }
});
