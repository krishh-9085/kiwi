import React, { useEffect, useState, useCallback } from 'react'
import { CloudSun, Volume2 } from '../../Icons'
import { SettingRow } from '../fields'

export default function IntegrationsSection({
  form,
  handleChange
}) {
  const [bridgeStatus, setBridgeStatus] = useState('checking') // checking | online | offline | unset
  const [locBusy, setLocBusy] = useState(false)
  const [locMsg, setLocMsg] = useState('')

  const applyField = useCallback((name, value) => {
    handleChange({ target: { name, value: String(value), type: 'text' } })
  }, [handleChange])

  const handleAutoDetectLocation = useCallback(async () => {
    setLocBusy(true)
    setLocMsg('Detecting location...')

    const fallbackToIp = async () => {
      const res = await fetch('https://ipwho.is/', { cache: 'no-store' })
      if (!res.ok) throw new Error('IP lookup failed')
      const data = await res.json()
      if (!data || data.success === false || typeof data.latitude !== 'number' || typeof data.longitude !== 'number') {
        throw new Error('Invalid IP location response')
      }
      const lat = data.latitude.toFixed(4)
      const lon = data.longitude.toFixed(4)
      const city = data.city || data.region || form.wthr_city || 'My City'
      applyField('wthr_city', city)
      applyField('wthr_lat', lat)
      applyField('wthr_lon', lon)
      setLocMsg(`Detected (IP): ${city} (${lat}, ${lon}) — Save to apply`)
    }

    try {
      if (window.isSecureContext && navigator.geolocation) {
        await new Promise((resolve, reject) => {
          navigator.geolocation.getCurrentPosition(
            async (pos) => {
              try {
                const lat = pos.coords.latitude.toFixed(4)
                const lon = pos.coords.longitude.toFixed(4)
                applyField('wthr_lat', lat)
                applyField('wthr_lon', lon)
                let cityLabel = form.wthr_city || ''
                try {
                  const geoRes = await fetch(
                    `https://nominatim.openstreetmap.org/reverse?format=json&lat=${lat}&lon=${lon}&zoom=12`,
                    { cache: 'no-store' }
                  )
                  if (geoRes.ok) {
                    const g = await geoRes.json()
                    const a = g.address || {}
                    cityLabel = a.suburb || a.city_district || a.city || a.town || a.village || a.state || cityLabel
                    if (cityLabel) applyField('wthr_city', cityLabel)
                  }
                } catch {
                  // Coordinates already filled even if reverse geocode fails
                }
                setLocMsg(`Detected (GPS): ${cityLabel || 'Location'} (${lat}, ${lon}) — Save to apply`)
                resolve()
              } catch (e) {
                reject(e)
              }
            },
            () => reject(new Error('gps_denied')),
            { enableHighAccuracy: true, timeout: 8000, maximumAge: 60000 }
          )
        })
      } else {
        await fallbackToIp()
      }
    } catch {
      try {
        await fallbackToIp()
      } catch {
        setLocMsg('Could not detect location automatically. Type city name and tap Find.')
      }
    } finally {
      setLocBusy(false)
    }
  }, [applyField, form.wthr_city])

  const handleFindCity = useCallback(async () => {
    const q = (form.wthr_city || '').trim()
    if (q.length < 2) {
      setLocMsg('Enter a city name first (e.g. Mumbai, Delhi Cantt).')
      return
    }
    setLocBusy(true)
    setLocMsg(`Searching "${q}"...`)
    try {
      const res = await fetch(
        `https://geocoding-api.open-meteo.com/v1/search?name=${encodeURIComponent(q)}&count=1&format=json`,
        { cache: 'no-store' }
      )
      if (!res.ok) throw new Error('Geocoding failed')
      const data = await res.json()
      const hit = data && Array.isArray(data.results) ? data.results[0] : null
      if (!hit) {
        setLocMsg(`No match found for "${q}". Try a nearby city name.`)
        return
      }
      const lat = Number(hit.latitude).toFixed(4)
      const lon = Number(hit.longitude).toFixed(4)
      applyField('wthr_lat', lat)
      applyField('wthr_lon', lon)
      setLocMsg(`Found: ${hit.name}${hit.admin1 ? ', ' + hit.admin1 : ''} (${lat}, ${lon}) — Save to apply`)
    } catch {
      setLocMsg('City lookup failed. Check internet connection.')
    } finally {
      setLocBusy(false)
    }
  }, [applyField, form.wthr_city])

  const checkBridge = useCallback(async () => {
    if (!form.music_url || !form.music_url.trim()) {
      setBridgeStatus('unset')
      return
    }
    try {
      const res = await fetch('/api/music/ping', { cache: 'no-store' })
      if (!res.ok) {
        setBridgeStatus('offline')
        return
      }
      const data = await res.json()
      if (!data.configured) setBridgeStatus('unset')
      else if (data.online) setBridgeStatus('online')
      else setBridgeStatus('offline')
    } catch {
      setBridgeStatus('offline')
    }
  }, [form.music_url])

  useEffect(() => {
    checkBridge()
    const id = setInterval(checkBridge, 15000)
    return () => clearInterval(id)
  }, [checkBridge])

  const dotColor =
    bridgeStatus === 'online' ? '#22c55e'
      : bridgeStatus === 'offline' ? '#ef4444'
      : bridgeStatus === 'checking' ? '#f59e0b'
      : '#94a3b8'
  const statusLabel =
    bridgeStatus === 'online' ? 'Online'
      : bridgeStatus === 'offline' ? 'Offline'
      : bridgeStatus === 'checking' ? 'Checking...'
      : 'Not set'
  return (
    <>
      <div className="flux-white-card">
        <div className="flux-card-header u0 u5 u1 u7 u12">
          <span className="flux-card-title">
            <CloudSun size={16} />
            <span>Weather</span>
          </span>
          <button
            type="button"
            onClick={handleAutoDetectLocation}
            disabled={locBusy}
            style={{
              background: 'rgba(14,165,233,0.12)',
              color: '#0284c7',
              border: '1px solid rgba(14,165,233,0.3)',
              borderRadius: 8,
              padding: '4px 10px',
              fontSize: 12,
              fontWeight: 600,
              cursor: locBusy ? 'wait' : 'pointer',
              opacity: locBusy ? 0.65 : 1
            }}
          >
            {locBusy ? 'Detecting...' : 'Auto Detect'}
          </button>
        </div>

        <div className="u43">
          <SettingRow id="cfg-wthr-city" label="City Name" compactLabel>
            <div style={{ display: 'flex', gap: 8, width: '100%' }}>
              <input
                id="cfg-wthr-city"
                type="text"
                name="wthr_city"
                value={form.wthr_city}
                onChange={handleChange}
                placeholder="e.g. Mumbai, New Delhi"
                className="flux-field-input"
                style={{ flex: 1 }}
              />
              <button
                type="button"
                onClick={handleFindCity}
                disabled={locBusy}
                style={{
                  background: 'var(--bg-subtle, rgba(148,163,184,0.14))',
                  color: 'var(--text-dark, #1e293b)',
                  border: '1px solid var(--border-light, rgba(148,163,184,0.35))',
                  borderRadius: 8,
                  padding: '0 12px',
                  fontSize: 12,
                  fontWeight: 600,
                  cursor: locBusy ? 'wait' : 'pointer',
                  whiteSpace: 'nowrap'
                }}
              >
                Find
              </button>
            </div>
          </SettingRow>
          {locMsg && (
            <small style={{ display: 'block', marginTop: 4, fontSize: 11, color: '#0284c7' }}>
              {locMsg}
            </small>
          )}
        </div>

        <div className="flux-grid-2">
          <SettingRow id="cfg-wthr-lat" label="Latitude (-90 to 90)" compactLabel>
            <input
              id="cfg-wthr-lat"
              type="number"
              step="any"
              min="-90"
              max="90"
              name="wthr_lat"
              value={form.wthr_lat}
              onChange={handleChange}
              placeholder="e.g. 19.0760"
              className="flux-field-input"
            />
          </SettingRow>

          <SettingRow id="cfg-wthr-lon" label="Longitude (-180 to 180)" compactLabel>
            <input
              id="cfg-wthr-lon"
              type="number"
              step="any"
              min="-180"
              max="180"
              name="wthr_lon"
              value={form.wthr_lon}
              onChange={handleChange}
              placeholder="e.g. 72.8777"
              className="flux-field-input"
            />
          </SettingRow>
        </div>
        <div className="u0 u12 u53" style={{ marginTop: '10px', marginBottom: '6px' }}>
          <label className="u14 u1 u74 u27 u13 u9 u4">
            <input type="checkbox" name="aqi_en" checked={form.aqi_en === '1'} onChange={handleChange} />
            AQI alerts (morning line &amp; Poor 201+ warnings)
          </label>
        </div>
        <small className="u37 u55 u2 u11">
          Used for Kiwi&apos;s OLED weather screen and local weather updates. AQI approx hai (CAMS model via Open-Meteo), CPCB station se alag ho sakta hai.
        </small>
      </div>

      <div className="flux-white-card">
        <div className="flux-card-header u0 u5 u1 u7 u12">
          <span className="flux-card-title">
            <Volume2 size={16} />
            <span>Laptop Music Relay</span>
          </span>
          <button
            type="button"
            onClick={checkBridge}
            title="Click to check Music Bridge status"
            style={{
              display: 'inline-flex',
              alignItems: 'center',
              gap: 6,
              background: 'transparent',
              border: 'none',
              cursor: 'pointer',
              fontSize: 12,
              fontWeight: 600,
              color: dotColor,
              padding: '2px 6px'
            }}
          >
            <span
              style={{
                width: 8,
                height: 8,
                borderRadius: '50%',
                backgroundColor: dotColor,
                boxShadow: bridgeStatus === 'online' ? '0 0 6px rgba(34,197,94,0.75)' : 'none',
                display: 'inline-block'
              }}
            />
            <span>{statusLabel}</span>
          </button>
        </div>

        <div className="u43">
          <SettingRow id="cfg-music-url" label="Laptop Music Relay URL (Stream Songs on Kiwi Speaker)" compactLabel>
            <input
              id="cfg-music-url"
              type="text"
              name="music_url"
              className="flux-input"
              placeholder="http://192.168.1.42:8765"
              value={form.music_url}
              onChange={handleChange}
            />
          </SettingRow>
          <small className="u37 u76 u2 u11">
            Run <code>tools/music_bridge/start_music_bridge.bat</code> on your laptop, paste its URL here, then say &ldquo;Kiwi Kesariya chalao&rdquo;.
          </small>
        </div>
      </div>
    </>
  )
}
