import { useState } from 'react'

export function useReminderComposer(onTriggerAction, onToast) {
  const [remComposerOpen, setRemComposerOpen] = useState(false)
  const [remMode, setRemMode] = useState('in')
  const [remLabel, setRemLabel] = useState('')
  const [remMins, setRemMins] = useState('15')
  const [remTimeVal, setRemTimeVal] = useState('08:00')
  const [remRepeat, setRemRepeat] = useState(false)
  const [remBusy, setRemBusy] = useState(false)

  const handleSetWaterReminder = async (sec) => {
    setRemBusy(true)
    try {
      const isOff = sec <= 0
      const res = await onTriggerAction(`/do?rem=${isOff ? 'water:off' : `water:${sec}`}`)
      if (!res || res.ok === false) {
        onToast?.(res?.error || 'Could not update water reminder')
        return
      }
      onToast?.(isOff ? 'Water reminder stopped.' : `Water reminder set (every ${Math.round(sec / 60)}m)!`)
    } finally {
      setRemBusy(false)
    }
  }

  const handleDismissReminder = async () => {
    const res = await onTriggerAction('/do?rem=stop')
    if (!res || res.ok === false) return onToast?.('Could not dismiss reminder')
    onToast?.('Reminder dismissed!')
  }

  const handleDeleteReminderSlot = async (slot) => {
    const res = await onTriggerAction(`/do?rem=del:${slot}`)
    if (!res || res.ok === false) return onToast?.('Could not delete reminder')
    onToast?.('Reminder removed.')
  }

  const handleAddCustomReminder = async (e) => {
    e?.preventDefault?.()
    const cleanLbl = remLabel.trim() || 'Reminder'
    let cmd = ''
    if (remMode === 'at') {
      if (!/^\d{2}:\d{2}$/.test(remTimeVal)) {
        onToast?.('Pick a valid time')
        return
      }
      cmd = `at:${remTimeVal}`
    } else {
      const m = Math.max(1, Math.min(10080, Number(remMins) || 15))
      cmd = `in:${Math.round(m * 60)}`
    }
    setRemBusy(true)
    try {
      const url = `/do?rem=${encodeURIComponent(cmd)}&lbl=${encodeURIComponent(cleanLbl)}&repeat=${remRepeat ? '1' : '0'}`
      const res = await onTriggerAction(url)
      if (!res || res.ok === false) {
        onToast?.(res?.error || 'Could not add reminder')
        return
      }
      setRemLabel('')
      setRemComposerOpen(false)
      onToast?.(`Reminder set: ${cleanLbl}!`)
    } finally {
      setRemBusy(false)
    }
  }

  return {
    remComposerOpen, setRemComposerOpen,
    remMode, setRemMode,
    remLabel, setRemLabel,
    remMins, setRemMins,
    remTimeVal, setRemTimeVal,
    remRepeat, setRemRepeat,
    remBusy,
    handleSetWaterReminder,
    handleDismissReminder,
    handleDeleteReminderSlot,
    handleAddCustomReminder
  }
}
