import React, { useState } from 'react'
import { Brain, Mic, Volume2 } from '../../Icons'
import WakeSlider from '../../ui/WakeSlider'
import {
  PROVIDERS,
  providerOptions,
  STT_LANG_OPTIONS,
  REPLY_LANG_OPTIONS,
  CHAT_HIST_OPTIONS
} from '../providers'
import { subPanelStyle, Select } from '../fields'

const PACE_PRESETS = [
  { val: 0.85, lbl: 'Slow 0.85x' },
  { val: 1.0, lbl: 'Normal 1.0x' },
  { val: 1.15, lbl: 'Brisk 1.15x' },
  { val: 1.25, lbl: 'Fast 1.25x' }
]

export default function AiModelsSection({
  form,
  setField,
  handleChange,
  clearDirty,
  onTriggerAction,
  onToast
}) {
  const [customFishVoice, setCustomFishVoice] = useState(false)
  const [customOrModel, setCustomOrModel] = useState(false)

  const sttProv = PROVIDERS.stt[form.sttprovider] || PROVIDERS.stt.sarvam
  const llmProv = PROVIDERS.llm[form.llmprovider] || PROVIDERS.llm.gemini
  const ttsProv = PROVIDERS.tts[form.ttsprovider] || PROVIDERS.tts.gnani
  const ttsVoices = (ttsProv.voicesByModel && ttsProv.voicesByModel[form[ttsProv.modelField]]) || ttsProv.voices
  const fishVoices = PROVIDERS.tts.fish.voices

  return (
    <div className="flux-white-card" style={{ display: 'flex', flexDirection: 'column', gap: '14px' }}>
      <div className="flux-card-header" style={{ marginBottom: 0 }}>
        <span className="flux-card-title">
          <Brain size={16} />
          <span>AI Models &amp; Voice</span>
        </span>
      </div>

      {/* 1. STT */}
      <div style={subPanelStyle}>
        <h3 className="u27 u3 u4 u47" style={{ display: 'flex', alignItems: 'center', gap: '6px' }}>
          <Mic size={14} /> <span>Speech-to-Text (STT)</span>
        </h3>
        <div className="flux-grid-2">
          <Select id="cfg-sttprovider" name="sttprovider" label="STT PROVIDER" value={form.sttprovider} onChange={handleChange} options={providerOptions('stt')} />
          <Select id={`cfg-${sttProv.modelField}`} name={sttProv.modelField} label="MODEL" value={form[sttProv.modelField]} onChange={handleChange} options={sttProv.models} />
          <Select id="cfg-sttlang" name="sttlang" label="STT LANGUAGE" value={form.sttlang} onChange={handleChange} options={STT_LANG_OPTIONS} />
        </div>
      </div>

      {/* 2. LLM */}
      <div style={subPanelStyle}>
        <h3 className="u27 u3 u4 u47" style={{ display: 'flex', alignItems: 'center', gap: '6px' }}>
          <Brain size={14} /> <span>AI Intelligence (LLM)</span>
        </h3>
        <div className="flux-grid-2">
          <Select id="cfg-llmprovider" name="llmprovider" label="LLM PROVIDER" value={form.llmprovider} onChange={handleChange} options={providerOptions('llm')} />
          {form.llmprovider === 'openrouter' ? (
            <>
              <Select
                id="cfg-ormodel-sel"
                name="ormodel_select"
                label="MODEL"
                value={
                  customOrModel
                    ? '__custom__'
                    : (llmProv.models.some((m) => m.val === form.ormodel && m.val !== '__custom__')
                      ? form.ormodel
                      : '__custom__')
                }
                onChange={(e) => {
                  const sel = e.target.value
                  if (sel === '__custom__') setCustomOrModel(true)
                  else {
                    setCustomOrModel(false)
                    setField('ormodel', sel)
                  }
                }}
                options={llmProv.models}
              />
              {(customOrModel || !llmProv.models.some((m) => m.val === form.ormodel && m.val !== '__custom__')) && (
                <div style={{ gridColumn: '1 / -1' }}>
                  <label htmlFor="cfg-ormodel-custom" className="u35 u3 u2 u46">CUSTOM OPENROUTER MODEL ID</label>
                  <input
                    id="cfg-ormodel-custom"
                    type="text"
                    value={form.ormodel}
                    onChange={(e) => setField('ormodel', e.target.value)}
                    placeholder="e.g. nvidia/nemotron-3.5-lightning:free"
                    className="flux-input"
                  />
                </div>
              )}
            </>
          ) : (
            <Select id={`cfg-${llmProv.modelField}`} name={llmProv.modelField} label="MODEL" value={form[llmProv.modelField]} onChange={handleChange} options={llmProv.models} />
          )}
          <Select id="cfg-replang" name="replang" label="REPLY LANGUAGE" value={form.replang} onChange={handleChange} options={REPLY_LANG_OPTIONS} />
          <Select id="cfg-chat-hist" name="chat_hist" label="CONVERSATION MEMORY" value={String(form.chat_hist)} onChange={handleChange} options={CHAT_HIST_OPTIONS} />
          {form.llmprovider === 'gnani' && (
            <div style={{ gridColumn: '1 / -1', display: 'flex', flexDirection: 'column', gap: '6px' }}>
              <label
                htmlFor="cfg-gnanithinking"
                style={{ display: 'flex', alignItems: 'center', gap: '8px', cursor: 'pointer', fontSize: '12px', fontWeight: 600 }}
              >
                <input
                  id="cfg-gnanithinking"
                  type="checkbox"
                  checked={String(form.gnanithinking) === '1' || form.gnanithinking === true}
                  onChange={(e) => setField('gnanithinking', e.target.checked ? '1' : '0')}
                />
                <span>Thinking (slow, gehra jawab)</span>
              </label>
              <div style={{ fontSize: '11px', opacity: 0.72 }}>
                Uses the same Gnani API key configured in TTS settings. Turning Thinking ON gives deeper answers but responds slower.
              </div>
            </div>
          )}
        </div>
      </div>

      {/* 3. TTS */}
      <div style={subPanelStyle}>
        <h3 className="u27 u3 u4 u47" style={{ display: 'flex', alignItems: 'center', gap: '6px' }}>
          <Volume2 size={14} /> <span>Text-to-Speech (TTS)</span>
        </h3>
        <div className="flux-grid-2">
          <Select id="cfg-ttsprovider" name="ttsprovider" label="TTS PROVIDER" value={form.ttsprovider} onChange={handleChange} options={providerOptions('tts')} />
          {form.ttsprovider === 'azure' ? (
            <div className="flux-field">
              <label htmlFor="cfg-azureregion" className="flux-field-label">AZURE REGION</label>
              <input
                id="cfg-azureregion"
                type="text"
                name="azureregion"
                value={form.azureregion || 'centralindia'}
                onChange={handleChange}
                placeholder="centralindia"
                className="flux-field-input flux-field-input-card"
              />
            </div>
          ) : (
            <Select
              id={`cfg-${ttsProv.modelField}`}
              name={ttsProv.modelField}
              label="MODEL"
              value={form[ttsProv.modelField]}
              onChange={(e) => {
                handleChange(e)
                const nextModel = e.target.value
                if (ttsProv.voicesByModel) {
                  const validVoices = ttsProv.voicesByModel[nextModel] || ttsProv.voices
                  if (validVoices && validVoices.length && !validVoices.some((v) => v.val === form[ttsProv.voiceField])) {
                    setField(ttsProv.voiceField, validVoices[0].val)
                  }
                }
              }}
              options={ttsProv.models}
            />
          )}

          {form.ttsprovider === 'fish' ? (
            <div style={{ gridColumn: '1 / -1' }}>
              <Select
                id="cfg-fishvoice-sel"
                name="fishvoice_select"
                label="VOICE / REFERENCE ID"
                value={
                  customFishVoice
                    ? '__custom__'
                    : (fishVoices.some((v) => v.val === form.fishvoice && v.val !== '__custom__' && v.val !== '')
                      ? form.fishvoice
                      : (!form.fishvoice ? '' : '__custom__'))
                }
                onChange={(e) => {
                  const sel = e.target.value
                  if (sel === '__custom__' || sel === 'custom') setCustomFishVoice(true)
                  else {
                    setCustomFishVoice(false)
                    setField('fishvoice', sel)
                  }
                }}
                options={fishVoices}
              />
              {(customFishVoice || (!fishVoices.some((v) => v.val === form.fishvoice) && form.fishvoice)) && (
                <div className="u55">
                  <input
                    type="text"
                    name="fishvoice"
                    value={form.fishvoice}
                    onChange={handleChange}
                    placeholder="Paste 32-character reference ID hex..."
                    className="flux-field-input flux-field-input-card u59 u23"
                  />
                </div>
              )}
            </div>
          ) : (
            <div style={{ gridColumn: '1 / -1' }}>
              <Select id={`cfg-${ttsProv.voiceField}`} name={ttsProv.voiceField} label="VOICE" value={form[ttsProv.voiceField]} onChange={handleChange} options={ttsVoices} />
            </div>
          )}
        </div>

        {form.ttsprovider === 'sarvam' && (
          <div className="u82 u73 u41">
            <div className="u0 u5 u1 u38 u7 u12">
              <span className="u11 u13 u2">
                Voice Speed (Pace): <strong className="u4 u51">{Number(form.tts_pace ?? 1.0).toFixed(2)}x</strong>
              </span>
              <div className="u0 u1 u28 u12">
                {PACE_PRESETS.map((preset) => {
                  const active = Math.abs(Number(form.tts_pace ?? 1.0) - preset.val) < 0.02
                  return (
                    <button
                      key={preset.val}
                      type="button"
                      onClick={async () => {
                        setField('tts_pace', preset.val)
                        if (onTriggerAction) {
                          const res = await onTriggerAction(`/do?tts_pace=${preset.val.toFixed(2)}`)
                          if (res && res.ok !== false) {
                            clearDirty('tts_pace')
                            onToast?.(`Voice speed set to ${preset.val.toFixed(2)}x`)
                          }
                        }
                      }}
                      style={{
                        padding: '2px 8px',
                        borderRadius: '999px',
                        fontSize: '10.5px',
                        fontWeight: active ? 700 : 600,
                        fontFamily: 'inherit',
                        cursor: 'pointer',
                        background: active ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-white)',
                        border: active ? '1px solid #0EA5E9' : '1px solid var(--border-light)',
                        color: active ? '#0284C7' : 'var(--text-muted)'
                      }}
                    >
                      {preset.lbl}
                    </button>
                  )
                })}
              </div>
            </div>
            <WakeSlider
              value={Number(form.tts_pace ?? 1.0)}
              min={0.75}
              max={1.35}
              step={0.05}
              bars={25}
              height={42}
              restHeight={10}
              gap={4}
              fillColor="#0EA5E9"
              trackColor="var(--slider-track)"
              crestColor="#38BDF8"
              onChange={(v) => setField('tts_pace', Math.round(Number(v) * 20) / 20)}
              onCommit={async (v) => {
                const snapped = Math.round(Number(v) * 20) / 20
                if (onTriggerAction) {
                  const res = await onTriggerAction(`/do?tts_pace=${snapped.toFixed(2)}`)
                  if (res && res.ok !== false) {
                    clearDirty('tts_pace')
                    onToast?.(`Voice speed set to ${snapped.toFixed(2)}x`)
                  }
                }
              }}
              ariaLabel="Sarvam Voice Speed Pace"
            />
          </div>
        )}
      </div>
    </div>
  )
}
