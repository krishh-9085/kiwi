import React from 'react'
import ContextMeter from '../ui/ContextMeter'

const formatMemKb = (kb) => {
  if (!Number.isFinite(kb)) return '--'
  if (kb >= 1024) return `${(kb / 1024).toFixed(1)}M`
  return `${kb}K`
}

export default function VitalMeters({ vitals, flashUsedBytes, flashTotalBytes, isDark }) {
  const sramUsedKb = vitals.hasLiveSram
    ? (vitals.sramUsedKb ?? 0)
    : (vitals.hasLiveHeap ? Math.max(0, (vitals.totalKb ?? 0) - (vitals.freeKb ?? 0)) : 0)
  const sramTotalKb = vitals.hasLiveSram ? (vitals.sramTotalKb ?? 366) : (vitals.totalKb ?? 0)
  const heapDetail = vitals.hasLiveHeap
    ? `Heap ${vitals.freeKb ?? '--'}K free${vitals.heapMaxBlockKb != null ? ` · max ${vitals.heapMaxBlockKb}K` : ''}`
    : '--'
  const psramUsedKb = vitals.hasPsram ? vitals.psramUsedKb : 0
  const flashUsedKb = vitals.hasLiveFlash ? Math.round((flashUsedBytes ?? 0) / 1024) : 0
  const sramLimitKb = sramTotalKb || 1

  const items = [
    {
      key: 'sram',
      label: 'SRAM',
      tokens: sramUsedKb,
      barPct: vitals.ramUsedPct,
      freeLabel: heapDetail,
      ratioLabel: vitals.hasLiveSram
        ? `${vitals.ramUsedPct}% · ${sramUsedKb}/${sramTotalKb}K`
        : (vitals.hasLiveHeap ? `${vitals.ramUsedPct}% · ${sramUsedKb}/${sramTotalKb}K` : '--'),
      sublabel: vitals.hasLiveSram
        ? `${vitals.ramUsedPct}% · ${sramUsedKb}/${sramTotalKb} KB`
        : '--',
      color: vitals.ramUsedPct > 85 ? (isDark ? '#F43F5E' : '#EF4444') : (isDark ? '#38BDF8' : '#0EA5E9')
    },
    ...(vitals.hasPsram ? [{
      key: 'psram',
      label: 'PSRAM',
      tokens: psramUsedKb,
      barPct: vitals.psramPct,
      freeLabel: `${formatMemKb(vitals.psramFreeKb)} free`,
      ratioLabel: `${vitals.psramPct}% · ${formatMemKb(psramUsedKb)}/${vitals.psramTotalMb ?? '--'}M used`,
      sublabel: `${vitals.psramPct}% · ${formatMemKb(psramUsedKb)}/${vitals.psramTotalMb ?? '--'}M`,
      color: isDark ? '#34D399' : '#10B981'
    }] : []),
    {
      key: 'flash',
      label: 'Flash',
      tokens: flashUsedKb,
      barPct: vitals.flashPct,
      freeLabel: vitals.flashFreeKb != null ? `${formatMemKb(vitals.flashFreeKb)} free` : '--',
      ratioLabel: vitals.hasLiveFlash ? `${vitals.flashPct}% · ${vitals.flashUsedMb}/${vitals.flashTotalMb}M used` : '--',
      sublabel: vitals.hasLiveFlash ? `${vitals.flashPct}% · ${vitals.flashUsedMb}/${vitals.flashTotalMb}M` : '--',
      color: vitals.flashPct > 90 ? (isDark ? '#F43F5E' : '#EF4444') : (isDark ? '#A78BFA' : '#8B5CF6')
    }
  ]

  return (
    <ContextMeter
      title="Memory"
      independent
      limit={sramLimitKb}
      segments={48}
      defaultOpen={isDark}
      showRemaining={false}
      overlay={!isDark}
      width="100%"
      radius={16}
      duration={360}
      unit=""
      formatValue={formatMemKb}
      surfaceColor={isDark ? 'rgba(255, 255, 255, 0.05)' : 'var(--card-muted)'}
      color={isDark ? '#fafafa' : 'var(--text-dark)'}
      listBackground={isDark ? 'rgba(10, 12, 18, 0.78)' : 'var(--card-white)'}
      items={items}
    />
  )
}
