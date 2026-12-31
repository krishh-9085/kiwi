import { useState, useEffect, useRef, useCallback } from 'react'
import { getPersonalityMeta } from '../../data/personalities'
import { formatTime24To12 } from './homeUtils'

function readStoredVol() {
  try {
    const v = Number(localStorage.getItem('kiwi_last_vol'))
    return Number.isFinite(v) && v > 0 && v <= 100 ? v : 70
  } catch {
    return 70
  }
}

export function useHomeControls(status, config, connected, isListeningProp, onMicToggle, onTriggerAction, onToast, onRefresh) {
  const serverVol = status?.volume != null
    ? Math.round(status.volume / 5) * 5
    : (config?.volume != null ? Math.round(config.volume / 5) * 5 : 70)
  const serverBright = status?.brightness != null
    ? Math.max(5, Math.round(status.brightness / 5) * 5)
    : (config?.brightness != null ? Math.max(5, Math.round(config.brightness / 5) * 5) : 40)
  const serverNightBright = status?.nightBrightness != null
    ? Math.max(5, Math.round(status.nightBrightness / 5) * 5)
    : (config?.nightBrightness != null ? Math.max(5, Math.round(config.nightBrightness / 5) * 5) : 10)
  const serverRgbBright = status?.rgbLed?.brightness != null
    ? Math.round(status.rgbLed.brightness / 5) * 5
    : (config?.rgbLed?.brightness != null ? Math.round(config.rgbLed.brightness / 5) * 5 : 65)

  const [sliderDrafts, setSliderDrafts] = useState({})
  const [lastUnmutedVol, setLastUnmutedVolState] = useState(readStoredVol)
  const sliderDraftTimersRef = useRef({})
  const sliderMetaRef = useRef({})
  const sliderTimersRef = useRef({})

  const setLastUnmutedVol = useCallback((v) => {
    setLastUnmutedVolState(v)
    try { localStorage.setItem('kiwi_last_vol', String(v)) } catch { /* ignore */ }
  }, [])

  const vol = sliderDrafts.vol ?? serverVol
  const bright = sliderDrafts.bright ?? serverBright
  const nightBright = sliderDrafts.nightBright ?? serverNightBright
  const rgbBright = sliderDrafts.rgbBright ?? serverRgbBright

  const clearSliderDraftSoon = useCallback((key, holdMs = 1500) => {
    const prevTimer = sliderDraftTimersRef.current[key]
    if (prevTimer) clearTimeout(prevTimer)
    sliderDraftTimersRef.current[key] = setTimeout(() => {
      delete sliderDraftTimersRef.current[key]
      setSliderDrafts((prev) => {
        if (!(key in prev)) return prev
        const next = { ...prev }
        delete next[key]
        return next
      })
    }, holdMs)
  }, [])

  const setSliderDraftHold = useCallback((key, nextVal, holdMs = 1500) => {
    setSliderDrafts((prev) => ({ ...prev, [key]: nextVal }))
    if (holdMs > 0) {
      clearSliderDraftSoon(key, holdMs)
    } else if (sliderDraftTimersRef.current[key]) {
      clearTimeout(sliderDraftTimersRef.current[key])
      delete sliderDraftTimersRef.current[key]
    }
  }, [clearSliderDraftSoon])

  const pushSliderValue = useCallback((key, url, immediate = false) => {
    const rec = sliderMetaRef.current[key] || { lastAt: 0, lastUrl: '' }
    if (immediate) {
      if (sliderTimersRef.current[key]) {
        clearTimeout(sliderTimersRef.current[key])
        delete sliderTimersRef.current[key]
      }
      if (rec.lastUrl !== url) {
        sliderMetaRef.current[key] = { lastAt: Date.now(), lastUrl: url }
        onTriggerAction?.(url)
      }
      return
    }
    const now = Date.now()
    const wait = 180 - (now - rec.lastAt)
    if (wait <= 0) {
      if (sliderTimersRef.current[key]) {
        clearTimeout(sliderTimersRef.current[key])
        delete sliderTimersRef.current[key]
      }
      sliderMetaRef.current[key] = { lastAt: now, lastUrl: url }
      onTriggerAction?.(url)
    } else {
      if (sliderTimersRef.current[key]) clearTimeout(sliderTimersRef.current[key])
      sliderTimersRef.current[key] = setTimeout(() => {
        delete sliderTimersRef.current[key]
        sliderMetaRef.current[key] = { lastAt: Date.now(), lastUrl: url }
        onTriggerAction?.(url)
      }, wait)
    }
  }, [onTriggerAction])

  useEffect(() => () => {
    Object.values(sliderTimersRef.current).forEach((t) => clearTimeout(t))
    Object.values(sliderDraftTimersRef.current).forEach((t) => clearTimeout(t))
  }, [])

  const [promptText, setPromptText] = useState('')
  const [sendingPrompt, setSendingPrompt] = useState(false)
  const [localSleeping, setLocalSleeping] = useState(null)
  const [localGreetings, setLocalGreetings] = useState(null)
  const [localFestival, setLocalFestival] = useState(null)
  const [localBirthday, setLocalBirthday] = useState(null)
  const [localHungerEnabled, setLocalHungerEnabled] = useState(null)
  const [localWwEnabled, setLocalWwEnabled] = useState(null)
  const [localWwModel, setLocalWwModel] = useState(null)
  const [localBoredomEnabled, setLocalBoredomEnabled] = useState(null)
  const [localBoredomMins, setLocalBoredomMins] = useState(null)
  const [localPersonality, setLocalPersonality] = useState(null)

  const serverSleeping = Boolean(
    status?.sleeping === true || status?.sleeping === 1 ||
    status?.sleeping === 'true' || status?.sleeping === '1' ||
    status?.emotion === 'sleeping' || status?.state === 'sleep' ||
    status?.state === 'sleeping'
  )
  const isSleeping = localSleeping !== null ? localSleeping : serverSleeping
  const isListening = isListeningProp ?? Boolean(status?.state?.toLowerCase().includes('listen') || status?.emotion === 'listening')
  const isSpeaking = status?.state?.toLowerCase().includes('speak') || status?.emotion === 'speaking'

  const wwEnabled = localWwEnabled ?? status?.wakeWord?.enabled ?? config?.wakeWord?.enabled ?? true
  const serverWwModel = status?.wakeWord?.model ?? config?.wakeWord?.model ?? 1
  const wwModel = localWwModel !== null ? Number(localWwModel) : Number(serverWwModel)
  const wakeWordNameFor = (m) => (m === 4 ? 'Hey Kiwi 6.0' : m === 3 ? 'Hey Kiwi 4.0' : m === 2 ? 'Kiwi' : m === 1 ? 'Hey Kiwi' : 'Alexa')
  const currentWakeWordName = localWwModel !== null
    ? wakeWordNameFor(wwModel)
    : (status?.wakeWord?.name || config?.wakeWord?.name || wakeWordNameFor(wwModel))

  const boredomEnabled = localBoredomEnabled ?? status?.boredom ?? config?.boredom?.enabled ?? false
  const boredomMins = String(localBoredomMins ?? status?.boredom_mins ?? config?.boredom?.minutes ?? 2)
  const greetingsEnabled = localGreetings ?? status?.greetings?.enabled ?? config?.greetings?.enabled ?? false
  const festivalEnabled = localFestival ?? status?.festival?.enabled ?? config?.festival?.enabled ?? status?.christmas?.enabled ?? true
  const birthdayValue = localBirthday !== null ? localBirthday : (status?.festival?.birthday ?? config?.festival?.birthday ?? '')
  const hungerEnabled = localHungerEnabled ?? status?.hunger_en ?? config?.hunger?.enabled ?? true
  const hungerState = status?.hunger || 'satisfied'
  const timerRinging = Boolean(status?.timer_ringing)
  const currentPersonality = localPersonality || status?.personality || config?.personality || 'friendly'

  const handleToggleMute = useCallback(() => {
    if (vol > 0) {
      setLastUnmutedVol(vol)
      setSliderDraftHold('vol', 0)
      pushSliderValue('vol', '/do?vol=0&commit=1', true)
    } else {
      const restoreVol = lastUnmutedVol > 0 ? lastUnmutedVol : 70
      setSliderDraftHold('vol', restoreVol)
      pushSliderValue('vol', `/do?vol=${restoreVol}&commit=1`, true)
    }
  }, [vol, lastUnmutedVol, setLastUnmutedVol, setSliderDraftHold, pushSliderValue])

  const handleSpeakerPreset = useCallback((mode) => {
    let targetVol = 70
    if (mode === 'whisper') {
      if (vol > 0 && vol <= 30) targetVol = lastUnmutedVol > 30 ? lastUnmutedVol : 70
      else { if (vol > 30) setLastUnmutedVol(vol); targetVol = 25 }
    } else if (mode === 'loud') {
      if (vol >= 90) targetVol = 70
      else { if (vol > 0 && vol < 90) setLastUnmutedVol(vol); targetVol = 95 }
    }
    setSliderDraftHold('vol', targetVol)
    pushSliderValue('vol', `/do?vol=${targetVol}&commit=1`, true)
    onToast?.(targetVol <= 30 ? `Whisper mode (${targetVol}%)` : (targetVol >= 90 ? `Loud boost (${targetVol}%)` : `Normal volume (${targetVol}%)`))
  }, [vol, lastUnmutedVol, setLastUnmutedVol, setSliderDraftHold, pushSliderValue, onToast])

  const handleMicToggle = async () => {
    if (onMicToggle) return onMicToggle()
    if (isListening) {
      const res = await onTriggerAction('/do?record=0')
      if (!res || res.ok === false) return onToast('Failed to stop listening — check connection')
      onToast('Listening stopped')
    } else {
      if (!connected) return onToast('Kiwi is offline — cannot start listening')
      const res = await onTriggerAction('/do?record=1')
      if (!res || res.ok === false) return onToast('Failed to reach Kiwi')
      onToast('Kiwi is listening...')
    }
  }

  const handleSendPrompt = async (textToSend) => {
    const q = (textToSend || promptText).trim()
    if (!q) return
    if (!connected) return onToast('Kiwi is offline — check connection before sending')
    setSendingPrompt(true)
    const res = await onTriggerAction('/do', { ask: q })
    setSendingPrompt(false)
    if (!res || res.ok === false) {
      return onToast(res?.reason === 'ota_in_progress' ? 'OTA update in progress' : 'Failed to send prompt to Kiwi')
    }
    if (!textToSend) setPromptText('')
    onToast(`Sent prompt: "${q}"`)
  }

  const handleQuickSoundFx = async (fxId, label) => {
    const res = await onTriggerAction(`/do?sound=${encodeURIComponent(fxId)}`)
    if (!res || res.ok === false) return onToast('Device offline — FX did not play')
    onToast(`Played FX: ${label}`)
  }

  const runOptimisticToggle = async (setter, url, checked, okKey, errMsg, okMsg) => {
    setter(checked)
    const res = await onTriggerAction(url)
    if (!res || res.ok === false) {
      setter(null)
      onToast(errMsg)
      return
    }
    setter(res[okKey] ?? checked)
    setTimeout(() => setter(null), 400)
    onToast(okMsg)
  }

  const handleSleepToggle = async () => {
    const nextSleeping = !isSleeping
    setLocalSleeping(nextSleeping)
    const res = onTriggerAction ? await onTriggerAction(`/do?sleep=${nextSleeping ? '1' : '0'}`) : null
    setLocalSleeping(null)
    if (onTriggerAction && (!res || res.ok === false)) {
      return onToast?.('Device offline — could not update sleep state')
    }
    onToast?.(nextSleeping ? 'Putting Kiwi to sleep...' : 'Waking Kiwi up...')
  }

  const handleWakeWordToggle = (checked) =>
    runOptimisticToggle(setLocalWwEnabled, `/do?ww_en=${checked ? '1' : '0'}`, checked, 'ww_en', 'Device offline — Wake Word not changed', `Wake Word ${checked ? 'Activated' : 'Disabled'}`)

  const handleWakeWordModelChange = async (nextModel) => {
    const numModel = Number(nextModel)
    if (numModel === wwModel) return
    setLocalWwModel(numModel)
    const res = await onTriggerAction(`/do?ww_model=${numModel}`)
    if (!res || res.ok === false) {
      setLocalWwModel(null)
      return onToast('Device offline — Wake Word model not changed')
    }
    setLocalWwModel(res.ww_model != null ? Number(res.ww_model) : numModel)
    setTimeout(() => setLocalWwModel(null), 500)
    const label = res.name || wakeWordNameFor(numModel)
    const co = res.cutoff != null ? ` (cutoff ${Number(res.cutoff).toFixed(2)})` : ''
    onToast(`Wake Word switched to "${label}"${co}`)
    onRefresh?.()
  }

  const handleBoredomToggle = (checked) =>
    runOptimisticToggle(setLocalBoredomEnabled, `/do?boredom=${checked ? '1' : '0'}`, checked, 'boredom', 'Device offline — Idle Chatter not changed', `Autonomous Idle Chatter ${checked ? 'Enabled' : 'Disabled'}`)

  const handleBoredomInterval = async (mins) => {
    setLocalBoredomMins(String(mins))
    const res = await onTriggerAction(`/do?boredom_mins=${mins}`)
    setLocalBoredomMins(null)
    if (!res || res.ok === false) return onToast('Device offline — interval not updated')
    onToast(`Idle chatter ~every ${mins}m (backs off if unanswered, paused in quiet hours)`)
  }

  const handleGreetingsToggle = (checked) =>
    runOptimisticToggle(setLocalGreetings, `/do?greet_en=${checked ? '1' : '0'}`, checked, 'greet_en', 'Device offline — Greetings not changed', `Greetings ${checked ? 'Enabled' : 'Disabled'}`)

  const handleFestivalToggle = (checked) =>
    runOptimisticToggle(setLocalFestival, `/do?fest_en=${checked ? '1' : '0'}`, checked, 'fest_en', 'Device offline — Festival Cameos not changed', `Festival Cameos ${checked ? 'Enabled' : 'Disabled'}`)

  const handleBirthdaySave = async (mmdd) => {
    const clean = String(mmdd || '').trim()
    const res = await onTriggerAction(`/do?bday=${encodeURIComponent(clean)}`)
    if (!res || res.ok === false) {
      onToast(res?.error === 'invalid_birthday' ? 'Use valid MM-DD (e.g. 08-15)' : 'Device offline — Birthday not saved')
      return false
    }
    setLocalBirthday(res.birthday || '')
    setTimeout(() => setLocalBirthday(null), 500)
    onToast(res.birthday ? `Birthday saved: ${res.birthday}` : 'Birthday cleared')
    onRefresh?.()
    return true
  }

  const handleHungerToggle = (checked) =>
    runOptimisticToggle(setLocalHungerEnabled, `/do?hunger_en=${checked ? '1' : '0'}`, checked, 'hunger_en', 'Device offline — Hunger Routine not changed', `Meal & Hunger Routine ${checked ? 'Enabled' : 'Disabled'}`)

  const handleFeedKiwi = async () => {
    const res = await onTriggerAction('/do?feed=1')
    if (!res || res.ok === false) {
      return onToast((res?.reason === 'angry' || hungerState === 'angry') ? 'Kiwi is angry! Hold top 1.2s, 4× tap, or apologize first.' : 'Device offline — could not feed Kiwi')
    }
    onToast(res.fed ? 'Yummy! Kiwi is fed and happy!' : (hungerState === 'angry' ? 'Kiwi is angry! Hold top 1.2s, 4× tap, or apologize first.' : 'Kiwi is already full!'))
  }

  const handleApologizeKiwi = async () => {
    const res = await onTriggerAction('/do?apologize=1')
    if (!res || res.ok === false) return onToast('Device offline — could not send apology')
    onToast(res.reconciled ? 'Kiwi forgave you and is giggling!' : 'Kiwi is not angry right now.')
  }

  const handleTriggerSnack = async () => {
    if (!hungerEnabled) return onToast('Enable Meal & Hunger Routine first')
    const res = await onTriggerAction('/do?hunger=snack')
    if (!res || res.ok === false) return onToast('Device offline — could not trigger snack')
    onToast('Kiwi feels hungry! Feed within 5 minutes.')
  }

  const handleStartTimer = async (sec) => {
    const res = await onTriggerAction(`/do?timer=${sec}`)
    if (!res || res.ok === false) return onToast('Device offline — could not start timer')
    onToast(`Timer started for ${Math.round(sec / 60)}m!`)
  }

  const handleStopTimer = async () => {
    const res = await onTriggerAction(`/do?timer=${timerRinging ? 'stop' : 'cancel'}`)
    if (!res || res.ok === false) return onToast('Device offline — could not stop timer')
    onToast(timerRinging ? 'Timer alarm silenced!' : 'Timer cancelled.')
  }

  const handlePersonalitySelect = async (modeId) => {
    setLocalPersonality(modeId)
    const meta = getPersonalityMeta(modeId)
    if (!onTriggerAction) return setLocalPersonality(null)
    const res = await onTriggerAction(`/do?personality=${encodeURIComponent(modeId)}`)
    setLocalPersonality(null)
    if (!res || res.ok === false) return onToast?.('Device offline — personality not switched')
    onToast?.(`Personality switched to ${meta.label}!`)
  }

  const simpleAction = async (url, errMsg, okMsg) => {
    const res = await onTriggerAction(url)
    if (!res || res.ok === false) return onToast(errMsg)
    onToast(okMsg)
  }

  const handleSnooze = async (mins = 15) => {
    const prevSleeping = isSleeping
    setLocalSleeping(false)
    const res = await onTriggerAction(`/do?snooze=${mins}`)
    if (!res || res.ok === false) {
      setLocalSleeping(prevSleeping)
      return onToast('Device offline — could not snooze')
    }
    setLocalSleeping(null)
    onToast(`Snoozed sleep for ${mins} minutes`)
  }

  return {
    vol, bright, nightBright, rgbBright,
    setLastUnmutedVol, setSliderDraftHold, clearSliderDraftSoon, pushSliderValue,
    promptText, setPromptText, sendingPrompt,
    isListening, isSpeaking, isSleeping,
    wwEnabled, wwModel, currentWakeWordName,
    boredomEnabled, boredomMins, greetingsEnabled, festivalEnabled, birthdayValue, hungerEnabled,
    currentPersonality,
    handleToggleMute, handleSpeakerPreset, handleMicToggle, handleSendPrompt, handleQuickSoundFx,
    handleSleepToggle, handleWakeWordToggle, handleWakeWordModelChange,
    handleBoredomToggle, handleBoredomInterval, handleGreetingsToggle, handleFestivalToggle, handleBirthdaySave, handleHungerToggle,
    handleFeedKiwi, handleApologizeKiwi, handleTriggerSnack,
    handleStartTimer, handleStopTimer, handlePersonalitySelect, handleSnooze,
    handleClearConversation: () => simpleAction('/do?e=clear', 'Device offline — could not clear chat', 'Started a fresh topic!'),
    handleCircadianToggle: (checked) => simpleAction(`/do?circ_en=${checked ? '1' : '0'}`, 'Device offline — Sleep Schedule not changed', `Sleep Schedule ${checked ? 'Enabled' : 'Disabled'}`),
    handleCircStartChange: (val) => simpleAction(`/do?circ_start=${encodeURIComponent(val)}`, 'Device offline — Sleep time not updated', `Sleep time set to ${formatTime24To12(val)}`),
    handleCircEndChange: (val) => simpleAction(`/do?circ_end=${encodeURIComponent(val)}`, 'Device offline — Wake time not updated', `Wake time set to ${formatTime24To12(val)}`),
    handleEcoSleepToggle: (checked) => simpleAction(`/do?eco_sleep=${checked ? '1' : '0'}`, 'Device offline — Sleep power mode not changed', checked ? 'Eco Hardware Deep Sleep enabled' : 'Desk Mode enabled (Wi-Fi & Zzz live)'),
    handleTzChange: (val) => simpleAction(`/do?tz_min=${encodeURIComponent(val)}`, 'Device offline — Timezone not updated', 'Timezone updated & NTP syncing...'),
    handleNightModeChange: (mode) => simpleAction(`/do?night_mode=${mode}`, 'Device offline — Night Mode not changed', `Night Mode set to ${mode === 0 ? 'Same' : (mode === 1 ? 'Dim' : 'Screen Off')}`),
    handleIdleDimToggle: (checked) => simpleAction(`/do?idle_dim=${checked ? '1' : '0'}`, 'Device offline — Auto Dim not changed', checked ? 'Auto Dim enabled (dims after 60s idle)' : 'Auto Dim OFF (always stays bright)'),
    handleRgbToggle: (checked) => simpleAction(`/do?rgb_en=${checked ? '1' : '0'}`, 'Device offline — NeoPixel LED not changed', `NeoPixel LED ${checked ? 'Enabled' : 'Disabled'}`)
  }
}
