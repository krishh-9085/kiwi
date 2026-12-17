import React from 'react'

export default function QuickModeTile({ title, on, onToggle, accent, icon, sub }) {
  return (
    <div
      role="button"
      tabIndex={0}
      aria-pressed={on}
      onClick={onToggle}
      onKeyDown={(e) => {
        if (e.key === 'Enter' || e.key === ' ') {
          e.preventDefault()
          onToggle?.()
        }
      }}
      className="u20 u6 u60 u0 u1 u5 u28 u9 u54"
      style={{
        borderRadius: '11px',
        padding: '6px 7px',
        touchAction: 'manipulation',
        transition: 'border-color 0.18s ease, background 0.18s ease'
      }}
    >
      <div className="u31 u21">
        <div className="u0 u1 u32 u19 u3 u4" style={{ lineHeight: 1.2 }}>
          <span className="u14 u1 u16">{icon}</span>
          <span className="u21 u22 u39 u49">{title}</span>
        </div>
        {sub}
      </div>

      {/* Visual-only toggle — pointer-events:none so clicks fall through to outer div */}
      <div
        className="flux-toggle flux-toggle-sm"
        style={{ gap: 0, flexShrink: 0, '--toggle-accent': accent, pointerEvents: 'none' }}
        aria-hidden="true"
      >
        <input type="checkbox" checked={on} onChange={() => {}} readOnly tabIndex={-1} className="u93" />
        <span className="flux-toggle-slider" />
      </div>
    </div>
  )
}
