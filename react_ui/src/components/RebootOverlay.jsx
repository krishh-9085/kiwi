import React, { useEffect, useState } from 'react'
import { RefreshCw, CheckCircle, AlertTriangle } from './Icons'

const MAX_REBOOT_ATTEMPTS = 75

function RebootOverlayInner({ message, getBaseUrl, initialBootId, initialUptimeMs, onClose }) {
  const [reconnected, setReconnected] = useState(false)
  const [attempts, setAttempts] = useState(0)
  const [timedOut, setTimedOut] = useState(false)
  const [pollRunId, setPollRunId] = useState(0)

  useEffect(() => {
    let pollInterval = null
    let reloadTimer = null
    let cancelled = false
    let inFlight = false
    let localAttempts = 0
    let sawDown = false
    const openedAt = Date.now()
    const isRetry = pollRunId > 0

    const pollOnce = async () => {
      if (cancelled || document.hidden || inFlight) return
      inFlight = true
      localAttempts += 1
      setAttempts(localAttempts)
      if (localAttempts >= MAX_REBOOT_ATTEMPTS) {
        if (pollInterval) {
          clearInterval(pollInterval)
          pollInterval = null
        }
        setTimedOut(true)
        inFlight = false
        return
      }
      try {
        const res = await fetch(`${getBaseUrl()}/status`, { signal: AbortSignal.timeout(1200) })
        if (!res.ok) {
          sawDown = true
        } else {
          const data = await res.json().catch(() => null)
          if (res.ok && data && typeof data === 'object' && !cancelled) {
            const bootChanged =
              initialBootId != null && data.bootId != null &&
              String(data.bootId) !== String(initialBootId)
            const uptimeReset =
              initialUptimeMs != null && data.uptimeMs != null &&
              Number(data.uptimeMs) < Number(initialUptimeMs)
            const fallbackElapsed = (Date.now() - openedAt) >= 4500
            if (sawDown || bootChanged || uptimeReset || fallbackElapsed || isRetry) {
              clearInterval(pollInterval)
              pollInterval = null
              setReconnected(true)
              reloadTimer = setTimeout(() => {
                window.location.reload()
              }, 400)
            }
          }
        }
      } catch {
        // Device went down / still rebooting
        sawDown = true
      } finally {
        inFlight = false
      }
    }

    const handleVisibility = () => {
      if (!document.hidden && !cancelled && pollInterval) {
        pollOnce()
      }
    }

    // Fast reboot polling: first poll after 700ms, then every 800ms
    const timer = setTimeout(() => {
      if (cancelled) return
      pollInterval = setInterval(pollOnce, 800)
      if (!document.hidden) pollOnce()
    }, isRetry ? 50 : 700)

    document.addEventListener('visibilitychange', handleVisibility)

    return () => {
      cancelled = true
      clearTimeout(timer)
      if (pollInterval) clearInterval(pollInterval)
      if (reloadTimer) clearTimeout(reloadTimer)
      document.removeEventListener('visibilitychange', handleVisibility)
    }
  }, [getBaseUrl, initialBootId, initialUptimeMs, pollRunId])

  const handleRetry = () => {
    setTimedOut(false)
    setAttempts(0)
    setPollRunId((n) => n + 1)
  }

  return (
    <div style={{
      position: 'fixed',
      top: 0,
      left: 0,
      right: 0,
      bottom: 0,
      background: 'rgba(5, 7, 12, 0.84)',
      backdropFilter: 'blur(12px)',
      WebkitBackdropFilter: 'blur(12px)',
      display: 'flex',
      alignItems: 'center',
      justifyContent: 'center',
      padding: '20px',
      zIndex: 1000000
    }}>
      <div style={{
        width: '100%',
        maxWidth: '420px',
        padding: '32px 28px',
        textAlign: 'center',
        display: 'flex',
        flexDirection: 'column',
        alignItems: 'center',
        gap: '14px',
        borderRadius: '24px',
        background: 'var(--card-white)',
        color: 'var(--text-dark)',
        border: '1px solid var(--border-light)',
        boxShadow: '0 24px 60px rgba(0, 0, 0, 0.45), 0 0 36px rgba(56, 189, 248, 0.16)'
      }}>
        {reconnected ? (
          <CheckCircle size={48} color="#10B981" />
        ) : timedOut ? (
          <div style={{
            width: '56px', height: '56px', borderRadius: '50%',
            background: 'rgba(245, 158, 11, 0.14)',
            display: 'flex', alignItems: 'center', justifyContent: 'center',
            border: '2px solid rgba(245, 158, 11, 0.45)'
          }}>
            <AlertTriangle size={26} color="#F59E0B" />
          </div>
        ) : (
          <div style={{
            width: '56px', height: '56px', borderRadius: '50%',
            background: 'linear-gradient(135deg, #0284C7, #0F172A)',
            display: 'flex', alignItems: 'center', justifyContent: 'center',
            border: '2px solid rgba(56, 189, 248, 0.5)'
          }}>
            <RefreshCw size={26} color="#38BDF8" className="spin-fast" />
          </div>
        )}

        <h3 style={{ fontSize: '18px', fontWeight: 800, margin: 0, color: 'var(--text-dark)', letterSpacing: '-0.01em' }}>
          {reconnected ? 'Kiwi Reconnected!' : timedOut ? 'Kiwi Not Reachable Yet' : 'Restarting Kiwi...'}
        </h3>

        <p style={{ fontSize: '13px', color: 'var(--text-muted)', lineHeight: 1.5, margin: 0 }}>
          {reconnected
            ? 'Configuration applied successfully. Reloading system console...'
            : timedOut
              ? 'Kiwi did not respond within ~60 seconds. Check Wi-Fi or captive portal if you changed network settings.'
              : (message || 'Applying configuration changes and reconnecting to Wi-Fi. Waiting for robot to come back online...')}
        </p>

        {!reconnected && !timedOut && (
          <span style={{ fontSize: '11px', fontWeight: 600, color: 'var(--text-muted)' }}>
            Polling reconnection attempt #{attempts} / {MAX_REBOOT_ATTEMPTS}...
          </span>
        )}

        {!reconnected && (timedOut || onClose) && (
          <div style={{ display: 'flex', gap: '10px', flexWrap: 'wrap', justifyContent: 'center', marginTop: '4px' }}>
            {timedOut && (
              <button
                type="button"
                className="flux-btn flux-btn-primary"
                onClick={handleRetry}
                style={{ padding: '10px 18px', minHeight: '44px' }}
              >
                <RefreshCw size={14} />
                <span>Retry Connection</span>
              </button>
            )}
            {onClose && (
              <button
                type="button"
                className="flux-btn"
                onClick={onClose}
                style={{
                  padding: '10px 18px',
                  minHeight: '44px',
                  background: 'var(--card-muted)',
                  color: 'var(--text-dark)',
                  border: '1px solid var(--border-light)',
                  boxShadow: 'none'
                }}
              >
                Dismiss
              </button>
            )}
          </div>
        )}
      </div>
    </div>
  )
}

export default function RebootOverlay({ open, message, getBaseUrl, initialBootId, initialUptimeMs, onClose }) {
  if (!open) return null
  return (
    <RebootOverlayInner
      message={message}
      getBaseUrl={getBaseUrl}
      initialBootId={initialBootId}
      initialUptimeMs={initialUptimeMs}
      onClose={onClose}
    />
  )
}
