import React from 'react'
import { Tooltip } from '../Tooltip'
import { Eye } from '../Icons'
import { ALL_SKINS, SKIN_FACES } from '../../data/faceData'
import PresetTile from './PresetTile'

export default function SkinsCard({
  currentSkin,
  activeSkinLabel,
  showMouth,
  reducedMotion,
  onToggleMouth,
  onToggleReducedMotion,
  onSwitchSkin,
}) {
  return (
    <div className="flux-white-card u0 u15 u53">
      <div
        className="flux-card-header u57 u12 u1"
        style={{ gap: '8px 12px' }}
      >
        <div className="u14 u1 u7 u16">
          <span className="flux-card-title u22">
            <Eye size={15} />
            <span>Eye Skins</span>
          </span>
          <span className="u19 u3 u72 u126 u90 u66 u10 u22">
            {activeSkinLabel}
          </span>
        </div>

        <div className="u0 u1 u7 u12">
          <div className="u14 u1 u7 u127 u10 u34 u6 u16">
            <span className="u18 u3 u2">
              Mouth
            </span>
            <Tooltip title={showMouth ? 'Disable OLED animated mouth' : 'Enable OLED animated mouth'}>
              <label className="flux-toggle flux-toggle-sm u58 u128 u129 u9" style={{ '--toggle-accent': '#06B6D4' }}>
                <input
                  type="checkbox"
                  checked={Boolean(showMouth)}
                  onChange={onToggleMouth}
                />
                <span className="flux-toggle-slider" />
                <span className="flux-sr-only">Toggle animated OLED mouth</span>
              </label>
            </Tooltip>
          </div>

          <div className="u14 u1 u7 u127 u10 u34 u6 u16">
            <span className="u18 u3 u2">
              Reduced Motion
            </span>
            <Tooltip title={reducedMotion ? 'Restore sigh, yawn, head tilt & normal blinks' : 'Disable sigh, yawn, head tilt & lower blink rate'}>
              <label className="flux-toggle flux-toggle-sm u58 u128 u129 u9" style={{ '--toggle-accent': '#8B5CF6' }}>
                <input
                  type="checkbox"
                  checked={Boolean(reducedMotion)}
                  onChange={onToggleReducedMotion}
                />
                <span className="flux-toggle-slider" />
                <span className="flux-sr-only">Toggle reduced idle motion</span>
              </label>
            </Tooltip>
          </div>
        </div>
      </div>

      <div className="flux-skin-strip">
        {ALL_SKINS.map((s) => (
          <PresetTile
            key={s.id}
            item={s}
            label={s.label}
            sub={s.sub}
            isActive={currentSkin.toLowerCase() === s.id.toLowerCase()}
            svgMarkup={SKIN_FACES[s.id] || ''}
            onSelect={onSwitchSkin}
            showCheck
          />
        ))}
      </div>
    </div>
  )
}
