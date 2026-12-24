import React, { useState, useEffect, useMemo } from 'react'
import { HALF_HOUR_OPTIONS, TZ_OPTIONS } from './homeOptions'
import { formatTime24To12, formatTimerMmSs, computeVitals, getSleepBadge } from './homeUtils'
import { useHomeControls } from './useHomeControls'
import { useReminderComposer } from './useReminderComposer'
import DesktopHome from './DesktopHome'
import MobileHome from './MobileHome'

export default function HomeView({
  status,
  config,
  connected = true,
  isListening: isListeningProp,
  onMicToggle,
  onTriggerAction,
  onToast,
  onRefresh,
  getBaseUrl
}) {
  const [isMobile, setIsMobile] = useState(() =>
    typeof window !== 'undefined' && window.matchMedia
      ? window.matchMedia('(max-width: 768px)').matches
      : false
  )

  useEffect(() => {
    if (typeof window === 'undefined' || !window.matchMedia) return
    const mq = window.matchMedia('(max-width: 768px)')
    const onMq = (e) => setIsMobile(e.matches)
    mq.addEventListener?.('change', onMq)
    return () => mq.removeEventListener?.('change', onMq)
  }, [])

  const controls = useHomeControls(status, config, connected, isListeningProp, onMicToggle, onTriggerAction, onToast, onRefresh)
  const composer = useReminderComposer(onTriggerAction, onToast)

  const ownerName = status?.owner || config?.memory?.name || config?.ownerName || config?.mem_name || 'Friend'
  const hostName = status?.host || 'kiwi.local'
  const vitals = computeVitals(status)

  const isBusy = status?.busy
  let statusBadge = 'READY'
  if (controls.isListening) statusBadge = 'LISTENING'
  else if (controls.isSpeaking) statusBadge = 'SPEAKING'
  else if (isBusy) statusBadge = 'THINKING'
  else if (controls.isSleeping) statusBadge = 'SLEEPING'

  const hungerState = status?.hunger || 'satisfied'
  const hungerMeal = status?.meal && status.meal !== 'generic' ? status.meal : 'snack'
  const hungerTimerStr = formatTimerMmSs(status?.hunger_sec ?? 0)
  const timerActive = Boolean(status?.timer_active)
  const timerRinging = Boolean(status?.timer_ringing)
  const timerRemainStr = formatTimerMmSs(status?.timer_remaining ?? 0)

  const remRinging = Boolean(status?.rem_ringing)
  const remRingLabel = status?.rem_ring_label || 'Reminder'
  const remindersList = Array.isArray(status?.reminders) ? status.reminders : []
  const waterReminder = remindersList.find((r) => {
    const l = String(r?.label || '').toLowerCase()
    return Number(r?.repeatSec) > 0 && (l.includes('paani') || l.includes('water'))
  })

  const circEnabled = status?.circadian?.enabled ?? config?.circadian?.enabled ?? true
  const circStartH = status?.circadian?.start ?? config?.circadian?.start ?? 23
  const circStartM = status?.circadian?.startMin ?? config?.circadian?.startMin ?? 0
  const circEndH = status?.circadian?.end ?? config?.circadian?.end ?? 7
  const circEndM = status?.circadian?.endMin ?? config?.circadian?.endMin ?? 0
  const circStart = status?.circadian?.startStr || config?.circadian?.startStr ||
    `${String(circStartH).padStart(2, '0')}:${String(circStartM).padStart(2, '0')}`
  const circEnd = status?.circadian?.endStr || config?.circadian?.endStr ||
    `${String(circEndH).padStart(2, '0')}:${String(circEndM).padStart(2, '0')}`
  const ecoSleepEnabled = status?.circadian?.ecoSleep ?? status?.power?.ecoSleep ?? config?.circadian?.ecoSleep ?? false
  const tzMin = String(status?.time?.tzMin ?? config?.tzMin ?? 330)
  const timeSynced = Boolean(status?.time?.synced)
  const localTimeStr = status?.time?.localTime || ''
  const nightMode = status?.nightMode ?? config?.nightMode ?? 1

  const startOptions = useMemo(() => {
    if (HALF_HOUR_OPTIONS.some((o) => o.val === circStart)) return HALF_HOUR_OPTIONS
    return [{ val: circStart, lbl: formatTime24To12(circStart) }, ...HALF_HOUR_OPTIONS]
  }, [circStart])

  const endOptions = useMemo(() => {
    if (HALF_HOUR_OPTIONS.some((o) => o.val === circEnd)) return HALF_HOUR_OPTIONS
    return [{ val: circEnd, lbl: formatTime24To12(circEnd) }, ...HALF_HOUR_OPTIONS]
  }, [circEnd])

  const tzOptions = useMemo(() => {
    if (TZ_OPTIONS.some((o) => o.val === tzMin)) return TZ_OPTIONS
    const n = Number(tzMin)
    const sign = n >= 0 ? '+' : '-'
    const ah = Math.floor(Math.abs(n) / 60)
    const am = Math.abs(n) % 60
    return [{ val: tzMin, lbl: `UTC${sign}${ah}:${String(am).padStart(2, '0')}` }, ...TZ_OPTIONS]
  }, [tzMin])

  const sleepBadge = getSleepBadge({
    isSleeping: controls.isSleeping,
    circManualActive: Boolean(status?.circadian?.manual),
    circScheduledActive: Boolean(status?.circadian?.active),
    tempWakeSec: status?.circadian?.tempWakeSec ?? 0,
    skipTonight: Boolean(status?.circadian?.skipTonight)
  })

  const hungerProps = {
    hungerEnabled: controls.hungerEnabled,
    hungerState,
    hungerMeal,
    hungerTimerStr,
    onToggle: controls.handleHungerToggle,
    onFeed: controls.handleFeedKiwi,
    onApologize: controls.handleApologizeKiwi,
    onTriggerSnack: controls.handleTriggerSnack
  }

  const timerProps = {
    timerActive,
    timerRinging,
    timerRemainStr,
    onStartTimer: controls.handleStartTimer,
    onStopTimer: controls.handleStopTimer
  }

  const reminderProps = {
    remindersList,
    remRinging,
    remRingLabel,
    waterReminder,
    composer
  }

  const sleepProps = {
    timeSynced,
    localTimeStr,
    sleepBadge,
    isSleeping: controls.isSleeping,
    onSleepToggle: controls.handleSleepToggle,
    onSnooze: controls.handleSnooze,
    circEnabled,
    onCircadianToggle: controls.handleCircadianToggle,
    circStart,
    circEnd,
    startOptions,
    endOptions,
    onCircStartChange: controls.handleCircStartChange,
    onCircEndChange: controls.handleCircEndChange,
    nightMode,
    onNightModeChange: controls.handleNightModeChange,
    nightBright: controls.nightBright,
    setSliderDraftHold: controls.setSliderDraftHold,
    clearSliderDraftSoon: controls.clearSliderDraftSoon,
    pushSliderValue: controls.pushSliderValue,
    ecoSleepEnabled,
    onEcoSleepToggle: controls.handleEcoSleepToggle,
    tzMin,
    tzOptions,
    onTzChange: controls.handleTzChange
  }

  return (
    <div>
      {!isMobile ? (
        <DesktopHome
          status={status}
          connected={connected}
          getBaseUrl={getBaseUrl}
          onTriggerAction={onTriggerAction}
          vitals={vitals}
          statusBadge={statusBadge}
          controls={controls}
          hungerProps={hungerProps}
          timerProps={timerProps}
          reminderProps={reminderProps}
          sleepProps={sleepProps}
        />
      ) : (
        <MobileHome
          status={status}
          connected={connected}
          getBaseUrl={getBaseUrl}
          onTriggerAction={onTriggerAction}
          onRefresh={onRefresh}
          ownerName={ownerName}
          hostName={hostName}
          vitals={vitals}
          controls={controls}
          hungerProps={hungerProps}
          timerProps={timerProps}
          reminderProps={reminderProps}
          sleepProps={sleepProps}
        />
      )}
    </div>
  )
}
