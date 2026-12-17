import React from 'react'
import { Timer } from '../Icons'

export default function TimerPanel({
  timerActive,
  timerRinging,
  timerRemainStr,
  onStartTimer,
  onStopTimer,
  compact = true
}) {
  const pillColor = timerRinging ? '#DC2626' : (timerActive ? '#0284C7' : 'var(--text-muted)')
  const pillBg = timerRinging
    ? 'rgba(239, 68, 68, 0.16)'
    : (timerActive ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-muted)')
  const pillText = timerRinging ? 'RINGING' : (timerActive ? timerRemainStr : 'IDLE')

  return (
    <div style={{
      background: timerRinging ? 'rgba(239, 68, 68, 0.06)' : 'var(--card-subtle)',
      border: timerRinging
        ? '1px solid rgba(239, 68, 68, 0.35)'
        : (timerActive ? '1px solid rgba(14, 165, 233, 0.32)' : '1px solid var(--border-light)'),
      borderRadius: '12px',
      padding: compact ? '10px 12px' : '12px 14px',
      marginBottom: compact ? '10px' : '0',
      display: 'flex',
      flexDirection: 'column',
      gap: '8px'
    }}>
      <div className="u0 u5 u1 u7">
        <span className="u14 u1 u8 u11 u3 u4">
          <Timer size={13} color={timerRinging ? '#EF4444' : 'var(--text-muted)'} />
          <span>Robot Timer</span>
        </span>
        <span style={{
          fontSize: '9.5px', fontWeight: 800, padding: '2px 8px', borderRadius: '999px',
          background: pillBg, color: pillColor, fontVariantNumeric: 'tabular-nums'
        }}>
          {pillText}
        </span>
      </div>

      <div className="u0 u1 u5 u8 u12">
        {(timerActive || timerRinging) ? (
          <>
            <span style={{ fontSize: '11px', color: timerRinging ? '#EF4444' : 'var(--text-muted)', fontWeight: 600 }}>
              {timerRinging ? 'Alarm ringing on Kiwi!' : `${timerRemainStr} remaining`}
            </span>
            <button
              type="button"
              onClick={onStopTimer}
              style={{
                padding: '4px 10px', borderRadius: '999px',
                border: '1px solid rgba(239, 68, 68, 0.38)',
                background: timerRinging ? 'linear-gradient(135deg, #EF4444 0%, #DC2626 100%)' : 'var(--card-white)',
                color: timerRinging ? '#FFFFFF' : '#DC2626',
                fontSize: '10.5px', fontWeight: 700, fontFamily: 'inherit', cursor: 'pointer'
              }}
            >
              {timerRinging ? 'Stop Alarm' : 'Cancel Timer'}
            </button>
          </>
        ) : (
          <>
            <span className="u18 u2">Quick start:</span>
            <div className="u0 u28">
              {[{ sec: 60, lbl: '1m' }, { sec: 300, lbl: '5m' }, { sec: 600, lbl: '10m' }].map((p) => (
                <button
                  key={p.sec}
                  type="button"
                  onClick={() => onStartTimer(p.sec)}
                  className="u104 u10 u6 u25 u4 u24 u3 u17 u9"
                >
                  {p.lbl}
                </button>
              ))}
            </div>
          </>
        )}
      </div>
    </div>
  )
}
