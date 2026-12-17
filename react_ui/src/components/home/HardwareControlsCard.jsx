import React from 'react'
import { Volume2, VolumeX, Sun, Lightbulb } from '../Icons'
import WakeSlider from '../ui/WakeSlider'

export default function HardwareControlsCard({
  vol,
  bright,
  rgbBright,
  rgbEnabled,
  idleDimEnabled,
  onIdleDimToggle,
  onToggleMute,
  onSpeakerPreset,
  setLastUnmutedVol,
  setSliderDraftHold,
  clearSliderDraftSoon,
  pushSliderValue,
  onTriggerAction
}) {
  const isMuted = vol === 0
  const isOledLow = bright <= 25

  return (
    <div className="u0 u15 u36">
      {/* Speaker Volume */}
      <div className="u34 u6 u61 u65">
        <div className="u0 u5 u1 u38 u7">
          <div className="u0 u1 u8">
            {isMuted ? <VolumeX size={13} color="#F59E0B" /> : <Volume2 size={13} color="var(--text-muted)" />}
            <span className="u11 u3 u4">Speaker Volume</span>
          </div>
          <div className="u0 u1 u28 u12" style={{ justifyContent: 'flex-end' }}>
            <button
              type="button"
              onClick={() => onSpeakerPreset('whisper')}
              style={{
                border: vol > 0 && vol <= 30 ? '1px solid rgba(168, 85, 247, 0.45)' : '1px solid var(--border-light)',
                borderRadius: '999px', padding: '2px 7px', fontSize: '10px', fontWeight: 700,
                fontFamily: 'inherit', cursor: 'pointer',
                background: vol > 0 && vol <= 30 ? 'rgba(168, 85, 247, 0.16)' : 'var(--card-muted)',
                color: vol > 0 && vol <= 30 ? '#A855F7' : 'var(--text-muted)'
              }}
            >
              Whisper
            </button>
            <button
              type="button"
              onClick={() => onSpeakerPreset('loud')}
              style={{
                border: vol >= 90 ? '1px solid rgba(14, 165, 233, 0.45)' : '1px solid var(--border-light)',
                borderRadius: '999px', padding: '2px 7px', fontSize: '10px', fontWeight: 700,
                fontFamily: 'inherit', cursor: 'pointer',
                background: vol >= 90 ? 'rgba(14, 165, 233, 0.16)' : 'var(--card-muted)',
                color: vol >= 90 ? '#0EA5E9' : 'var(--text-muted)'
              }}
            >
              Loud
            </button>
            <button
              type="button"
              onClick={onToggleMute}
              style={{
                border: '1px solid var(--border-light)',
                borderRadius: '999px', padding: '2px 8px', fontSize: '10px', fontWeight: 700,
                fontFamily: 'inherit', cursor: 'pointer',
                background: isMuted ? 'rgba(245, 158, 11, 0.16)' : 'var(--card-muted)',
                color: isMuted ? '#F59E0B' : 'var(--text-muted)'
              }}
            >
              {isMuted ? 'Unmute' : 'Mute'}
            </button>
            <strong style={{
              fontSize: '12px', fontVariantNumeric: 'tabular-nums', minWidth: '34px',
              textAlign: 'right', color: isMuted ? '#F59E0B' : 'var(--text-dark)'
            }}>
              {vol}%
            </strong>
          </div>
        </div>
        <WakeSlider
          value={vol}
          min={0}
          max={100}
          step={5}
          bars={34}
          height={48}
          restHeight={10}
          gap={4}
          fillColor={isMuted ? '#64748B' : 'var(--slider-fill)'}
          trackColor="var(--slider-track)"
          crestColor="#D2FA4B"
          onDragStart={() => { setSliderDraftHold('vol', vol, 0) }}
          onDragEnd={() => { clearSliderDraftSoon('vol', 1500) }}
          onChange={(v) => {
            if (v > 0) setLastUnmutedVol(v)
            setSliderDraftHold('vol', v, 0)
            pushSliderValue('vol', `/do?vol=${v}&drag=1`, false)
          }}
          onCommit={(v) => {
            if (v > 0) setLastUnmutedVol(v)
            setSliderDraftHold('vol', v, 1500)
            pushSliderValue('vol', `/do?vol=${v}&commit=1`, true)
          }}
          ariaLabel="Speaker Volume"
        />
      </div>

      {/* OLED Brightness */}
      <div className="u34 u6 u61 u65">
        <div className="u0 u5 u1 u38 u7">
          <div className="u0 u1 u8">
            <Sun size={13} color="var(--text-muted)" />
            <span className="u11 u3 u4">OLED Brightness</span>
          </div>
          <div className="u0 u1 u8">
            <button
              type="button"
              onClick={() => {
                const nextB = isOledLow ? 80 : 15
                setSliderDraftHold('bright', nextB, 1500)
                pushSliderValue('bright', `/do?brightness=${nextB}`, true)
              }}
              className="u6 u10 u66 u19 u3 u9 u20 u2"
            >
              {isOledLow ? 'Bright' : 'Low'}
            </button>
            <strong className="u11 u51 u4" style={{ minWidth: '34px', textAlign: 'right' }}>{bright}%</strong>
          </div>
        </div>
        <WakeSlider
          value={bright}
          min={0}
          max={100}
          step={5}
          bars={34}
          height={48}
          restHeight={10}
          gap={4}
          fillColor="#0ea5e9"
          trackColor="var(--slider-track)"
          crestColor="#38bdf8"
          onDragStart={() => { setSliderDraftHold('bright', bright, 0) }}
          onDragEnd={() => { clearSliderDraftSoon('bright', 1500) }}
          onChange={(v) => {
            const clamped = Math.max(5, v)
            setSliderDraftHold('bright', clamped, 0)
            pushSliderValue('bright', `/do?brightness=${clamped}`, false)
          }}
          onCommit={(v) => {
            const clamped = Math.max(5, v)
            setSliderDraftHold('bright', clamped, 1500)
            pushSliderValue('bright', `/do?brightness=${clamped}`, true)
          }}
          ariaLabel="OLED Brightness"
        />
        <div className="u0 u5 u1 u7 u100 u67 u41">
          <label className="flux-toggle u68">
            <input type="checkbox" checked={idleDimEnabled} onChange={(e) => onIdleDimToggle(e.target.checked)} />
            <span className="flux-toggle-slider" />
            <span className="u23 u3 u4">Auto Dim (60s Idle)</span>
          </label>
          <span className="u35 u3 u2">{idleDimEnabled ? 'Eco 10% on Idle' : 'Always Bright'}</span>
        </div>
      </div>

      {/* NeoPixel RGB Brightness */}
      <div className="u34 u6 u61 u65">
        <div className="u0 u5 u1 u38 u7">
          <div className="u0 u1 u8">
            <Lightbulb size={13} color="var(--text-muted)" />
            <span className="u11 u3 u4">NeoPixel RGB</span>
          </div>
          <div className="u0 u1 u8">
            {!rgbEnabled && <span className="u35 u3 u69 u10 u20 u2 u6">OFF</span>}
            <strong style={{
              fontSize: '12px', fontVariantNumeric: 'tabular-nums', minWidth: '34px',
              textAlign: 'right', color: rgbEnabled ? '#10B981' : 'var(--text-muted)'
            }}>
              {rgbBright}%
            </strong>
          </div>
        </div>
        <WakeSlider
          value={rgbBright}
          min={0}
          max={100}
          step={5}
          bars={34}
          height={48}
          restHeight={10}
          gap={4}
          fillColor={rgbEnabled ? '#10B981' : '#64748B'}
          trackColor="var(--slider-track)"
          crestColor="#34D399"
          onDragStart={() => { setSliderDraftHold('rgbBright', rgbBright, 0) }}
          onDragEnd={() => { clearSliderDraftSoon('rgbBright', 1500) }}
          onChange={(v) => {
            setSliderDraftHold('rgbBright', v, 0)
            if (rgbEnabled) pushSliderValue('rgbBright', `/do?rgb_bright=${v}`, false)
          }}
          onCommit={(v) => {
            setSliderDraftHold('rgbBright', v, 1500)
            if (!rgbEnabled && v > 0) onTriggerAction?.('/do?rgb_en=1')
            pushSliderValue('rgbBright', `/do?rgb_bright=${v}`, true)
          }}
          ariaLabel="NeoPixel RGB Brightness"
        />
      </div>
    </div>
  )
}
