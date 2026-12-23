import React from 'react'
import { CloudSun, Volume2 } from '../../Icons'
import { SettingRow } from '../fields'

export default function IntegrationsSection({
  form,
  handleChange
}) {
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
