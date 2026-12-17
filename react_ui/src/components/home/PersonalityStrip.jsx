import React from 'react'
import { Sparkles } from '../Icons'
import { PERSONALITY_PRESETS, getPersonalityMeta } from '../../data/personalities'

export default function PersonalityStrip({ currentPersonality, onSelect, compact = false }) {
  const activeMeta = getPersonalityMeta(currentPersonality)

  return (
    <div style={{
      background: 'var(--card-subtle)',
      border: '1px solid var(--border-light)',
      borderRadius: '12px',
      padding: compact ? '8px 10px' : '9px 11px',
      marginBottom: compact ? '0' : '12px'
    }}>
      <div className="u0 u5 u1 u40 u7">
        <span className="u14 u1 u28 u24 u50 u2 u56 u46">
          <Sparkles size={11} color={activeMeta.accent} />
          <span>Personality</span>
        </span>
        <span style={{
          fontSize: '9.5px',
          fontWeight: 800,
          padding: '2px 7px',
          borderRadius: '999px',
          background: activeMeta.bgTint,
          color: activeMeta.accent
        }}>
          {activeMeta.label} · {activeMeta.badge}
        </span>
      </div>
      <div className="flux-chip-row">
        {PERSONALITY_PRESETS.map((p) => {
          const active = currentPersonality === p.id
          return (
            <button
              key={p.id}
              type="button"
              onClick={() => onSelect(p.id)}
              style={{
                padding: compact ? '4px 10px' : '4px 11px',
                borderRadius: '999px',
                background: active ? p.bgTint : 'var(--card-white)',
                border: active ? `1px solid ${p.accent}` : '1px solid var(--border-light)',
                color: active ? p.accent : 'var(--text-dark)',
                fontSize: '11px',
                fontWeight: active ? 800 : 600,
                fontFamily: 'inherit',
                cursor: 'pointer',
                whiteSpace: 'nowrap',
                flexShrink: 0,
                transition: 'all 0.14s ease'
              }}
            >
              {p.label}
            </button>
          )
        })}
      </div>
    </div>
  )
}
