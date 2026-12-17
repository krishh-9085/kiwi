import React, { useState } from 'react'
import { CloudSun, Mail, RefreshCw } from '../../Icons'
import { MAIL_INTERVAL_OPTIONS } from '../providers'
import { neutralBtnStyle, SettingRow, Select, SecretField } from '../fields'

export default function IntegrationsSection({
  form,
  setField,
  handleChange,
  isDirty,
  config,
  onTriggerAction,
  onToast
}) {
  const [checkingMail, setCheckingMail] = useState(false)
  const [mailTestInfo, setMailTestInfo] = useState(null)

  const handleCheckMail = async () => {
    if (isDirty('mail_url') || isDirty('mail_tok')) {
      onToast?.('Save Settings first so Kiwi tests your updated URL/token.')
      return
    }
    if (!onTriggerAction) return
    setCheckingMail(true)
    setMailTestInfo(null)
    try {
      const res = await onTriggerAction('/do?check_email=1')
      if (res && res.ok) {
        setMailTestInfo({ ok: true, unread: res.unread ?? 0, from: res.from || '', subject: res.subject || '' })
        onToast?.(`Gmail connected (${res.unread ?? 0} unread)`)
      } else {
        const errTxt = (res && res.error) ? res.error : 'Check failed'
        setMailTestInfo({ ok: false, error: errTxt })
        onToast?.(errTxt)
      }
    } finally {
      setCheckingMail(false)
    }
  }

  return (
    <>
      <div className="flux-white-card">
        <div className="flux-card-header">
          <span className="flux-card-title">
            <CloudSun size={16} />
            <span>Weather</span>
          </span>
        </div>

        <div className="u43">
          <SettingRow id="cfg-wthr-city" label="City Name" compactLabel>
            <input
              id="cfg-wthr-city"
              type="text"
              name="wthr_city"
              value={form.wthr_city}
              onChange={handleChange}
              placeholder="e.g. Mumbai, New Delhi"
              className="flux-field-input"
            />
          </SettingRow>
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
        <small className="u37 u55 u2 u11">
          Used for Kiwi&apos;s OLED weather screen and local weather updates.
        </small>
      </div>

      <div className="flux-white-card">
        <div className="flux-card-header u0 u5 u1 u7 u12">
          <span className="flux-card-title">
            <Mail size={16} />
            <span>Gmail Bridge &amp; Music Relay</span>
          </span>
          {config?.email?.unread > 0 && (
            <span className="u18 u3 u10" style={{ padding: '2px 9px', background: 'rgba(14,165,233,0.14)', color: 'var(--accent-sky)' }}>
              {config.email.unread} unread
            </span>
          )}
        </div>

        <div className="u43">
          <SettingRow id="cfg-mail-url" label="Apps Script Web App URL (or Deployment ID)" compactLabel>
            <input
              id="cfg-mail-url"
              type="text"
              name="mail_url"
              value={form.mail_url}
              onChange={handleChange}
              placeholder="https://script.google.com/macros/s/.../exec"
              className="flux-field-input"
            />
          </SettingRow>
        </div>

        <div className="flux-grid-2 u43">
          <SecretField
            id="cfg-mail-tok"
            name="mail_tok"
            label="Secret Token"
            value={form.mail_tok}
            isDirty={isDirty('mail_tok')}
            onChange={(v) => setField('mail_tok', v)}
            onClear={() => setField('mail_tok', '')}
            placeholder="kiwi_secret_9876"
          />

          <Select
            id="cfg-mail-mins"
            name="mail_mins"
            label="Check Interval (Min)"
            compactLabel
            value={String(form.mail_mins)}
            onChange={(e) => {
              const val = (e && typeof e === 'object' && e.target) ? e.target.value : e
              setField('mail_mins', String(val))
            }}
            options={MAIL_INTERVAL_OPTIONS}
          />
        </div>

        <div className="u0 u12 u1 u5 u45">
          <div className="u0 u12 u53">
            <label className="u14 u1 u74 u27 u13 u9 u4">
              <input type="checkbox" name="mail_alrt" checked={form.mail_alrt === '1'} onChange={handleChange} />
              Auto New-Mail Alerts
            </label>
            <label className="u14 u1 u74 u27 u13 u9 u4">
              <input type="checkbox" name="mail_spk" checked={form.mail_spk === '1'} onChange={handleChange} />
              Speak Aloud
            </label>
          </div>

          <button
            type="button"
            disabled={checkingMail}
            onClick={handleCheckMail}
            className="flux-btn"
            style={{ ...neutralBtnStyle, padding: '6px 13px', fontSize: '12px' }}
          >
            {checkingMail ? <RefreshCw size={13} className="spin-fast" /> : <Mail size={13} />}
            <span>{checkingMail ? 'Checking...' : 'Check Mail Now'}</span>
          </button>
        </div>

        {mailTestInfo && (
          <div
            style={{
              marginTop: '10px',
              padding: '8px 11px',
              borderRadius: '10px',
              fontSize: '12px',
              background: mailTestInfo.ok ? 'rgba(16,185,129,0.1)' : 'rgba(244,63,94,0.1)',
              color: mailTestInfo.ok ? 'var(--text-dark)' : '#F43F5E'
            }}
          >
            {mailTestInfo.ok
              ? (mailTestInfo.from
                  ? `Unread: ${mailTestInfo.unread} · Latest: ${mailTestInfo.from} — ${mailTestInfo.subject}`
                  : `Connected! Unread: ${mailTestInfo.unread} (Inbox empty)`)
              : `Error: ${mailTestInfo.error}`}
          </div>
        )}

        <div className="u41 u82 u73">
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
