import React from 'react'
import { Check } from '../Icons'
import FaceAperture from './FaceAperture'

const PresetTile = React.memo(function PresetTile({
  item,
  label,
  sub,
  isActive,
  svgMarkup,
  onSelect,
  showCheck = false,
  compact = false,
}) {
  return (
    <button
      type="button"
      onClick={() => onSelect(item)}
      className={`flux-preset-tile${isActive ? ' is-active' : ''}`}
      style={{
        padding: compact ? '6px 6px 8px' : '8px 8px 10px',
        borderRadius: compact ? '14px' : '16px',
        background: isActive ? 'rgba(14, 165, 233, 0.12)' : 'var(--card-subtle)',
        border: isActive ? '1.5px solid #0EA5E9' : '1px solid var(--border-light)',
        boxShadow: isActive ? '0 0 14px rgba(14, 165, 233, 0.22)' : 'none',
        display: 'flex',
        flexDirection: 'column',
        alignItems: 'center',
        gap: compact ? '6px' : '7px',
        cursor: 'pointer',
        transition: 'transform 0.15s, box-shadow 0.15s, border-color 0.15s, background 0.15s',
        userSelect: 'none',
        width: '100%',
        minWidth: 0,
        boxSizing: 'border-box',
        fontFamily: 'inherit',
      }}
    >
      <FaceAperture
        svgContent={svgMarkup}
        color={isActive ? '#00E5FF' : '#38BDF8'}
        active={isActive}
        width="100%"
      />
      <div className="u77 u30 u21">
        <div
          style={{
            fontSize: compact ? '11px' : '12px',
            fontWeight: 700,
            color: isActive ? 'var(--text-dark)' : 'var(--text-muted)',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'center',
            gap: '4px',
            minWidth: 0,
          }}
        >
          <span className="u39 u49 u22">{label}</span>
          {isActive && (
            showCheck
              ? <Check size={11} className="u16" style={{ color: '#38BDF8' }} />
              : <span className="u92 u16" style={{ width: '6px', height: '6px', background: '#38BDF8' }} />
          )}
        </div>
        {sub && (
          <div className="u35 u2 u22 u39 u49" style={{ opacity: 0.78, marginTop: '1px' }}>
            {sub}
          </div>
        )}
      </div>
    </button>
  )
})

export default PresetTile
