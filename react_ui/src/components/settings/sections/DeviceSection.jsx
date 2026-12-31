import React from 'react'
import { Mic, Hand } from '../../Icons'
import WakeSlider from '../../ui/WakeSlider'
import {
  WAKE_WORD_MODEL_OPTIONS,
  MIC_MODE_OPTIONS,
  TOUCH_ACTION_OPTIONS,
  TOP_TOUCH_FIELDS,
  LEFT_TOUCH_FIELDS,
  RIGHT_TOUCH_FIELDS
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
          <div className="u63 u7" style={{ gridTemplateColumns: 'repeat(3, 1fr)' }}>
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
                  {opt.val === '4' ? 'Hey Kiwi 6.0' : opt.val === '3' ? 'Hey Kiwi 4.0' : opt.val === '2' ? 'Kiwi' : opt.val === '1' ? 'Hey Kiwi' : 'Alexa'}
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

        <div className="u84 u53">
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

        <div style={{ ...subPanelStyle, display: 'flex', flexDirection: 'column', gap: '14px' }}>
          <div className="u0 u1 u5 u7 u12">
            <span className="u27 u3 u4">Touch Buttons</span>
            <span className="u19 u3 u66 u10 u107 u72 u90">3-Sensor Mode</span>
          </div>

          <div
            style={{
              display: 'grid',
              gridTemplateColumns: '1fr 1.35fr 1fr',
              gap: '8px',
              padding: '10px',
              borderRadius: '12px',
              background: 'var(--card-muted)',
              border: '1px solid var(--border-light)'
            }}
          >
            {[
              { tag: 'L', title: 'Left', gpio: 'GPIO 10', color: '#38BDF8', action: form.act_left_tap },
              { tag: 'C', title: 'Centre', gpio: 'GPIO 12', color: '#10B981', action: form.act_top_tap },
              { tag: 'R', title: 'Right', gpio: 'GPIO 11', color: '#A78BFA', action: form.act_right_tap }
            ].map((pad) => {
              const lbl = TOUCH_ACTION_OPTIONS.find((o) => o.val === pad.action)?.lbl || pad.action
              return (
                <div
                  key={pad.tag}
                  style={{
                    display: 'flex',
                    flexDirection: 'column',
                    alignItems: 'center',
                    gap: '3px',
                    padding: '8px 6px',
                    borderRadius: '10px',
                    background: 'var(--card-subtle)',
                    border: `1px solid ${pad.color}44`,
                    minWidth: 0
                  }}
                >
                  <div style={{ display: 'flex', alignItems: 'center', gap: '5px' }}>
                    <span
                      style={{
                        width: '7px',
                        height: '7px',
                        borderRadius: '999px',
                        background: pad.color,
                        flexShrink: 0
                      }}
                    />
                    <span style={{ fontSize: '11.5px', fontWeight: 700, color: 'var(--text-dark)' }}>
                      {pad.title}
                    </span>
                  </div>
                  <span style={{ fontSize: '10px', fontWeight: 700, color: pad.color, letterSpacing: '0.02em' }}>
                    {pad.gpio}
                  </span>
                  <span
                    style={{
                      fontSize: '9.5px',
                      color: 'var(--text-muted)',
                      maxWidth: '100%',
                      overflow: 'hidden',
                      textOverflow: 'ellipsis',
                      whiteSpace: 'nowrap'
                    }}
                    title={lbl}
                  >
                    {lbl}
                  </span>
                </div>
              )
            })}
          </div>

          <div style={{ display: 'flex', flexDirection: 'column', gap: '10px' }}>
            <div
              style={{
                padding: '12px',
                borderRadius: '12px',
                background: 'var(--card-muted)',
                border: '1px solid var(--border-light)',
                display: 'flex',
                flexDirection: 'column',
                gap: '10px',
                minWidth: 0
              }}
            >
              <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: '6px' }}>
                <div style={{ display: 'flex', alignItems: 'center', gap: '6px', minWidth: 0 }}>
                  <span style={{ width: '8px', height: '8px', borderRadius: '999px', background: '#38BDF8', flexShrink: 0 }} />
                  <span style={{ fontSize: '12px', fontWeight: 700, color: 'var(--text-dark)' }}>Left Sensor</span>
                  <span
                    style={{
                      fontSize: '10px',
                      fontWeight: 700,
                      color: '#38BDF8',
                      background: 'rgba(56,189,248,0.12)',
                      border: '1px solid rgba(56,189,248,0.28)',
                      borderRadius: '999px',
                      padding: '2px 7px',
                      whiteSpace: 'nowrap'
                    }}
                  >
                    GPIO 10
                  </span>
                </div>
                <Toggle name="tch_en_l" checked={form.tch_en_l === '1'} onChange={handleChange} label="Enabled" sm />
              </div>
              <div>
                <div className="u0 u5 u11 u38">
                  <span className="u13 u2">Left Debounce (ms): <strong className="u4">{form.tch_deb_l} ms</strong></span>
                </div>
                <WakeSlider
                  value={Number(form.tch_deb_l ?? 65)}
                  min={30}
                  max={200}
                  step={5}
                  bars={28}
                  height={32}
                  restHeight={8}
                  gap={4}
                  fillColor="#38BDF8"
                  trackColor="var(--slider-track)"
                  crestColor="#7DD3FC"
                  onChange={(v) => setField('tch_deb_l', v)}
                  ariaLabel="Left Touch Debounce (ms)"
                />
              </div>
              <div className="flux-grid-2 u36">
                {LEFT_TOUCH_FIELDS.map((f) => (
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

            <div
              style={{
                padding: '12px',
                borderRadius: '12px',
                background: 'var(--card-muted)',
                border: '1px solid var(--border-light)',
                display: 'flex',
                flexDirection: 'column',
                gap: '8px',
                minWidth: 0
              }}
            >
              <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: '6px' }}>
                <div style={{ display: 'flex', alignItems: 'center', gap: '6px', minWidth: 0 }}>
                  <span style={{ width: '8px', height: '8px', borderRadius: '999px', background: '#A78BFA', flexShrink: 0 }} />
                  <span style={{ fontSize: '12px', fontWeight: 700, color: 'var(--text-dark)' }}>Right Sensor</span>
                  <span
                    style={{
                      fontSize: '10px',
                      fontWeight: 700,
                      color: '#A78BFA',
                      background: 'rgba(167,139,250,0.12)',
                      border: '1px solid rgba(167,139,250,0.28)',
                      borderRadius: '999px',
                      padding: '2px 7px',
                      whiteSpace: 'nowrap'
                    }}
                  >
                    GPIO 11
                  </span>
                </div>
                <Toggle name="tch_en_r" checked={form.tch_en_r === '1'} onChange={handleChange} label="Enabled" sm />
              </div>
              <div>
                <div className="u0 u5 u11 u38">
                  <span className="u13 u2">Right Debounce (ms): <strong className="u4">{form.tch_deb_r} ms</strong></span>
                </div>
                <WakeSlider
                  value={Number(form.tch_deb_r ?? 50)}
                  min={30}
                  max={200}
                  step={5}
                  bars={28}
                  height={32}
                  restHeight={8}
                  gap={4}
                  fillColor="#A78BFA"
                  trackColor="var(--slider-track)"
                  crestColor="#C4B5FD"
                  onChange={(v) => setField('tch_deb_r', v)}
                  ariaLabel="Right Touch Debounce (ms)"
                />
              </div>
              <div className="flux-grid-2 u36">
                {RIGHT_TOUCH_FIELDS.map((f) => (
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

          <div
            style={{
              padding: '12px',
              borderRadius: '12px',
              background: 'var(--card-muted)',
              border: '1px solid var(--border-light)',
              display: 'flex',
              flexDirection: 'column',
              gap: '10px'
            }}
          >
            <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: '8px' }}>
              <div style={{ display: 'flex', alignItems: 'center', gap: '6px' }}>
                <span style={{ width: '8px', height: '8px', borderRadius: '999px', background: '#10B981', flexShrink: 0 }} />
                <span style={{ fontSize: '12px', fontWeight: 700, color: 'var(--text-dark)' }}>Centre Sensor</span>
                <span
                  style={{
                    fontSize: '10px',
                    fontWeight: 700,
                    color: '#10B981',
                    background: 'rgba(16,185,129,0.12)',
                    border: '1px solid rgba(16,185,129,0.28)',
                    borderRadius: '999px',
                    padding: '2px 7px',
                    whiteSpace: 'nowrap'
                  }}
                >
                  GPIO 12
                </span>
              </div>
              <span style={{ fontSize: '10px', fontWeight: 700, color: '#10B981' }}>Always ON (wake)</span>
            </div>
            <div>
              <div className="u0 u5 u11 u38">
                <span className="u13 u2">Centre Debounce (ms): <strong className="u4">{form.tch_deb} ms</strong></span>
              </div>
              <WakeSlider
                value={Number(form.tch_deb ?? 65)}
                min={30}
                max={200}
                step={5}
                bars={28}
                height={32}
                restHeight={8}
                gap={4}
                fillColor="#10B981"
                trackColor="var(--slider-track)"
                crestColor="#34D399"
                onChange={(v) => setField('tch_deb', v)}
                ariaLabel="Centre Touch Debounce (ms)"
              />
              <span style={{ fontSize: '10px', color: 'var(--text-muted)', display: 'block', marginTop: '4px' }}>
                Lower = faster response, higher = fewer false triggers.
              </span>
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

        <div className="flux-subcard u43" style={{ marginTop: '12px', padding: '10px 12px', display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: '10px' }}>
          <div>
            <div style={{ fontSize: '12px', fontWeight: 700, color: 'var(--text-dark)' }}>USB Serial Logs</div>
            <div style={{ fontSize: '10.5px', color: 'var(--text-muted)' }}>
              Turn OFF when Serial Monitor is closed for cleaner, faster USB operation.
            </div>
          </div>
          <label className="flux-toggle" style={{ '--toggle-accent': '#0EA5E9', flexShrink: 0 }}>
            <input
              type="checkbox"
              checked={String(form.ser_logs ?? '1') === '1'}
              onChange={async (e) => {
                const next = e.target.checked ? '1' : '0'
                setField('ser_logs', next)
                try {
                  await fetch(`/do?ser_logs=${next}`, { method: 'POST' })
                } catch {}
              }}
            />
            <span className="flux-toggle-slider" />
          </label>
        </div>
      </div>
    </>
  )
}
