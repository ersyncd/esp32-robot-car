import tailwindcss from '@tailwindcss/vite';
import { defineConfig } from 'vite';

// Inner loop: `pnpm dev` proxies /api to the device (override with ECHO_DEVICE).
const device = process.env.ECHO_DEVICE ?? 'http://echo.local';

export default defineConfig({
  plugins: [tailwindcss()],
  server: {
    host: true,
    proxy: { '/api': { target: device, changeOrigin: true } }
  },
  build: { target: 'es2020', sourcemap: false }
});
