import React, { useMemo, useState } from 'react'
import { ALL_SKINS } from '../../data/faceData'
import { useFaceActions } from './useFaceActions'
import OverlayControls from './OverlayControls'
import BannerCard from './BannerCard'
import SoundboardCard from './SoundboardCard'
import SkinsCard from './SkinsCard'
import EmotionsCard from './EmotionsCard'

export default function FacesStudioView({
  status,
  activeScreen: controlledScreen,
  onSetActiveScreen,
  onTriggerAction,
  onToast,
}) {
  const currentEmotion = status?.emotion || 'idle'
  const rawSkin = (status?.skin || 'kiwi').toLowerCase()
  const currentSkin = ALL_SKINS.some((s) => s.id === rawSkin) ? rawSkin : 'kiwi'
  const showMouth = status?.mouth ?? true
  const reducedMotion = status?.reducedMotion ?? false

  const [localFestival, setLocalFestival] = useState(null)
  const [localBirthday, setLocalBirthday] = useState(null)
  const festivalEnabled = localFestival ?? status?.festival?.enabled ?? status?.christmas?.enabled ?? true
  const birthdayValue = localBirthday !== null ? localBirthday : (status?.festival?.birthday ?? '')
  const todayFest = status?.festival?.today || null

  const handleFestivalToggle = async (checked) => {
    setLocalFestival(checked)
    const res = await onTriggerAction(`/do?fest_en=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      setLocalFestival(null)
      onToast?.('Device offline — Festival Cameos not changed')
      return
    }
    setLocalFestival(res.fest_en ?? checked)
    setTimeout(() => setLocalFestival(null), 400)
    onToast?.(`Festival Cameos ${checked ? 'Enabled' : 'Disabled'}`)
  }

  const handleBirthdaySave = async (mmdd) => {
    const clean = String(mmdd || '').trim()
    const res = await onTriggerAction(`/do?bday=${encodeURIComponent(clean)}`)
    if (!res || res.ok === false) {
      onToast?.(res?.error === 'invalid_birthday' ? 'Use valid MM-DD (e.g. 08-15)' : 'Device offline — Birthday not saved')
      return
    }
    setLocalBirthday(res.birthday || '')
    setTimeout(() => setLocalBirthday(null), 500)
    onToast?.(res.birthday ? `Birthday saved: ${res.birthday}` : 'Birthday cleared')
  }

  const activeSkinObj = useMemo(
    () => ALL_SKINS.find((s) => s.id.toLowerCase() === currentSkin.toLowerCase()),
    [currentSkin]
  )

  const {
    activeScreen,
    sendBanner,
    handleStopBanner,
    handleToggleMouth,
    handleToggleReducedMotion,
    handleScreenToggle,
    handleRestoreNormal,
    handleTriggerEmotion,
    handleSwitchSkin,
    handleTriggerSoundFx,
  } = useFaceActions({
    controlledScreen,
    onSetActiveScreen,
    showMouth,
    reducedMotion,
    onTriggerAction,
    onToast,
  })

  return (
    <div className="u0 u15 u89">
      <OverlayControls
        activeScreen={activeScreen}
        onScreenToggle={handleScreenToggle}
        onRestoreNormal={handleRestoreNormal}
      />

      <BannerCard
        onSendBanner={sendBanner}
        onStopBanner={handleStopBanner}
      />

      <SoundboardCard onTriggerSoundFx={handleTriggerSoundFx} />

      <div className="flux-white-card">
        <div className="kv-row-between u110">
          <label className="flux-toggle" style={{ '--toggle-accent': '#DC2626' }}>
            <input type="checkbox" checked={festivalEnabled} onChange={(e) => handleFestivalToggle(e.target.checked)} />
            <span className="flux-toggle-slider" />
            <span className="u11 u3 u4">Festival Cameos</span>
          </label>
          <span style={{
            fontSize: '10px', fontWeight: 800, padding: '2px 8px', borderRadius: '999px',
            background: todayFest ? 'rgba(220,38,38,0.15)' : 'var(--card-muted)',
            color: todayFest ? '#DC2626' : 'var(--text-muted)'
          }}>
            {todayFest ? `Today: ${todayFest}` : 'No festival today'}
          </span>
        </div>
        <div className="u18 u2 u101 u38">
          Har festival par Kiwi khud design karke face dikhayega — Diwali, Holi, Christmas, birthday sab.
        </div>
        <form
          className="u0 u1 u7"
          style={{ marginTop: '8px', gap: '6px' }}
          onSubmit={(e) => {
            e.preventDefault()
            const val = new FormData(e.currentTarget).get('bday') || ''
            handleBirthdaySave(val)
          }}
        >
          <label htmlFor="faces-bday" className="u18 u13 u2 u16">Birthday (MM-DD):</label>
          <input
            id="faces-bday"
            name="bday"
            type="text"
            key={birthdayValue || 'empty'}
            defaultValue={birthdayValue || ''}
            placeholder="e.g. 08-15"
            maxLength={5}
            className="flux-input"
            style={{ width: '86px', padding: '4px 8px', fontSize: '11.5px' }}
          />
          <button type="submit" className="flux-btn-sm" style={{ padding: '4px 8px', fontSize: '11px' }}>Save</button>
          {birthdayValue && (
            <button
              type="button"
              className="flux-btn-sm"
              style={{ padding: '4px 8px', fontSize: '11px' }}
              onClick={() => handleBirthdaySave('')}
            >
              Clear
            </button>
          )}
        </form>
      </div>

      <SkinsCard
        currentSkin={currentSkin}
        activeSkinLabel={activeSkinObj?.label || currentSkin}
        showMouth={showMouth}
        reducedMotion={reducedMotion}
        onToggleMouth={handleToggleMouth}
        onToggleReducedMotion={handleToggleReducedMotion}
        onSwitchSkin={handleSwitchSkin}
      />

      <EmotionsCard
        currentEmotion={currentEmotion}
        onTriggerEmotion={handleTriggerEmotion}
      />
    </div>
  )
}
