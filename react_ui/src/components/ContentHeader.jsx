import React, { useState, useRef, useEffect } from 'react'
import { Globe, Power } from './Icons'
import { Tooltip } from './Tooltip'
import ThemeToggle from './ThemeToggle'

function formatProviderBadge(p) {
  const k = String(p || '').toLowerCase()
  if (k === 'fish' || k === 'fishaudio') return 'Fish Audio'
  if (k === 'gnani_realtime') return 'Gnani RT'
  if (k === 'azure') return 'Azure'
  if (k === 'gnani') return 'Gnani'
  if (k === 'gemini') return 'Gemini'
  if (k === 'groq') return 'Groq'
  if (k === 'sarvam') return 'Sarvam'
  return p
}

export default function ContentHeader({
  status,
  config,
  connected,
  robotHost,
  onSetRobotHost,
  onRestart,
  restartConfirm,
  theme,
  onToggleTheme
}) {
  const [editingHost, setEditingHost] = useState(false)
  const [inputHost, setInputHost] = useState(robotHost)
  const hostInputRef = useRef(null)

  useEffect(() => {
    if (editingHost) {
      hostInputRef.current?.focus()
    }
  }, [editingHost])

  const handleHostSubmit = (e) => {
    e.preventDefault()
    let h = inputHost.trim()
    if (h && !h.startsWith('http://') && !h.startsWith('https://')) {
      h = 'http://' + h
    }
    onSetRobotHost(h)
    setEditingHost(false)
  }

  const apBadge = status?.host || config?.host || (config?.hostname ? `${config.hostname}.local` : null) || config?.apSSID || 'kiwi.local'
  const llmBadge = formatProviderBadge(config?.llm?.provider || config?.llmProvider || status?.llm || 'Groq')
  const sttBadge = formatProviderBadge(config?.stt?.provider || config?.sttProvider || status?.stt || 'Sarvam')
  const ttsBadge = formatProviderBadge(config?.tts?.provider || config?.ttsProvider || status?.tts || 'Sarvam')

  return (
    <header className="flux-header">
      {/* Title Block */}
      <div className="flux-header-title-block">
        <h1 className="flux-main-title">Kiwi Robot Console</h1>
        <p className="flux-main-subtitle">
          Autonomous companion telemetry, live animatronics & voice controls
        </p>
      </div>

      {/* Right Tools: Live Telemetry Badges & Host Switcher */}
      <div className="flux-header-tools">
        {/* Connection Status Pill */}
        <div className="flux-pill-chip">
          <span
            aria-hidden="true"
            style={{
              width: '8px', height: '8px', borderRadius: '50%',
              background: connected ? '#10B981' : '#F43F5E',
              boxShadow: connected ? '0 0 8px rgba(16, 185, 129, 0.6)' : 'none',
              display: 'inline-block'
            }}
          />
          <span style={{ fontSize: '11px', fontWeight: 800 }}>
            {connected ? 'ONLINE' : 'OFFLINE'}
          </span>
        </div>

        {/* AI & Telemetry Chips */}
        <div className="flux-pill-chip" style={{ color: 'var(--text-muted)' }}>
          <span>LLM:</span>
          <strong style={{ color: 'var(--text-dark)', textTransform: 'capitalize' }}>{llmBadge}</strong>
        </div>

        <div className="flux-pill-chip" style={{ color: 'var(--text-muted)' }}>
          <span>STT:</span>
          <strong style={{ color: 'var(--text-dark)', textTransform: 'capitalize' }}>{sttBadge}</strong>
        </div>

        <div className="flux-pill-chip" style={{ color: 'var(--text-muted)' }}>
          <span>TTS:</span>
          <strong style={{ color: 'var(--text-dark)', textTransform: 'capitalize' }}>{ttsBadge}</strong>
        </div>

        {/* Target Host Switcher */}
        {editingHost ? (
          <form onSubmit={handleHostSubmit} style={{ display: 'flex', gap: '6px', alignItems: 'center' }}>
            <input
              ref={hostInputRef}
              type="text"
              value={inputHost}
              maxLength={120}
              aria-label="Robot host URL"
              onChange={(e) => setInputHost(e.target.value)}
              placeholder="e.g. kiwi.local"
              style={{
                padding: '6px 12px', fontSize: '12px', width: '150px',
                borderRadius: '999px', border: '1px solid var(--border-light)',
                background: 'var(--card-white)', color: 'var(--text-dark)'
              }}
            />
            <button type="submit" className="flux-btn" style={{ padding: '6px 12px', fontSize: '11px', minHeight: '36px' }}>
              Set
            </button>
            <button
              type="button"
              className="flux-hit-btn"
              onClick={() => setEditingHost(false)}
              aria-label="Cancel host change"
              style={{ background: 'transparent', border: 'none', cursor: 'pointer', padding: '4px 6px', color: 'var(--text-muted)' }}
            >
              ✕
            </button>
          </form>
        ) : (
          <Tooltip title="Target Host">
            <button
              type="button"
              onClick={() => { setInputHost(robotHost); setEditingHost(true) }}
              className="flux-pill-chip"
              style={{ cursor: 'pointer' }}
            >
              <Globe size={13} color="var(--text-muted)" />
              <span>{robotHost || apBadge}</span>
            </button>
          </Tooltip>
        )}

        {/* Animated Lightbulb Theme Toggle */}
        <Tooltip title={theme === 'dark' ? 'Switch to Light Mode' : 'Switch to Dark Mode'}>
          <ThemeToggle
            isDark={theme === 'dark'}
            onToggle={onToggleTheme}
            className="flux-hit-btn"
            style={{ width: '34px', height: '34px' }}
          />
        </Tooltip>

        {/* Restart Kiwi (two-tap confirm) */}
        <Tooltip title={restartConfirm ? 'Tap again to restart' : 'Restart Kiwi'}>
          <button
            type="button"
            onClick={onRestart}
            className="flux-header-btn flux-hit-btn"
            aria-label={restartConfirm ? 'Tap again to restart' : 'Restart Kiwi'}
            style={restartConfirm ? { borderColor: '#EF4444', color: '#EF4444', background: 'rgba(239,68,68,0.12)' } : undefined}
          >
            <Power size={13} color={restartConfirm ? '#EF4444' : 'var(--text-muted)'} />
          </button>
        </Tooltip>
      </div>
    </header>
  )
}
