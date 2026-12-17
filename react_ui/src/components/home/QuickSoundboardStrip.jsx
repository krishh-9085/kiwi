import React from 'react'
import { AudioLines } from '../Icons'
import { SOUNDBOARD_FX } from './homeOptions'

export default function QuickSoundboardStrip({ onPlayFx }) {
  return (
    <div className="u34 u6 u61 u65">
      <div className="u0 u5 u1" style={{ marginBottom: '7px' }}>
        <span className="u14 u1 u8 u11 u3 u4">
          <AudioLines size={13} color="var(--text-muted)" />
          <span>Audio Soundboard FX</span>
        </span>
        <span className="u35 u3 u2">Quick FX</span>
      </div>
      <div className="flux-chip-row">
        {SOUNDBOARD_FX.map((fx) => (
          <button
            key={fx.id}
            type="button"
            onClick={() => onPlayFx(fx.id, fx.lbl)}
            className="u62 u10 u25 u6 u4 u24 u3 u17 u9 u22 u16"
          >
            {fx.lbl}
          </button>
        ))}
      </div>
    </div>
  )
}
