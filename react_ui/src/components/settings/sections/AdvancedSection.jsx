import React, { useState } from 'react'
import { Key, ChevronDown } from '../../Icons'
import WakeSlider from '../../ui/WakeSlider'
import { API_KEY_FIELDS, VAD_FIELDS } from '../providers'
import { subPanelStyle, SettingRow, SecretField } from '../fields'

const ENDPOINT_FIELDS = [
  { name: 'llmurl', label: 'Gemini LLM Endpoint' },
  { name: 'groqurl', label: 'Groq LLM Endpoint' },
  { name: 'orurl', label: 'OpenRouter LLM Endpoint' },
  { name: 'orttsurl', label: 'OpenRouter TTS Endpoint' },
  { name: 'stturl', label: 'Sarvam STT Endpoint' },
  { name: 'groqstturl', label: 'Groq STT Endpoint' },
  { name: 'ttsurl', label: 'Sarvam TTS Endpoint' },
  { name: 'geminittsurl', label: 'Gemini TTS Endpoint' },
  { name: 'fishurl', label: 'Fish Audio Endpoint' }
]

export default function AdvancedSection({ form, setField, handleChange, isDirty }) {
  const [showAllKeys, setShowAllKeys] = useState(false)
  const [showVad, setShowVad] = useState(true)

  return (
    <>
      <div className="flux-white-card">
        <div className="flux-card-header">
          <span className="flux-card-title">
            <Key size={16} />
            <span>All API Keys</span>
          </span>
          <label className="flux-toggle flux-toggle-sm">
            <input type="checkbox" checked={showAllKeys} onChange={(e) => setShowAllKeys(e.target.checked)} />
            <span className="flux-toggle-slider" />
            <span className="u23 u13 u2">Reveal All</span>
          </label>
        </div>

        <div className="flux-grid-autofit">
          {API_KEY_FIELDS.map((field) => (
            <SecretField
              key={field.name}
              id={`cfg-${field.name}`}
              name={field.name}
              label={field.label}
              value={form[field.name]}
              isDirty={isDirty(field.name)}
              forceReveal={showAllKeys}
              onChange={(v) => setField(field.name, v)}
              onClear={() => setField(field.name, '')}
              placeholder={field.placeholder}
            />
          ))}
        </div>
      </div>

      <div className="flux-white-card">
        <div className="flux-card-header">
          <span className="flux-card-title">
            <span>Custom Endpoints &amp; VAD</span>
          </span>
        </div>

        <div className="flux-grid-2 u48">
          {ENDPOINT_FIELDS.map((ep) => (
            <SettingRow key={ep.name} id={`cfg-${ep.name}`} label={ep.label} compactLabel>
              <input
                id={`cfg-${ep.name}`}
                type="url"
                name={ep.name}
                value={form[ep.name]}
                onChange={handleChange}
                className="flux-field-input flux-field-input-card"
              />
            </SettingRow>
          ))}
        </div>

        <div style={subPanelStyle}>
          <button
            type="button"
            onClick={() => setShowVad((v) => !v)}
            className="u30 u0 u1 u5 u7 u29 u26 u44 u9 u4 u17"
          >
            <span className="u27 u3">Adaptive Voice Detection (VAD)</span>
            <span className="u14 u1 u8 u18 u2 u13">
              <span>{form.stt_trail_ms} ms</span>
              <ChevronDown
                size={14}
                style={{ transform: showVad ? 'rotate(180deg)' : 'rotate(0deg)', transition: 'transform 0.16s ease' }}
              />
            </span>
          </button>

          {showVad && (
            <div className="flux-grid-2 u53 u87 u73 u41">
              {VAD_FIELDS.map((v) => {
                const numVal = Number(form[v.name])
                const dispVal = v.decimals > 0 ? numVal.toFixed(v.decimals) : Math.round(numVal)
                return (
                  <div key={v.name}>
                    <div className="u0 u5 u23 u40 u8">
                      <span className="u13 u2">{v.label}</span>
                      <strong className="u4 u51 u22">{dispVal}{v.unit ? ` ${v.unit}` : ''}</strong>
                    </div>
                    <WakeSlider
                      value={numVal}
                      min={v.min}
                      max={v.max}
                      step={v.step}
                      bars={32}
                      height={44}
                      restHeight={10}
                      gap={3}
                      fillColor="var(--slider-fill)"
                      trackColor="var(--slider-track)"
                      crestColor="#38BDF8"
                      onChange={(nextVal) => {
                        const normalized = v.decimals > 0 ? Number(nextVal.toFixed(v.decimals)) : Math.round(nextVal)
                        setField(v.name, normalized)
                      }}
                      ariaLabel={v.label}
                    />
                    <span className="u19 u2 u37 u117">{v.hint}</span>
                  </div>
                )
              })}
            </div>
          )}
        </div>
      </div>
    </>
  )
}
