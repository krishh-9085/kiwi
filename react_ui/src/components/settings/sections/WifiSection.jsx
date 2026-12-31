import React, { useState, useRef, useEffect } from 'react'
import { Wifi, RefreshCw, X } from '../../Icons'
import { Tooltip } from '../../Tooltip'
import { fieldLabelStyle, subPanelStyle, neutralBtnStyle, PasswordEyeBtn, SettingRow } from '../fields'

export default function WifiSection({
  form,
  setField,
  handleChange,
  savedWifis,
  setSavedWifis,
  config,
  getBaseUrl,
  onToast
}) {
  const [scanningWifi, setScanningWifi] = useState(false)
  const [wifiNetworks, setWifiNetworks] = useState([])
  const [showPass, setShowPass] = useState(false)
  const scanAbortRef = useRef(null)
  const scanTimerRef = useRef(null)

  useEffect(() => () => {
    if (scanTimerRef.current) clearTimeout(scanTimerRef.current)
    if (scanAbortRef.current) scanAbortRef.current.abort()
  }, [])

  const handleScanWifi = async () => {
    if (scanTimerRef.current) {
      clearTimeout(scanTimerRef.current)
      scanTimerRef.current = null
    }
    if (scanAbortRef.current) scanAbortRef.current.abort()
    const ctrl = new AbortController()
    scanAbortRef.current = ctrl
    setScanningWifi(true)

    const waitDelay = (ms) => new Promise((resolve) => {
      if (ctrl.signal.aborted) return resolve()
      const onAbort = () => {
        if (scanTimerRef.current) {
          clearTimeout(scanTimerRef.current)
          scanTimerRef.current = null
        }
        resolve()
      }
      ctrl.signal.addEventListener('abort', onAbort, { once: true })
      scanTimerRef.current = setTimeout(() => {
        ctrl.signal.removeEventListener('abort', onAbort)
        scanTimerRef.current = null
        resolve()
      }, ms)
    })

    try {
      let networks = null
      for (let attempt = 0; attempt < 6; attempt++) {
        if (ctrl.signal.aborted) return
        const reqCtrl = new AbortController()
        const onParentAbort = () => reqCtrl.abort()
        ctrl.signal.addEventListener('abort', onParentAbort, { once: true })
        const reqTimer = setTimeout(() => reqCtrl.abort(), 5000)

        let res
        try {
          res = await fetch(`${getBaseUrl()}/scan`, { signal: reqCtrl.signal })
        } finally {
          clearTimeout(reqTimer)
          ctrl.signal.removeEventListener('abort', onParentAbort)
        }
        if (ctrl.signal.aborted) return
        if (res.status === 202) {
          if (attempt < 5) {
            await waitDelay(1200)
            continue
          }
          onToast?.('Wi-Fi scan timed out — try again')
          return
        }
        if (!res.ok) throw new Error(`HTTP ${res.status}`)
        const data = await res.json()
        if (Array.isArray(data)) {
          networks = data
          break
        }
        onToast?.('Wi-Fi scan returned unexpected data')
        return
      }
      if (!ctrl.signal.aborted && networks) {
        setWifiNetworks(networks)
        onToast?.(`Found ${networks.length} Wi-Fi networks!`)
      }
    } catch {
      if (!ctrl.signal.aborted) onToast?.('Wi-Fi scan failed')
    } finally {
      if (scanAbortRef.current === ctrl) {
        scanAbortRef.current = null
        setScanningWifi(false)
      }
    }
  }

  const removeSavedWifi = async (s, idx) => {
    try {
      const base = typeof getBaseUrl === 'function' ? getBaseUrl() : ''
      let tok = config?.csrfToken || ''
      if (!tok) {
        const cr = await fetch(`${base}/csrf`)
        const cd = await cr.json().catch(() => ({}))
        tok = cd?.csrf || cd?.csrfToken || ''
      }
      const postRemove = async (csrfTok) => {
        const fd = new URLSearchParams({ idx: String(idx) })
        const headers = csrfTok ? { 'X-CSRF-Token': csrfTok } : {}
        return fetch(`${base}/api/wifi/remove`, { method: 'POST', headers, body: fd })
      }
      let r = await postRemove(tok)
      if (r.status === 403) {
        const cr = await fetch(`${base}/csrf`)
        const cd = await cr.json().catch(() => ({}))
        const freshTok = cd?.csrf || cd?.csrfToken || ''
        if (freshTok) r = await postRemove(freshTok)
      }
      const data = await r.json().catch(() => ({}))
      if (data.ok && Array.isArray(data.saved)) {
        setSavedWifis(data.saved)
        onToast?.(`Removed "${s}" from saved Wi-Fi list`)
      } else {
        onToast?.(data.error || 'Could not remove saved Wi-Fi', 'error')
      }
    } catch {
      onToast?.('Failed to reach Kiwi', 'error')
    }
  }

  return (
    <div className="flux-white-card">
      <div className="flux-card-header">
        <span className="flux-card-title">
          <Wifi size={16} />
          <span>Wi-Fi</span>
        </span>
        <Tooltip title="Scan Networks">
          <button
            type="button"
            onClick={handleScanWifi}
            disabled={scanningWifi}
            className="flux-btn"
            style={{ ...neutralBtnStyle, padding: '6px 13px', fontSize: '11.5px' }}
          >
            <RefreshCw size={12} className={scanningWifi ? 'spin-fast' : ''} />
            <span>{scanningWifi ? 'Scanning...' : 'Scan'}</span>
          </button>
        </Tooltip>
      </div>

      {wifiNetworks.length > 0 && (
        <div style={{ ...subPanelStyle, marginBottom: '14px', display: 'flex', flexDirection: 'column', gap: '8px' }}>
          <div className="u0 u5 u1">
            <span className="u24 u3 u2">DETECTED 2.4GHz NETWORKS</span>
            <button
              type="button"
              onClick={() => setWifiNetworks([])}
              className="u29 u26 u2 u9 u44 u88 u60 u0 u1 u33"
              aria-label="Clear scan results"
            >
              <X size={13} />
            </button>
          </div>
          <div className="u0 u8 u12">
            {wifiNetworks.map((net, i) => (
              <button
                key={`${net.ssid || 'hidden'}#${i}`}
                type="button"
                onClick={() => setField('ssid', net.ssid)}
                className="flux-btn flux-hit-btn"
                style={{
                  padding: '5px 11px',
                  fontSize: '11.5px',
                  borderRadius: '999px',
                  background: net.ssid === form.ssid ? 'var(--card-muted)' : 'var(--card-white)',
                  color: 'var(--text-dark)',
                  border: net.ssid === form.ssid ? '1px solid var(--border-dark)' : '1px solid var(--border-light)'
                }}
              >
                <span>{net.ssid}</span>
                <span className="u19 u2">({net.rssi} dBm)</span>
              </button>
            ))}
          </div>
        </div>
      )}

      <div className="flux-grid-2">
        <SettingRow id="cfg-ssid" label="WI-FI NETWORK (SSID) *">
          <input
            id="cfg-ssid"
            type="text"
            name="ssid"
            value={form.ssid}
            onChange={handleChange}
            onKeyDown={(e) => {
              if (e.key === 'Enter') {
                e.preventDefault()
                e.currentTarget.blur()
              }
            }}
            enterKeyHint="done"
            autoComplete="off"
            autoCapitalize="none"
            autoCorrect="off"
            spellCheck={false}
            maxLength={32}
            placeholder="Your 2.4GHz Wi-Fi Name"
            className="flux-field-input"
            style={{ fontSize: '16px' }}
          />
        </SettingRow>

        <SettingRow id="cfg-pass" label="WI-FI PASSWORD">
          <div className="u64">
            <input
              id="cfg-pass"
              type={showPass ? 'text' : 'password'}
              name="pass"
              value={form.pass}
              onChange={handleChange}
              onKeyDown={(e) => {
                if (e.key === 'Enter') {
                  e.preventDefault()
                  e.currentTarget.blur()
                }
              }}
              enterKeyHint="done"
              autoComplete="new-password"
              maxLength={63}
              placeholder="Enter password"
              className="flux-field-input u115"
              style={{ fontSize: '16px' }}
            />
            <PasswordEyeBtn
              visible={showPass}
              onClick={() => setShowPass((v) => !v)}
              label={showPass ? 'Hide password' : 'Show password'}
            />
          </div>
        </SettingRow>
      </div>

      {savedWifis.length > 0 && (
        <div className="u87 u116 u41">
          <div className="u24 u3 u2 u46 u40">SAVED WI-FI NETWORKS (AUTO-SWITCH · UP TO 3)</div>
          <div className="u0 u12 u8">
            {savedWifis.map((s, idx) => (
              <span
                key={s + idx}
                style={{
                  display: 'inline-flex',
                  alignItems: 'center',
                  gap: '6px',
                  padding: '4px 10px',
                  borderRadius: '999px',
                  fontSize: '11.5px',
                  fontWeight: idx === 0 ? 700 : 600,
                  background: idx === 0 ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-muted)',
                  color: idx === 0 ? '#0EA5E9' : 'var(--text-dark)',
                  border: idx === 0 ? '1px solid rgba(14, 165, 233, 0.4)' : '1px solid var(--border-light)'
                }}
              >
                <span>{idx === 0 ? '★ ' : ''}{s}</span>
                <button
                  type="button"
                  title="Remove saved Wi-Fi"
                  onClick={() => removeSavedWifi(s, idx)}
                  style={{
                    border: 'none',
                    background: 'transparent',
                    color: 'var(--text-muted)',
                    cursor: 'pointer',
                    padding: 0,
                    fontSize: '13px',
                    lineHeight: 1
                  }}
                >
                  ×
                </button>
              </span>
            ))}
          </div>
        </div>
      )}
    </div>
  )
}
