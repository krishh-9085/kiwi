import React from 'react'
import { Utensils, Heart } from '../Icons'

export default function HungerPanel({
  hungerEnabled,
  hungerState,
  hungerMeal,
  hungerTimerStr,
  onToggle,
  onFeed,
  onApologize,
  onTriggerSnack,
  compact = true
}) {
  const isHungry = hungerEnabled && hungerState === 'hungry'
  const isAngry = hungerEnabled && hungerState === 'angry'
  const badgeBg = !hungerEnabled
    ? 'var(--card-muted)'
    : isAngry ? 'rgba(239, 68, 68, 0.16)' : (isHungry ? 'rgba(245, 158, 11, 0.18)' : 'rgba(16, 185, 129, 0.15)')
  const badgeColor = !hungerEnabled ? 'var(--text-muted)' : (isAngry ? '#EF4444' : (isHungry ? '#D97706' : '#10B981'))
  const badgeLabel = !hungerEnabled ? 'OFF' : (isAngry ? 'ANGRY' : (isHungry ? `HUNGRY · ${hungerTimerStr}` : 'SATISFIED'))

  return (
    <div style={{
      background: compact ? 'var(--card-subtle)' : 'transparent',
      border: compact ? `1px solid ${isAngry ? 'rgba(239,68,68,0.35)' : (isHungry ? 'rgba(245,158,11,0.38)' : 'var(--border-light)')}` : 'none',
      borderRadius: compact ? '12px' : 0,
      padding: compact ? '10px 12px' : 0,
      marginBottom: compact ? '10px' : 0
    }}>
      <div className="u0 u5 u1 u7 u40">
        <label className="flux-toggle" style={{ '--toggle-accent': isAngry ? '#EF4444' : '#F59E0B' }}>
          <input type="checkbox" checked={hungerEnabled} onChange={(e) => onToggle(e.target.checked)} />
          <span className="flux-toggle-slider" />
          <span className="u11 u3 u4 u14 u1 u28">
            <Utensils size={12} color={isAngry ? '#EF4444' : 'var(--text-muted)'} />
            <span>Meal &amp; Hunger</span>
          </span>
        </label>

        <span style={{
          fontSize: '9.5px', fontWeight: 800, padding: '2px 7px', borderRadius: '999px',
          background: badgeBg, color: badgeColor, fontVariantNumeric: 'tabular-nums', whiteSpace: 'nowrap'
        }}>
          {badgeLabel}
        </span>
      </div>

      <div className="u0 u1 u5 u7 u12">
        <span className="u18 u2 u101 u31" style={{ minWidth: '140px' }}>
          {!hungerEnabled
            ? 'Meal reminders paused.'
            : isAngry
              ? `Missed ${hungerMeal}! Hold top 1.2s, 4× tap, or apologize to make up.`
              : isHungry
                ? `Asking for ${hungerMeal}! Hold top 1.2s or feed within ${hungerTimerStr}.`
                : 'Breakfast 8:30 · Lunch 1:00 · Dinner 8:00'}
        </span>

        {hungerEnabled && (
          isHungry ? (
            <button
              type="button"
              onClick={onFeed}
              className="u14 u1 u28 u80 u10 u70 u18 u3 u17 u9 u16"
              style={{ border: '1px solid rgba(245, 158, 11, 0.45)', background: 'linear-gradient(135deg, #F59E0B 0%, #D97706 100%)' }}
            >
              <Utensils size={11} />
              <span>Feed Now</span>
            </button>
          ) : isAngry ? (
            <button
              type="button"
              onClick={onApologize}
              className="u14 u1 u28 u80 u10 u102 u103 u70 u18 u3 u17 u9 u16"
            >
              <Heart size={11} />
              <span>Apologize</span>
            </button>
          ) : (
            <button
              type="button"
              onClick={onTriggerSnack}
              className="u14 u1 u32 u10 u6 u25 u4 u24 u3 u17 u9 u16"
              style={{ padding: '4px 9px' }}
            >
              <Utensils size={10} color="var(--text-muted)" />
              <span>Ask Snack</span>
            </button>
          )
        )}
      </div>
    </div>
  )
}
