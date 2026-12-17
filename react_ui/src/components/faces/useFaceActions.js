import { useState, useCallback } from 'react'

export function useFaceActions({
  controlledScreen,
  onSetActiveScreen,
  showMouth,
  reducedMotion,
  onTriggerAction,
  onToast,
}) {
  const [internalScreen, setInternalScreen] = useState(null)

  const activeScreen = controlledScreen !== undefined ? controlledScreen : internalScreen
  const setActiveScreen = useCallback((val) => {
    setInternalScreen(val)
    onSetActiveScreen?.(val)
  }, [onSetActiveScreen])

  const notifyAction = useCallback((res, okMsg) => {
    if (!res || res.ok === false) {
      onToast('Device offline — command did not reach Kiwi.')
      return false
    }
    onToast(okMsg)
    return true
  }, [onToast])

  const sendBanner = useCallback(async (rawText) => {
    const txt = rawText.trim()
    if (!txt) return false
    const res = await onTriggerAction('/do', { banner: txt })
    if (notifyAction(res, `Scrolling "${txt}" on OLED display`)) {
      setActiveScreen(null)
      return true
    }
    return false
  }, [onTriggerAction, notifyAction, setActiveScreen])

  const handleStopBanner = useCallback(async () => {
    const res = await onTriggerAction('/do?stopbanner=1')
    if (notifyAction(res, 'OLED banner stopped.')) {
      setActiveScreen(null)
    }
  }, [onTriggerAction, notifyAction, setActiveScreen])

  const handleToggleMouth = useCallback(async () => {
    const nextVal = showMouth ? '0' : '1'
    const res = await onTriggerAction(`/do?mouth=${nextVal}`)
    notifyAction(res, showMouth ? 'Mouth hidden (speaking only)' : 'Mouth & Lips visible on OLED')
  }, [showMouth, onTriggerAction, notifyAction])

  const handleToggleReducedMotion = useCallback(async () => {
    const nextVal = reducedMotion ? '0' : '1'
    const res = await onTriggerAction(`/do?reduced_motion=${nextVal}`)
    notifyAction(
      res,
      reducedMotion
        ? 'Full lively idle motion restored'
        : 'Reduced Motion enabled (no sigh/yawn/head tilt)'
    )
  }, [reducedMotion, onTriggerAction, notifyAction])

  const handleScreenToggle = useCallback(async (mode, label, toastMsg) => {
    if (activeScreen === mode) {
      const res = await onTriggerAction('/do?e=idle&s=1')
      if (notifyAction(res, `${label} hidden. Normal face restored!`)) {
        setActiveScreen(null)
      }
    } else {
      const res = await onTriggerAction(`/do?e=${mode}&s=1`)
      if (notifyAction(res, toastMsg)) {
        setActiveScreen(mode)
      }
    }
  }, [activeScreen, onTriggerAction, notifyAction, setActiveScreen])

  const handleRestoreNormal = useCallback(async () => {
    const res = await onTriggerAction('/do?e=idle&s=1')
    if (notifyAction(res, 'Restored normal Kiwi face!')) {
      setActiveScreen(null)
    }
  }, [onTriggerAction, notifyAction, setActiveScreen])

  const handleTriggerEmotion = useCallback(async (emo) => {
    const res = await onTriggerAction(`/do?e=${encodeURIComponent(emo.id)}&s=1`)
    if (notifyAction(res, `Emotion triggered: ${emo.title}`)) {
      setActiveScreen(null)
    }
  }, [onTriggerAction, notifyAction, setActiveScreen])

  const handleSwitchSkin = useCallback(async (skin) => {
    const res = await onTriggerAction(`/do?skin=${encodeURIComponent(skin.id)}`)
    if (notifyAction(res, `Switched eye skin to ${skin.label}`)) {
      setActiveScreen(null)
    }
  }, [onTriggerAction, notifyAction, setActiveScreen])

  const handleTriggerSoundFx = useCallback(async (fx) => {
    const res = await onTriggerAction(`/do?sound=${encodeURIComponent(fx.id)}`)
    notifyAction(res, `Played FX: ${fx.label}`)
  }, [onTriggerAction, notifyAction])

  return {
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
  }
}
