import React from 'react'
import { Mic, Hand } from '../../Icons'
import WakeSlider from '../../ui/WakeSlider'
import {
  WAKE_WORD_MODEL_OPTIONS,
  MIC_MODE_OPTIONS,
  TOUCH_ACTION_OPTIONS,
  TOP_TOUCH_FIELDS
} from '../providers'
import { fieldLabelStyle, subPanelStyle, Select, Toggle } from '../fields'

export default function DeviceSection({ form, setField, handleChange }) {
  return (
    <>
      <div className="flux-white-card">
        <div className="flux-card-header">
          <span className="flux-card-title">
            <Mic size={16} />
            <span>Wake Word &amp; Microphone</span>
          </span>
          <label className="flux-toggle flux-toggle-sm u58 u68">
            <input type="checkbox" name="ww_en" checked={form.ww_en === '1'} onChange={handleChange} />
            <span className="flux-toggle-slider" />
            <span style={{ fontSize: '11.5px', fontWeight: 700, color: form.ww_en === '1' ? '#0EA5E9' : 'var(--text-muted)' }}>
              Wake Word {form.ww_en === '1' ? 'ON' : 'OFF'}
            </span>
          </label>
        </div>

        <div className="u43">
          <span style={{ ...fieldLabelStyle, display: 'block', marginBottom: '6px', fontWeight: 600 }}>Wake Word Phrase (ww_model)</span>
          <div className="u63 u7" style={{ gridTemplateColumns: 'repeat(2, 1fr)' }}>
            {WAKE_WORD_MODEL_OPTIONS.map((opt) => {
              const active = String(form.ww_model) === opt.val
              return (
                <button
                  key={opt.val}
                  type="button"
                  className="flux-hit-btn"
                  onClick={() => setField('ww_model', opt.val)}
                  style={{
                    padding: '8px 10px',
                    borderRadius: '11px',
                    fontSize: '11.5px',
                    fontWeight: 700,
                    fontFamily: 'inherit',
                    cursor: 'pointer',
                    background: active ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-white)',
                    color: active ? '#0EA5E9' : 'var(--text-muted)',
                    border: active ? '1px solid rgba(14, 165, 233, 0.45)' : '1px solid var(--border-light)',
                    transition: 'all 0.14s ease'
                  }}
                >
                  {opt.val === '3' ? 'Hey Kiwi 2.0' : opt.val === '2' ? 'Kiwi' : opt.val === '1' ? 'Hey Kiwi' : 'Alexa'}
                </button>
              )
            })}
          </div>
        </div>

        <div className="flux-grid-2 u53 u43">
          <div>
            <div className="u0 u5 u23 u40">
              <span className="u13 u2">Mic Boost Gain (ww_gain)</span>
              <strong className="u4 u51">{Number(form.ww_gain).toFixed(1)}x</strong>
            </div>
            <WakeSlider
              value={Number(form.ww_gain)}
              min={1}
              max={16}
              step={0.5}
              bars={32}
              height={44}
              restHeight={10}
              gap={3}
              fillColor="#10B981"
              trackColor="var(--slider-track)"
              crestColor="#34D399"
              onChange={(v) => setField('ww_gain', Math.round(v * 2) / 2)}
              ariaLabel="Wake Word Gain"
            />
          </div>

          <div>
            {(() => {
              const hasCutoff = form.ww_cutoff != null && form.ww_cutoff !== '' && Number.isFinite(Number(form.ww_cutoff))
              const cutoffNum = hasCutoff ? Number(form.ww_cutoff) : 0.86
              return (
                <>
                  <div className="u0 u5 u23 u40">
                    <span className="u13 u2">Wake Threshold (ww_cutoff)</span>
                    <strong className="u4 u51">{hasCutoff ? cutoffNum.toFixed(2) : '--'}</strong>
                  </div>
                  <WakeSlider
                    value={cutoffNum}
                    min={0.5}
                    max={0.99}
                    step={0.01}
                    bars={32}
                    height={44}
                    restHeight={10}
                    gap={3}
                    disabled={!hasCutoff}
                    fillColor="var(--slider-fill)"
                    trackColor="var(--slider-track)"
                    crestColor="var(--accent-lime)"
                    onChange={(v) => setField('ww_cutoff', Number(v.toFixed(2)))}
                    ariaLabel="Wake Word Cutoff"
                  />
                </>
              )
            })()}
          </div>
        </div>

        <div className="flux-grid-2 u1 u36">
          <Select
            id="cfg-mic_mode"
            name="mic_mode"
            label="Microphone Channel (micslot)"
            compactLabel
            value={form.mic_mode}
            onChange={handleChange}
            options={MIC_MODE_OPTIONS}
          />
          <div className="u0 u15 u45" style={{ paddingTop: '14px' }}>
            <Toggle name="fup_q" checked={form.fup_q === '1'} onChange={handleChange} label="Listen on ? (4s Follow-up)" />
            <Toggle name="ww_spike" checked={form.ww_spike === '1'} onChange={handleChange} label="Secondary Spike Trigger" accentColor="#F59E0B" />
          </div>
        </div>
      </div>

      <div className="flux-white-card">
        <div className="flux-card-header">
          <span className="flux-card-title">
            <Hand size={16} />
            <span>Touch, Gestures &amp; Display</span>
          </span>
          <Toggle name="tch_snd" checked={form.tch_snd === '1'} onChange={handleChange} label="Touch Sound" sm />
        </div>

        <div className="flux-grid-2 u84 u53">
          <div>
            <div className="u0 u5 u11 u38">
              <span className="u13 u2">Debounce Sensitivity: <strong className="u4">{form.tch_deb} ms</strong></span>
            </div>
            <WakeSlider
              value={Number(form.tch_deb || 50)}
              min={10}
              max={150}
              step={5}
              bars={34}
              height={46}
              restHeight={10}
              gap={4}
              fillColor="var(--slider-fill)"
              trackColor="var(--slider-track)"
              crestColor="var(--accent-lime)"
              onChange={(v) => setField('tch_deb', v)}
              ariaLabel="Touch Debounce Filter"
            />
          </div>

          <div>
            <div className="u0 u5 u11 u38">
              <span className="u13 u2">
                Eye Tween Speed: <strong className="u4">{Number(form.face_tween) === 0 ? '0 ms (Instant)' : `${form.face_tween} ms`}</strong>
              </span>
            </div>
            <WakeSlider
              value={Number(form.face_tween ?? 220)}
              min={0}
              max={800}
              step={20}
              bars={34}
              height={46}
              restHeight={10}
              gap={4}
              fillColor="#0EA5E9"
              trackColor="var(--slider-track)"
              crestColor="#38BDF8"
              onChange={(v) => setField('face_tween', Math.round(v))}
              ariaLabel="OLED Eye Tween Duration"
            />
          </div>
        </div>

        <div style={{ ...subPanelStyle, display: 'flex', flexDirection: 'column', gap: '12px' }}>
          <div className="u0 u1 u5 u7 u12">
            <span className="u27 u3 u4">Top Head Sensor (GPIO 12)</span>
            <span className="u19 u3 u66 u10 u107 u72 u90">1-Sensor Mode</span>
          </div>
          <div className="flux-grid-2 u36">
            {TOP_TOUCH_FIELDS.map((f) => (
              <Select
                key={f.name}
                compact
                compactLabel
                id={`cfg-${f.name}`}
                name={f.name}
                label={f.label}
                value={form[f.name]}
                onChange={handleChange}
                options={TOUCH_ACTION_OPTIONS}
              />
            ))}
          </div>
        </div>
      </div>
    </>
  )
}
