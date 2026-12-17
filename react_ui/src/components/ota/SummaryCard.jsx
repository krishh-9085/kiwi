import React from 'react'
import { RotateCcw } from '../Icons'

export default function SummaryCard({
  status,
  displayVersion,
  activeSlot,
  cloudRelease,
  checkingCloud,
  cloudError,
  partitionLimitMb,
  hasOtaSlot,
  confirmRollback,
  rollingBack,
  isOtherBusy,
  onRollback,
}) {
  const releaseLabel = cloudRelease?.tag || (cloudError ? 'Check failed' : 'Not checked')

  const summaryStats = [
    {
      label: 'Installed',
      value: activeSlot ? `${displayVersion} · ${activeSlot}` : displayVersion,
      color: 'var(--text-dark)',
    },
    {
      label: 'Cloud Latest',
      value: checkingCloud ? 'Checking...' : releaseLabel,
      color: cloudRelease?.updateAvailable
        ? '#38BDF8'
        : (cloudRelease ? '#10B981' : 'var(--text-muted)'),
    },
    {
      label: 'OTA Limit',
      value: hasOtaSlot ? `${partitionLimitMb} MB` : 'USB 4MB',
      color: hasOtaSlot ? 'var(--text-dark)' : '#F59E0B',
    },
  ]

  return (
    <>
      <div
        className="flux-white-card u63 u1"
        style={{ padding: '12px 8px', gridTemplateColumns: 'repeat(3, minmax(0, 1fr))' }}
      >
        {summaryStats.map((stat, idx) => (
          <div
            key={stat.label}
            style={{
              display: 'flex',
              flexDirection: 'column',
              alignItems: 'center',
              justifyContent: 'center',
              textAlign: 'center',
              padding: '0 6px',
              minWidth: 0,
              borderRight: idx < summaryStats.length - 1 ? '1px solid var(--border-light)' : 'none',
            }}
          >
            <div className="u35 u3 u2 u46">{stat.label}</div>
            <div
              style={{
                fontSize: '14px',
                fontWeight: 800,
                color: stat.color,
                marginTop: '2px',
                maxWidth: '100%',
                overflow: 'hidden',
                textOverflow: 'ellipsis',
                whiteSpace: 'nowrap',
              }}
            >
              {stat.value}
            </div>
          </div>
        ))}
      </div>

      {(status?.flash?.canRollback || status?.system?.resetReason || status?.system?.coredump || !hasOtaSlot) && (
        <div className="flux-white-card u118 u0 u1 u5 u45 u12">
          <div className="u0 u1 u45 u12 u23 u2">
            {activeSlot && (
              <span>
                Active slot: <strong className="u4">{activeSlot}</strong>
              </span>
            )}
            {status?.system?.resetReason && (
              <span>
                Last boot: <strong className="u4">{status.system.resetReason}</strong>
              </span>
            )}
            {!hasOtaSlot && (
              <span style={{ color: '#F59E0B' }}>
                Single-app partition (<code>partitions_usb_4mb.csv</code>) — Web OTA disabled
              </span>
            )}
          </div>
          {hasOtaSlot && status?.flash?.canRollback && (
            <button
              type="button"
              onClick={onRollback}
              disabled={rollingBack || isOtherBusy}
              className="flux-btn"
              style={{
                padding: '6px 12px',
                fontSize: '11.5px',
                borderRadius: '999px',
                background: confirmRollback ? '#D97706' : 'var(--card-muted)',
                color: confirmRollback ? '#FFFFFF' : 'var(--text-dark)',
                border: confirmRollback ? '1px solid #F59E0B' : '1px solid var(--border-light)',
                boxShadow: 'none',
              }}
            >
              <RotateCcw size={12} />
              <span>
                {rollingBack
                  ? 'Rolling Back...'
                  : (confirmRollback ? 'Tap Again to Rollback' : 'Rollback Previous Slot')}
              </span>
            </button>
          )}
        </div>
      )}
    </>
  )
}
