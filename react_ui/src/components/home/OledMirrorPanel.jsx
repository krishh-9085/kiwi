import React, { useState, useEffect, useRef } from 'react'
import { Sparkles } from '../Icons'

export default function OledMirrorPanel({ connected, getBaseUrl, compact = false, bento = false }) {
  const [live, setLive] = useState(Boolean(bento))
  const [inView, setInView] = useState(true)
  const canvasRef = useRef(null)
  const imgDataRef = useRef(null)

  useEffect(() => {
    const el = canvasRef.current
    if (!el || typeof IntersectionObserver === 'undefined') return
    const obs = new IntersectionObserver(
      (entries) => {
        if (entries[0]) setInView(entries[0].isIntersecting)
      },
      { threshold: 0.05 }
    )
    obs.observe(el)
    return () => obs.disconnect()
  }, [live])

  useEffect(() => {
    if (!live || !connected || !inView) return
    let active = true
    let inFlight = false
    let timer = null
    let ctrl = null

    const drawFrame = (bytes) => {
      const canvas = canvasRef.current
      if (!canvas || !bytes || bytes.length < 1024) return
      const ctx = canvas.getContext('2d')
      if (!ctx) return
      if (!imgDataRef.current) {
        imgDataRef.current = ctx.createImageData(128, 64)
      }
      const img = imgDataRef.current
      const data = img.data
      for (let y = 0; y < 64; y++) {
        const pageOffset = (y >> 3) * 128
        const bitMask = 1 << (y & 7)
        for (let x = 0; x < 128; x++) {
          const on = (bytes[pageOffset + x] & bitMask) !== 0
          const idx = (y * 128 + x) * 4
          if (on) {
            data[idx] = 56
            data[idx + 1] = 189
            data[idx + 2] = 248
            data[idx + 3] = 255
          } else {
            data[idx] = 7
            data[idx + 1] = 10
            data[idx + 2] = 16
            data[idx + 3] = 255
          }
        }
      }
      ctx.putImageData(img, 0, 0)
    }

    let lastGen = 0

    const poll = async () => {
      if (!active || inFlight || document.hidden) {
        if (active) timer = setTimeout(poll, 300)
        return
      }
      inFlight = true
      ctrl = new AbortController()
      const timeoutId = setTimeout(() => ctrl?.abort(), 1400)
      try {
        const base = typeof getBaseUrl === 'function' ? getBaseUrl() : ''
        const qs = lastGen ? `?gen=${lastGen}` : ''
        const res = await fetch(`${base}/face-frame${qs}`, {
          signal: ctrl.signal,
          cache: 'no-store'
        })
        const nextGen = Number(res.headers.get('X-Frame-Gen') || 0)
        if (Number.isFinite(nextGen) && nextGen > 0) {
          lastGen = nextGen
        }
        if (res.status === 204) return
        if (res.ok && active) {
          const buf = new Uint8Array(await res.arrayBuffer())
          drawFrame(buf)
        }
      } catch {
        // ignore transient polling errors
      } finally {
        clearTimeout(timeoutId)
        inFlight = false
        if (active) timer = setTimeout(poll, 260)
      }
    }

    poll()
    return () => {
      active = false
      if (timer) clearTimeout(timer)
      if (ctrl) ctrl.abort()
    }
  }, [live, connected, inView, getBaseUrl])

  if (bento) {
    return (
      <div className="u25 u6 u94 u79 u95 u30 u54">
        <div className="u96 u79 u97 u0 u1 u33" style={{ borderRadius: '15px' }}>
          <canvas
            ref={canvasRef}
            width={128}
            height={64}
            style={{
              width: '100%',
              aspectRatio: '2 / 1',
              imageRendering: 'pixelated',
              borderRadius: '4px',
              display: 'block',
              opacity: connected ? 1 : 0.25
            }}
          />
        </div>
      </div>
    )
  }

  return (
    <div style={{
      background: 'var(--card-subtle)',
      border: '1px solid var(--border-light)',
      borderRadius: '14px',
      padding: compact ? '10px 12px' : '10px 14px',
      marginBottom: compact ? '0' : '12px'
    }}>
      <div className="u0 u1 u5 u7">
        <span className="u14 u1 u8 u23 u3 u4">
          <Sparkles size={12} color="#38BDF8" />
          <span>Live OLED Mirror (PSRAM)</span>
        </span>
        <button
          type="button"
          className="flux-hit-btn"
          disabled={!connected}
          onClick={() => setLive((v) => !v)}
          style={{
            padding: '4px 10px',
            borderRadius: '999px',
            border: `1px solid ${live && connected ? 'rgba(56, 189, 248, 0.45)' : 'var(--border-light)'}`,
            background: live && connected ? 'rgba(56, 189, 248, 0.14)' : 'var(--card-white)',
            color: live && connected ? '#38BDF8' : 'var(--text-muted)',
            fontSize: '10px',
            fontWeight: 800,
            fontFamily: 'inherit',
            cursor: connected ? 'pointer' : 'not-allowed'
          }}
        >
          {live && connected ? 'LIVE · ON' : 'Preview'}
        </button>
      </div>
      {live && (
        <div className="u55 u96 u98 u79 u97 u0 u33">
          <canvas
            ref={canvasRef}
            width={128}
            height={64}
            className="u30 u99 u37"
            style={{ maxWidth: '256px', aspectRatio: '2 / 1', imageRendering: 'pixelated' }}
          />
        </div>
      )}
    </div>
  )
}
