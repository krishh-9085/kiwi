import React from 'react'
import { Sparkles } from '../../Icons'
import { PERSONALITY_PRESETS, getPersonalityMeta } from '../../../data/personalities'
import { fieldLabelStyle } from '../fields'

export default function PersonalitySection({ form, handleChange, onSelectPersonality }) {
  const activePersonaMeta = getPersonalityMeta(form.personality)

  return (
    <div className="flux-white-card">
      <div className="flux-card-header u0 u5 u1 u7 u12">
        <span className="flux-card-title">
          <Sparkles size={16} />
          <span>Personality</span>
        </span>
        <span
          style={{
            fontSize: '10.5px',
            fontWeight: 800,
            padding: '3px 9px',
            borderRadius: '999px',
            background: activePersonaMeta.bgTint,
            color: activePersonaMeta.accent
          }}
        >
          {activePersonaMeta.label} · {activePersonaMeta.badge}
        </span>
      </div>

      <div className="u48">
        <div style={{ ...fieldLabelStyle, marginBottom: '8px', fontWeight: 600 }}>Preset Mode</div>
        <div className="u63 u7" style={{ gridTemplateColumns: 'repeat(auto-fit, minmax(128px, 1fr))' }}>
          {PERSONALITY_PRESETS.map((p) => {
            const active = form.personality === p.id
            return (
              <button
                key={p.id}
                type="button"
                onClick={() => onSelectPersonality(p.id)}
                style={{
                  textAlign: 'left',
                  padding: '9px 11px',
                  borderRadius: '12px',
                  background: active ? p.bgTint : 'var(--card-subtle)',
                  border: active ? `1.5px solid ${p.accent}` : '1px solid var(--border-light)',
                  cursor: 'pointer',
                  fontFamily: 'inherit',
                  display: 'flex',
                  flexDirection: 'column',
                  gap: '2px',
                  transition: 'all 0.14s ease'
                }}
              >
                <span style={{ fontSize: '12.5px', fontWeight: 800, color: active ? p.accent : 'var(--text-dark)' }}>
                  {p.label}
                </span>
                <span className="u24 u13 u2">{p.badge}</span>
              </button>
            )
          })}
        </div>
      </div>

      <div>
        <label htmlFor="cfg-prompt" style={{ ...fieldLabelStyle, marginBottom: '6px', fontWeight: 600 }}>
          {form.personality === 'custom' ? 'Custom System Prompt' : `System Prompt (${activePersonaMeta.label} Template)`}
        </label>
        <textarea
          id="cfg-prompt"
          name="prompt"
          rows={4}
          maxLength={1500}
          value={form.prompt}
          onChange={handleChange}
          placeholder="You are Kiwi, an autonomous companion robot..."
          className="flux-field-input u83"
          style={{ resize: 'vertical', lineHeight: 1.5, minHeight: '96px' }}
        />
        <small className="u37 u76 u2 u11">
          Switch live above or by voice (&quot;Kiwi savage mode on&quot;, &quot;serious mode me aao&quot;). Editing text switches to Custom.
        </small>
      </div>
    </div>
  )
}
