import React from 'react'
import ContextMeter from '../ui/ContextMeter'

const formatMemKb = (kb) => {
  if (!Number.isFinite(kb)) return '--'
  if (kb >= 1024) return `${(kb / 1024).toFixed(1)}M`
  return `${kb}K`
}

export default function VitalMeters({ vitals, flashUsedBytes, flashTotalBytes, isDark }) {
  const ramUsedKb = vitals.hasLiveHeap ? Math.max(0, (vitals.totalKb ?? 0) - (vitals.freeKb ?? 0)) : 0
  const psramUsedKb = vitals.hasPsram ? vitals.psramUsedKb : 0
  const flashUsedKb = vitals.hasLiveFlash ? Math.round((flashUsedBytes ?? 0) / 1024) : 0
  const flashTotalKb = vitals.hasLiveFlash ? Math.round((flashTotalBytes ?? 0) / 1024) : 0
  const totalBudgetKb = (vitals.totalKb ?? 0) + (vitals.hasPsram ? vitals.psramTotalKb : 0) + flashTotalKb

  const items = [
    {
      key: 'sram',
      label: isDark ? 'SRAM (Heap)' : 'SRAM',
      tokens: ramUsedKb,
      barPct: vitals.ramUsedPct,
      freeLabel: vitals.freeKb != null ? `${vitals.freeKb}K free` : '--',
      ratioLabel: vitals.hasLiveHeap ? `${vitals.ramUsedPct}% · ${ramUsedKb}/${vitals.totalKb}K used` : '--',
      sublabel: `${vitals.ramUsedPct}% · ${ramUsedKb}/${vitals.totalKb ?? 0} KB`,
      color: vitals.ramUsedPct > 85 ? (isDark ? '#F43F5E' : '#EF4444') : (isDark ? '#38BDF8' : '#0EA5E9')
    },
    ...(vitals.hasPsram ? [{
      key: 'psram',
      label: 'PSRAM',
      tokens: psramUsedKb,
      barPct: vitals.psramPct,
      freeLabel: `${formatMemKb(vitals.psramFreeKb)} free`,
      ratioLabel: `${vitals.psramPct}% · ${formatMemKb(psramUsedKb)}/${vitals.psramTotalMb}M used`,
      sublabel: `${vitals.psramPct}% · ${formatMemKb(psramUsedKb)}/${vitals.psramTotalMb}M`,
      color: isDark ? '#34D399' : '#10B981'
    }] : []),
    {
      key: 'flash',
      label: 'Flash',
      tokens: flashUsedKb,
      barPct: vitals.flashPct,
      freeLabel: vitals.flashFreeKb != null ? `${formatMemKb(vitals.flashFreeKb)} free` : '--',
      ratioLabel: vitals.hasLiveFlash ? `${vitals.flashPct}% · ${vitals.flashUsedMb}/${vitals.flashTotalMb}M used` : '--',
      sublabel: `${vitals.flashPct}% · ${vitals.flashUsedMb ?? 0}/${vitals.flashTotalMb ?? 0}M`,
      color: vitals.flashPct > 90 ? (isDark ? '#F43F5E' : '#EF4444') : (isDark ? '#A78BFA' : '#8B5CF6')
    }
  ]

  return (
    <ContextMeter
      title="Memory"
      limit={totalBudgetKb || 1}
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
