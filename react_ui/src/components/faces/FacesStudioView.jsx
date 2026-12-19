import React, { useMemo } from 'react'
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
