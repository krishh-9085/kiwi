import React from 'react'
import { AudioLines } from '../Icons'

const SOUND_FX_BUTTONS = [
  { id: 'coin', label: 'Coin' },
  { id: 'giggle', label: 'Giggle' },
  { id: 'laser', label: 'Laser' },
  { id: 'fanfare', label: 'Fanfare' },
  { id: 'sparkle', label: 'Sparkle' },
  { id: 'love', label: 'Love' },
  { id: 'kiss', label: 'Kiss' },
  { id: 'surprised', label: 'Surprised' },
  { id: 'violin', label: 'Sad Violin' },
  { id: 'sleepy', label: 'Yawn' },
  { id: 'laugh', label: 'Laugh' },
  { id: 'cry', label: 'Cry' },
  { id: 'chime', label: 'Chime' },
  { id: 'fart', label: 'Cheeky' },
]

export default function SoundboardCard({ onTriggerSoundFx }) {
  return (
    <div className="flux-white-card u0 u15 u45" style={{ padding: '12px 16px' }}>
      <div className="flux-card-header u57">
        <span className="flux-card-title">
          <AudioLines size={15} />
          <span>Soundboard FX</span>
        </span>
        <span className="u19 u3 u2">
          Synced face + buzzer
        </span>
      </div>
      <div className="flux-chip-row">
        {SOUND_FX_BUTTONS.map((fx) => (
          <button
            key={fx.id}
            type="button"
            className="flux-hit-btn u78 u10 u23 u3 u17 u9 u22 u16"
            onClick={() => onTriggerSoundFx(fx)}
            style={{ background: 'var(--card-subtle)', border: '1px solid var(--border-light)', color: 'var(--text-dark)' }}
          >
            {fx.label}
          </button>
        ))}
      </div>
    </div>
  )
}
