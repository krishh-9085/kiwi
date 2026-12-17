import React from 'react'
import { Tooltip } from '../Tooltip'
import { EyeOff, Clock, CloudSun, RotateCcw } from '../Icons'

export default function OverlayControls({
  activeScreen,
  onScreenToggle,
  onRestoreNormal,
}) {
  return (
    <div className="flux-title-section u0 u5 u1 u12 u36">
      <div>
        <h1 className="flux-main-title">Face &amp; Emotion Studio</h1>
      </div>

      <div
        className="flux-title-actions u63 u7 u30"
        style={{ gridTemplateColumns: '1fr 1fr auto', maxWidth: '460px' }}
      >
        <Tooltip title={activeScreen === 'clock' ? 'Hide Clock (Restore Normal Face)' : 'Show Live Clock on Kiwi'}>
          <button
            type="button"
            onClick={() => onScreenToggle('clock', 'Clock', 'Showing Live Clock on Kiwi screen')}
            className="flux-btn"
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'center',
              gap: '7px',
              padding: '9px 12px',
              fontSize: '12.5px',
              fontWeight: 700,
              background: activeScreen === 'clock'
                ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)'
                : 'var(--card-muted)',
              color: activeScreen === 'clock' ? '#FFFFFF' : 'var(--text-dark)',
              border: activeScreen === 'clock' ? '1px solid #38BDF8' : '1px solid var(--border-light)',
              boxShadow: activeScreen === 'clock' ? '0 4px 14px rgba(14, 165, 233, 0.36)' : 'none',
              transition: 'all 0.15s ease',
            }}
          >
            {activeScreen === 'clock' ? <EyeOff size={14} color="#FFFFFF" /> : <Clock size={14} color="var(--text-muted)" />}
            <span>{activeScreen === 'clock' ? 'Hide Clock' : 'Clock'}</span>
          </button>
        </Tooltip>

        <Tooltip title={activeScreen === 'weather' ? 'Hide Weather (Restore Normal Face)' : 'Show Weather Forecast'}>
          <button
            type="button"
            onClick={() => onScreenToggle('weather', 'Weather', 'Showing Weather Forecast on Kiwi screen')}
            className="flux-btn"
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'center',
              gap: '7px',
              padding: '9px 12px',
              fontSize: '12.5px',
              fontWeight: 700,
              background: activeScreen === 'weather'
                ? 'linear-gradient(135deg, #F59E0B 0%, #D97706 100%)'
                : 'var(--card-muted)',
              color: activeScreen === 'weather' ? '#FFFFFF' : 'var(--text-dark)',
              border: activeScreen === 'weather' ? '1px solid #FBBF24' : '1px solid var(--border-light)',
              boxShadow: activeScreen === 'weather' ? '0 4px 14px rgba(245, 158, 11, 0.34)' : 'none',
              transition: 'all 0.15s ease',
            }}
          >
            {activeScreen === 'weather' ? <EyeOff size={14} color="#FFFFFF" /> : <CloudSun size={14} color="var(--text-muted)" />}
            <span>{activeScreen === 'weather' ? 'Hide Weather' : 'Weather'}</span>
          </button>
        </Tooltip>

        <Tooltip title="Restore Normal Kiwi Face">
          <button
            type="button"
            onClick={onRestoreNormal}
            aria-label="Restore normal face"
            className="flux-btn u0 u1 u33 u28 u11 u3"
            style={{ padding: '9px 12px', background: 'var(--card-muted)', color: 'var(--text-muted)', border: '1px solid var(--border-light)' }}
          >
            <RotateCcw size={13} />
            <span>Reset</span>
          </button>
        </Tooltip>
      </div>
    </div>
  )
}
