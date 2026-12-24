export function formatTime24To12(hhmm) {
  if (!hhmm || !String(hhmm).includes(':')) return '--:--'
  const [hRaw, mRaw] = String(hhmm).split(':')
  const h = Number(hRaw)
  const m = Number(mRaw)
  if (Number.isNaN(h) || Number.isNaN(m)) return '--:--'
  const ap = h >= 12 ? 'PM' : 'AM'
  const h12 = (h % 12) === 0 ? 12 : (h % 12)
  return `${h12}:${String(m).padStart(2, '0')} ${ap}`
}

export function formatTimerMmSs(sec) {
  const s = Math.max(0, Number(sec ?? 0))
  return `${String(Math.floor(s / 60)).padStart(2, '0')}:${String(s % 60).padStart(2, '0')}`
}

export function computeVitals(status) {
  const hasLiveSram = Boolean(status?.sram?.total > 0)
  const hasLiveHeap = Boolean(status?.heap?.total > 0)
  const rawTemp = status?.chipTempC ?? status?.temp
  const hasLiveTemp = rawTemp != null && Number.isFinite(Number(rawTemp))

  const sramTotalKb = hasLiveSram ? Math.round(status.sram.total / 1024) : null
  const sramUsedKb = hasLiveSram ? Math.round((status.sram.used ?? 0) / 1024) : null
  const sramStaticKb = hasLiveSram ? Math.round((status.sram.staticUsed ?? 0) / 1024) : null
  const sramPct = hasLiveSram ? (status.sram.pct ?? 0) : 0

  const freeKb = hasLiveHeap ? Math.round(status.heap.free / 1024) : null
  const totalKb = hasLiveHeap ? Math.round(status.heap.total / 1024) : null
  const heapMaxBlockKb = hasLiveHeap && status.heap.maxBlock != null
    ? Math.round(status.heap.maxBlock / 1024)
    : null
  const ramUsedPct = hasLiveSram
    ? sramPct
    : (hasLiveHeap ? (status.heap.pct ?? 0) : 0)

  const cpuTemp = hasLiveTemp ? Math.round(Number(rawTemp)) : null
  const cpuMhz = status?.power?.cpuMhz ?? null
  const tempColor = cpuTemp == null
    ? 'var(--text-muted)'
    : (cpuTemp >= 75 ? '#EF4444' : (cpuTemp >= 60 ? '#F59E0B' : '#10B981'))

  const psramSrc = status?.psram
  const hasPsram = Boolean(psramSrc && psramSrc.total > 0)
  const psramTotalKb = hasPsram ? Math.round(psramSrc.total / 1024) : 0
  const psramFreeKb = hasPsram ? Math.round(psramSrc.free / 1024) : 0
  const psramUsedKb = hasPsram ? Math.round((psramSrc.used ?? (psramSrc.total - psramSrc.free)) / 1024) : 0
  const psramPct = hasPsram ? (psramSrc.pct ?? 0) : 0
  const psramFreeMb = hasPsram ? (psramFreeKb / 1024).toFixed(2) : null
  const psramTotalMb = hasPsram ? (psramTotalKb / 1024).toFixed(0) : null

  const flashPartTotal = status?.flash?.partitionTotal ?? status?.flash?.total ?? 0
  const flashPartUsed = status?.flash?.partitionUsed ?? status?.flash?.used ?? 0
  const hasLiveFlash = Boolean(flashPartTotal > 0)
  const flashUsed = hasLiveFlash ? flashPartUsed : null
  const flashFree = hasLiveFlash ? Math.max(0, flashPartTotal - flashPartUsed) : null
  const flashTotal = hasLiveFlash ? flashPartTotal : null
  const flashPct = hasLiveFlash ? (status.flash.pct ?? 0) : 0
  const flashFreeKb = hasLiveFlash ? Math.round(flashFree / 1024) : null
  const flashFreeMb = hasLiveFlash ? (flashFree / (1024 * 1024)).toFixed(2) : null
  const flashUsedMb = hasLiveFlash ? (flashUsed / (1024 * 1024)).toFixed(2) : null
  const flashTotalMb = hasLiveFlash ? (flashTotal / (1024 * 1024)).toFixed(2) : null
  const flashChipBytes = status?.flash?.chipTotal ?? status?.flash?.chip ?? 0
  const flashChipMb = flashChipBytes > 0 ? Math.round(flashChipBytes / (1024 * 1024)) : null

  return {
    hasLiveSram, hasLiveHeap, hasLiveFlash,
    sramTotalKb, sramUsedKb, sramStaticKb, sramPct,
    freeKb, totalKb, heapMaxBlockKb, ramUsedPct, cpuTemp, cpuMhz, tempColor,
    hasPsram, psramTotalKb, psramFreeKb, psramUsedKb, psramPct, psramFreeMb, psramTotalMb,
    flashPct, flashFreeKb, flashFreeMb, flashUsedMb, flashTotalMb, flashChipMb
  }
}

export function getSleepBadge({ isSleeping, circManualActive, circScheduledActive, tempWakeSec, skipTonight }) {
  if (isSleeping) {
    return {
      text: circManualActive && !circScheduledActive ? 'MANUAL SLEEP' : 'SCHEDULED SLEEP',
      color: '#DC2626',
      bg: '#FEE2E2'
    }
  }
  if (tempWakeSec > 0) {
    return {
      text: tempWakeSec >= 60 ? `SNOOZE ${Math.ceil(tempWakeSec / 60)}M` : `PEEK ${tempWakeSec}S`,
      color: '#B45309',
      bg: '#FEF3C7'
    }
  }
  if (skipTonight) {
    return { text: 'OVERRIDE', color: '#0284C7', bg: 'rgba(14, 165, 233, 0.15)' }
  }
  return { text: 'AWAKE', color: '#15803D', bg: 'rgba(52, 199, 89, 0.15)' }
}
