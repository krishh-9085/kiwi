import React, { useState } from 'react'
import { Eye, EyeOff } from '../Icons'
import FluxSelect from '../FluxSelect'

export const fieldLabelStyle = {
  fontSize: '11px',
  fontWeight: 700,
  color: 'var(--text-muted)',
  display: 'block',
  marginBottom: '6px'
}

export const subPanelStyle = {
  background: 'var(--card-subtle)',
  border: '1px solid var(--border-light)',
  borderRadius: '14px',
  padding: '15px'
}

export const neutralBtnStyle = {
  background: 'var(--card-muted)',
  border: '1px solid var(--border-light)',
  color: 'var(--text-dark)',
  borderRadius: '999px'
}

export function PasswordEyeBtn({ visible, onClick, label }) {
  return (
    <button
      type="button"
      onClick={onClick}
      aria-label={label}
      className="u75 u29 u26 u2 u9 u88 u60 u44 u0 u1 u33"
      style={{ right: 0, top: '50%', transform: 'translateY(-50%)' }}
    >
      {visible ? <EyeOff size={15} /> : <Eye size={15} />}
    </button>
  )
}

export function SettingRow({ id, label, children, compactLabel = false, hint }) {
  return (
    <div style={{ minWidth: 0, maxWidth: '100%' }}>
      {label && (
        <label
          htmlFor={id}
          style={compactLabel ? { ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 } : fieldLabelStyle}
        >
          {label}
        </label>
      )}
      {children}
      {hint && <span className="u19 u2 u37 u117">{hint}</span>}
    </div>
  )
}

export function Select({ id, name, value, onChange, options, label, compact = false, compactLabel = false }) {
  return (
    <SettingRow id={id} label={label} compactLabel={compactLabel}>
      <FluxSelect
        id={id}
        name={name}
        value={value}
        onChange={onChange}
        options={options}
        compact={compact}
        style={{ width: '100%', maxWidth: '100%', minWidth: 0 }}
      />
    </SettingRow>
  )
}

export function Toggle({ name, checked, onChange, label, accentColor, sm = false }) {
  return (
    <label
      className={`flux-toggle${sm ? ' flux-toggle-sm' : ''}`}
      style={accentColor ? { '--toggle-accent': accentColor } : undefined}
    >
      <input type="checkbox" name={name} checked={checked} onChange={onChange} />
      <span className="flux-toggle-slider" />
      {label && <span className="u11 u3 u4">{label}</span>}
    </label>
  )
}

export function SecretField({
  id,
  name,
  label,
  value,
  onChange,
  onClear,
  placeholder,
  isDirty = false,
  forceReveal = false,
  maxLength = 200
}) {
  const [editing, setEditing] = useState(false)
  const [revealed, setRevealed] = useState(false)

  const raw = String(value || '')
  const hasSaved = raw.length > 0 && !isDirty && !editing
  const suffix = raw.length >= 4 ? raw.slice(-4) : '••••'

  if (hasSaved && !forceReveal) {
    return (
      <SettingRow id={id} label={label}>
        <div
          className="flux-field-input"
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            gap: '8px'
          }}
        >
          <span style={{ fontFamily: 'monospace', fontSize: '12px', color: 'var(--text-dark)' }}>
            Saved ····{suffix}
          </span>
          <div style={{ display: 'flex', gap: '6px' }}>
            <button
              type="button"
              onClick={() => {
                setEditing(true)
                onChange('')
              }}
              className="flux-hit-btn"
              style={{
                ...neutralBtnStyle,
                padding: '3px 9px',
                fontSize: '11px',
                fontWeight: 600,
                cursor: 'pointer'
              }}
            >
              Replace
            </button>
            {onClear && (
              <button
                type="button"
                onClick={() => {
                  setEditing(false)
                  onClear()
                }}
                className="flux-hit-btn"
                style={{
                  border: 'none',
                  background: 'transparent',
                  color: '#F43F5E',
                  fontSize: '11px',
                  fontWeight: 700,
                  cursor: 'pointer',
                  padding: '3px 6px'
                }}
              >
                Clear
              </button>
            )}
          </div>
        </div>
      </SettingRow>
    )
  }

  const isVisible = forceReveal || revealed
  return (
    <SettingRow id={id} label={label}>
      <div className="u64">
        <input
          id={id}
          type={isVisible ? 'text' : 'password'}
          name={name}
          value={raw}
          onChange={(e) => onChange(e.target.value)}
          maxLength={maxLength}
          autoComplete="off"
          placeholder={placeholder}
          className="flux-field-input"
          style={{
            paddingRight: '44px',
            fontFamily: isVisible ? 'monospace' : 'inherit',
            fontSize: isVisible ? '12px' : '13px'
          }}
        />
        <PasswordEyeBtn
          visible={isVisible}
          onClick={() => setRevealed((r) => !r)}
          label={`${isVisible ? 'Hide' : 'Show'} ${label || name}`}
        />
      </div>
    </SettingRow>
  )
}
