import React from 'react'
import { Bell, Droplets, Plus, X } from '../Icons'

const fmtRepeat = (sec, wallClock, dueStr) => {
  if (!sec) return wallClock ? dueStr : `In ${dueStr}`
  if (wallClock && sec === 86400) return `Daily ${dueStr}`
  if (sec >= 3600 && sec % 3600 === 0) return `Every ${sec / 3600}h`
  return `Every ${Math.max(1, Math.round(sec / 60))}m`
}

export default function RemindersPanel({
  remindersList,
  remRinging,
  remRingLabel,
  waterReminder,
  composer,
  compact = true
}) {
  const activeCount = remindersList.length
  const pillColor = remRinging ? '#DC2626' : (activeCount > 0 ? '#0284C7' : 'var(--text-muted)')
  const pillBg = remRinging
    ? 'rgba(239, 68, 68, 0.16)'
    : (activeCount > 0 ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-muted)')
  const pillText = remRinging ? 'RINGING' : (activeCount > 0 ? `${activeCount} ACTIVE` : 'NONE')

  return (
    <div style={{
      background: remRinging ? 'rgba(239, 68, 68, 0.06)' : 'var(--card-subtle)',
      border: remRinging
        ? '1px solid rgba(239, 68, 68, 0.35)'
        : (activeCount > 0 ? '1px solid rgba(14, 165, 233, 0.30)' : '1px solid var(--border-light)'),
      borderRadius: '12px',
      padding: compact ? '10px 12px' : '12px 14px',
      marginBottom: compact ? '10px' : '0',
      display: 'flex',
      flexDirection: 'column',
      gap: '8px'
    }}>
      <div className="u0 u5 u1 u7">
        <span className="u14 u1 u8 u11 u3 u4">
          <Bell size={13} color={remRinging ? '#EF4444' : 'var(--text-muted)'} />
          <span>Reminders &amp; Water</span>
        </span>
        <div className="u14 u1 u8">
          <button
            type="button"
            onClick={() => composer.setRemComposerOpen((v) => !v)}
            title="Add reminder"
            className="u14 u1 u105 u69 u10 u6 u25 u4 u35 u3 u17 u9"
          >
            <Plus size={10} />
            <span>{composer.remComposerOpen ? 'Close' : 'Add'}</span>
          </button>
          <span style={{
            fontSize: '9.5px', fontWeight: 800, padding: '2px 8px',
            borderRadius: '999px', background: pillBg, color: pillColor
          }}>
            {pillText}
          </span>
        </div>
      </div>

      {remRinging && (
        <div className="u0 u1 u5 u7">
          <span className="u23 u3 u106">{remRingLabel}</span>
          <button
            type="button"
            onClick={composer.handleDismissReminder}
            className="u62 u10 u26 u103 u70 u24 u3 u17 u9"
          >
            Dismiss
          </button>
        </div>
      )}

      {/* Quick Water Reminder Strip */}
      <div className="u0 u1 u5 u8 u12">
        <span style={{ display: 'inline-flex', alignItems: 'center', gap: '4px', fontSize: '11px', color: waterReminder ? '#0284C7' : 'var(--text-muted)', fontWeight: waterReminder ? 700 : 500 }}>
          <Droplets size={12} color={waterReminder ? '#0EA5E9' : 'var(--text-muted)'} />
          <span>Water:</span>
        </span>
        <div className="u0 u32 u12">
          {[
            { sec: 600, lbl: '10m' },
            { sec: 1200, lbl: '20m' },
            { sec: 1800, lbl: '30m' },
            { sec: 3600, lbl: '1h' }
          ].map((w) => {
            const activeMatch = Number(waterReminder?.repeatSec) === w.sec
            return (
              <button
                key={w.sec}
                type="button"
                disabled={composer.remBusy}
                onClick={() => composer.handleSetWaterReminder(activeMatch ? 0 : w.sec)}
                style={{
                  padding: '3px 8px', borderRadius: '999px',
                  border: activeMatch ? '1px solid #0EA5E9' : '1px solid var(--border-light)',
                  background: activeMatch ? 'rgba(14, 165, 233, 0.16)' : 'var(--card-white)',
                  color: activeMatch ? '#0284C7' : 'var(--text-dark)',
                  fontSize: '10px', fontWeight: 700, fontFamily: 'inherit', cursor: 'pointer'
                }}
              >
                {w.lbl}
              </button>
            )
          })}
          {waterReminder && (
            <button
              type="button"
              disabled={composer.remBusy}
              onClick={() => composer.handleSetWaterReminder(0)}
              className="u10 u25 u19 u3 u17 u9"
              style={{ padding: '3px 7px', border: '1px solid rgba(239, 68, 68, 0.35)', color: '#DC2626' }}
            >
              Off
            </button>
          )}
        </div>
      </div>

      {/* Inline Add Reminder Composer */}
      {composer.remComposerOpen && (
        <form onSubmit={composer.handleAddCustomReminder} className="u0 u15 u8 u41" style={{ paddingTop: '6px' }}>
          <input
            type="text"
            value={composer.remLabel}
            maxLength={40}
            onChange={(e) => composer.setRemLabel(e.target.value)}
            placeholder="Reminder (e.g. Gym, Medicine)"
            className="u30 u54 u42 u6 u25 u4 u18 u17"
            style={{ padding: '6px 9px', outline: 'none' }}
          />
          <div className="u0 u1 u8 u12">
            <button
              type="button"
              onClick={() => composer.setRemMode((m) => (m === 'in' ? 'at' : 'in'))}
              className="u71 u42 u6 u25 u4 u24 u3 u17 u9"
            >
              {composer.remMode === 'in' ? 'In (min)' : 'At Time'}
            </button>
            {composer.remMode === 'in' ? (
              <input
                type="number"
                min={1}
                max={10080}
                value={composer.remMins}
                onChange={(e) => composer.setRemMins(e.target.value)}
                className="u42 u6 u25 u4 u18 u17"
                style={{ width: '62px', padding: '4px 7px' }}
              />
            ) : (
              <input
                type="time"
                value={composer.remTimeVal}
                onChange={(e) => composer.setRemTimeVal(e.target.value)}
                className="u42 u6 u25 u4 u18 u17"
                style={{ padding: '3px 6px' }}
              />
            )}
            <label className="u14 u1 u32 u24 u2 u9">
              <input type="checkbox" checked={composer.remRepeat} onChange={(e) => composer.setRemRepeat(e.target.checked)} />
              <span>{composer.remMode === 'at' ? 'Daily' : 'Repeat'}</span>
            </label>
            <button
              type="submit"
              disabled={composer.remBusy}
              className="u62 u42 u26 u70 u24 u3 u17 u9"
              style={{ marginLeft: 'auto', background: '#0284C7' }}
            >
              Save
            </button>
          </div>
        </form>
      )}

      {/* Active Reminders List */}
      {activeCount > 0 && (
        <div className="u0 u15 u32" style={{ paddingTop: '2px' }}>
          {remindersList.map((r) => (
            <div key={r.slot} className="u0 u1 u5 u8 u71 u42 u25 u6">
              <div className="u0 u1 u8 u21">
                <span className="u18 u3 u4 u39 u49 u22">{r.label}</span>
                <span className="u35 u3 u72 u107 u108 u10 u16">
                  {fmtRepeat(Number(r.repeatSec || 0), Boolean(r.wallClock), r.dueStr)}
                </span>
              </div>
              <button
                type="button"
                onClick={() => composer.handleDeleteReminderSlot(r.slot)}
                title="Remove reminder"
                className="u26 u29 u81 u9 u14 u2"
              >
                <X size={12} />
              </button>
            </div>
          ))}
        </div>
      )}
    </div>
  )
}
