import { defineConfig } from 'vite'
import react from '@vitejs/plugin-react'
import { viteSingleFile } from 'vite-plugin-singlefile'
import path from 'path'
import dns from 'node:dns/promises'
import http from 'node:http'

async function resolveKiwiTarget() {
  if (process.env.KIWI_TARGET) return process.env.KIWI_TARGET
  try {
    const res = await Promise.race([
      dns.lookup('kiwi.local', { family: 4 }),
      new Promise((_, rej) => setTimeout(() => rej(new Error('timeout')), 1500))
    ])
    if (res?.address) return `http://${res.address}`
  } catch {}
  return 'http://kiwi.local'
}

// https://vite.dev/config/
export default defineConfig(async ({ command }) => {
  const isBuild = command === 'build'
  const kiwiTarget = isBuild ? 'http://kiwi.local' : await resolveKiwiTarget()
  const proxyAgent = new http.Agent({ keepAlive: false })
  const kiwiProxy = () => ({
    target: kiwiTarget,
    changeOrigin: true,
    agent: proxyAgent,
    timeout: 120000,
    proxyTimeout: 120000,
    configure: (proxy) => {
      proxy.on('proxyReq', (proxyReq) => {
        proxyReq.setHeader('Origin', kiwiTarget)
        proxyReq.removeHeader('Referer')
        proxyReq.setHeader('Connection', 'close')
      })
    },
  })

  return {
    plugins: isBuild ? [react(), viteSingleFile()] : [react()],
    resolve: isBuild
      ? {
          alias: [
            { find: '@', replacement: path.resolve(import.meta.dirname, './src') },
            { find: /^react-dom\/client$/, replacement: 'preact/compat/client' },
            { find: /^react-dom\/test-utils$/, replacement: 'preact/test-utils' },
            { find: /^react-dom$/, replacement: 'preact/compat' },
            { find: /^react\/jsx-runtime$/, replacement: 'preact/compat/jsx-runtime' },
            { find: /^react\/jsx-dev-runtime$/, replacement: 'preact/compat/jsx-dev-runtime' },
            { find: /^react$/, replacement: 'preact/compat' },
          ],
        }
      : {
          alias: [{ find: '@', replacement: path.resolve(import.meta.dirname, './src') }],
        },
    server: {
      host: true,
      port: 5173,
      proxy: {
        '/status': kiwiProxy(),
        '/face-frame': kiwiProxy(),
        '/logs': kiwiProxy(),
        '/config': kiwiProxy(),
        '/csrf': kiwiProxy(),
        '/do': kiwiProxy(),
        '/save': kiwiProxy(),
        '/animations': kiwiProxy(),
        '/animation-upload': kiwiProxy(),
        '/scan': kiwiProxy(),
        '/ota': kiwiProxy(),
        '/update': kiwiProxy(),
        '/apple-touch-icon.png': kiwiProxy(),
        '/manifest.json': kiwiProxy(),
      },
    },
    build: {
      target: 'esnext',
      assetsInlineLimit: 100000000,
      chunkSizeWarningLimit: 100000000,
      cssCodeSplit: false,
    },
  }
})
