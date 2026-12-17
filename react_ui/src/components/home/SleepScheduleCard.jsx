import React from 'react'
import { Clock, Sun, Moon } from '../Icons'
import FluxSelect from '../FluxSelect'
import WakeSlider from '../ui/WakeSlider'
import { formatTime24To12 } from './homeUtils'

export default function SleepScheduleCard({
  timeSynced,
  localTimeStr,
  sleepBadge,
  isSleeping,
  onSleepToggle,
  onSnooze,
  circEnabled,
  onCircadianToggle,
  circStart,
  circEnd,
  startOptions,
  endOptions,
  onCircStartChange,
  onCircEndChange,
  nightMode,
  onNightModeChange,
  nightBright,
  setSliderDraftHold,
  clearSliderDraftSoon,
  pushSliderValue,
  ecoSleepEnabled,
  onEcoSleepToggle,
  tzMin,
  tzOptions,
  onTzChange,
  compact = true
}) {
  const isEqualSchedule = circEnabled && circStart === circEnd

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: compact ? '8px' : '10px' }}>
      <div className="u0 u5 u1 u8 u12">
        <span style={{
          display: 'inline-flex', alignItems: 'center', gap: '4px', fontSize: '10px', fontWeight: 700,
          padding: '2px 8px', borderRadius: '999px',
          background: timeSynced ? 'var(--card-muted)' : '#FEF3C7',
          color: timeSynced ? 'var(--text-dark)' : '#B45309',
          border: '1px solid var(--border-light)'
        }}>
          <Clock size={10} />
          <span>{timeSynced ? formatTime24To12(localTimeStr) : 'Waiting NTP...'}</span>
        </span>
        <span style={{
          fontSize: '9.5px', fontWeight: 800, padding: '2px 8px', borderRadius: '999px',
          background: sleepBadge.bg, color: sleepBadge.color, letterSpacing: '0.03em'
        }}>
          {sleepBadge.text}
        </span>
      </div>

      <div className="u0 u8">
        <button
          type="button"
          onClick={onSleepToggle}
          className="flux-btn"
          style={{
            flex: 1,
            padding: compact ? '10px 12px' : '11px 16px',
            borderRadius: '12px',
            background: isSleeping ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)' : 'var(--card-dark)',
            color: '#FFFFFF',
            fontWeight: 800,
            fontSize: compact ? '12px' : '13px',
            display: 'flex', alignItems: 'center', justifyContent: 'center', gap: '7px',
            cursor: 'pointer',
            border: isSleeping ? '1px solid #38BDF8' : 'none',
            boxShadow: isSleeping ? '0 4px 14px rgba(14, 165, 233, 0.35)' : '0 4px 14px rgba(0, 0, 0, 0.14)',
            transition: 'all 0.2s ease'
          }}
        >
          {isSleeping ? <Sun size={compact ? 14 : 16} /> : <Moon size={compact ? 14 : 16} />}
          <span>{isSleeping ? 'Wake Kiwi Up' : 'Put to Sleep'}</span>
        </button>
        {isSleeping && (
          <button
            type="button"
            onClick={() => onSnooze(15)}
            className="flux-btn"
            title="Wake briefly for 15 minutes without disabling schedule"
            style={{
              padding: compact ? '10px 11px' : '11px 14px', borderRadius: '12px',
              background: 'var(--card-subtle)', color: 'var(--text-dark)',
              border: '1px solid var(--border-light)', fontWeight: 800, fontSize: '11px',
              whiteSpace: 'nowrap', cursor: 'pointer'
            }}
          >
            +15m
          </button>
        )}
      </div>

      <div style={{
        background: 'var(--card-subtle)',
        border: '1px solid var(--border-light)',
        borderRadius: '12px',
        padding: compact ? '10px 12px' : '12px 14px',
        display: 'flex', flexDirection: 'column', gap: '8px'
      }}>
        <div className="u0 u5 u1">
          <label className="flux-toggle" style={{ '--toggle-accent': '#6366F1' }}>
            <input type="checkbox" checked={circEnabled} onChange={(e) => onCircadianToggle(e.target.checked)} />
            <span className="flux-toggle-slider" />
            <span className="u11 u3 u4">Sleep Schedule</span>
          </label>
          <span style={{
            fontSize: '10px', fontWeight: 800,
            color: circEnabled ? '#15803D' : 'var(--text-muted)',
            background: circEnabled ? 'rgba(52, 199, 89, 0.15)' : 'var(--card-muted)',
            padding: '2px 8px', borderRadius: '999px'
          }}>
            {circEnabled ? 'SCHEDULE ON' : 'OFF'}
          </span>
        </div>

        <div className="u63 u7" style={{ gridTemplateColumns: 'minmax(0, 1fr) minmax(0, 1fr)' }}>
          <div className="u21">
            <label htmlFor={`circ-start-${compact ? 'm' : 'd'}`} className="u19 u2 u37 u109 u13">Sleep At</label>
            <FluxSelect
              id={`circ-start-${compact ? 'm' : 'd'}`}
              compact={compact}
              dark={false}
              value={circStart}
              onChange={(e) => onCircStartChange(e.target.value)}
              options={startOptions}
            />
          </div>
          <div className="u21">
            <label htmlFor={`circ-end-${compact ? 'm' : 'd'}`} className="u19 u2 u37 u109 u13">Wake At</label>
            <FluxSelect
              id={`circ-end-${compact ? 'm' : 'd'}`}
              compact={compact}
              dark={false}
              value={circEnd}
              onChange={(e) => onCircEndChange(e.target.value)}
              options={endOptions}
            />
          </div>
        </div>

        {isEqualSchedule && (
          <div className="u19 u71 u42 u13" style={{ color: '#B45309', background: '#FEF3C7' }}>
            Sleep At and Wake At are identical — schedule is paused until changed.
          </div>
        )}

        <div className="u41 u67">
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '6px', marginBottom: nightMode === 1 ? '8px' : '0' }}>
            <span className="u18 u13 u2">Night Display</span>
            <div className="u0 u32 u20 u81 u42 u6">
              {[{ m: 0, l: 'Same' }, { m: 1, l: 'Dim' }, { m: 2, l: 'Off' }].map((opt) => (
                <button
                  key={opt.m}
                  type="button"
                  onClick={() => onNightModeChange(opt.m)}
                  style={{
                    border: 'none', borderRadius: '6px', padding: '3px 8px',
                    fontSize: '10px', fontWeight: 700, cursor: 'pointer',
                    background: nightMode === opt.m ? 'var(--card-dark)' : 'transparent',
                    color: nightMode === opt.m ? '#FFFFFF' : 'var(--text-muted)'
                  }}
                >
                  {opt.l}
                </button>
              ))}
            </div>
          </div>
          {nightMode === 1 && (
            <div>
              <div className="u0 u5 u24 u110">
                <span className="u2 u13">Night Brightness</span>
                <strong className="u4">{nightBright}%</strong>
              </div>
              <WakeSlider
                value={nightBright}
                min={5}
                max={100}
                step={5}
                bars={30}
                height={38}
                restHeight={9}
                gap={3}
                fillColor="#6366F1"
                trackColor="var(--slider-track)"
                crestColor="#818CF8"
                onDragStart={() => { setSliderDraftHold('nightBright', nightBright, 0) }}
                onDragEnd={() => { clearSliderDraftSoon('nightBright', 1500) }}
                onChange={(v) => {
                  setSliderDraftHold('nightBright', v, 0)
                  pushSliderValue('nightBright', `/do?night_bright=${v}`)
                }}
                onCommit={(v) => {
                  setSliderDraftHold('nightBright', v, 1500)
                  pushSliderValue('nightBright', `/do?night_bright=${v}&commit=1`, true)
                }}
                ariaLabel="Night OLED Brightness"
              />
            </div>
          )}
        </div>

        <div className="u41 u67 u0 u15 u7">
          <div className="u0 u5 u1 u7">
            <label className="flux-toggle" style={{ '--toggle-accent': '#14B8A6' }}>
              <input type="checkbox" checked={ecoSleepEnabled} onChange={(e) => onEcoSleepToggle(e.target.checked)} />
              <span className="flux-toggle-slider" />
              <span className="u23 u3 u4">Eco Deep Sleep</span>
            </label>
            <span className="u35 u3 u2">{ecoSleepEnabled ? 'Battery (Wi-Fi Off)' : 'Desk (Zzz + Web)'}</span>
          </div>

          <div className="u0 u1 u5 u7">
            <span className="u24 u2 u13 u22">Timezone</span>
            <div className="u31 u21" style={{ maxWidth: '175px' }}>
              <FluxSelect compact dark={false} value={tzMin} onChange={(e) => onTzChange(e.target.value)} options={tzOptions} />
            </div>
          </div>
        </div>
      </div>
    </div>
  )
}
