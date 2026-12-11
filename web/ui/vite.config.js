import { defineConfig } from 'vite';
import { svelte } from '@sveltejs/vite-plugin-svelte';
import tailwindcss from '@tailwindcss/vite';

// `npm run dev` proxies the API to a running orchgateway-web
// (ORCHWEB_TARGET, default the test bench Raspberry Pi).
const target = process.env.ORCHWEB_TARGET || 'http://192.168.40.139';

export default defineConfig({
  plugins: [svelte(), tailwindcss()],
  build: { outDir: 'dist', emptyOutDir: true, chunkSizeWarningLimit: 600 },
  server: { proxy: { '/api': { target, changeOrigin: true } } },
});
