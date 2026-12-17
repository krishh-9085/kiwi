import React, { useEffect, useRef, useState, useCallback } from 'react'
import { LayoutDashboard, Smile, Settings, UploadCloud } from './Icons'

const LEFT_TABS = [
  { id: 'live', label: 'Home', ariaLabel: 'Dashboard', icon: LayoutDashboard },
  { id: 'faces', label: 'Faces', ariaLabel: 'Faces & Studio', icon: Smile }
]

const RIGHT_TABS = [
  { id: 'settings', label: 'Settings', ariaLabel: 'Settings', icon: Settings },
  { id: 'ota', label: 'OTA', ariaLabel: 'OTA Firmware', icon: UploadCloud }
]

const ALL_TABS = [...LEFT_TABS, ...RIGHT_TABS]

function DockTabButton({ item, active, onSelect, onFocusTab, onBlurTab, setButtonRef }) {
  const Icon = item.icon
  return (
    <button
      ref={setButtonRef}
      data-tab-id={item.id}
      type="button"
      onClick={() => onSelect(item.id)}
      onFocus={() => onFocusTab(item.id)}
      onBlur={onBlurTab}
      className={`mobile-dock-btn ${active ? 'active' : ''}`}
      aria-label={item.ariaLabel}
      aria-current={active ? 'page' : undefined}
    >
      <Icon size={18} strokeWidth={active ? 2.3 : 1.9} />
      <span className="mobile-dock-label">{item.label}</span>
    </button>
  )
}

export default function MobileBottomDock({
  activeTab,
  onTabChange,
  isListening,
  onMicClick
}) {
  const navRef = useRef(null)
  const pillRef = useRef(null)
  const btnRefs = useRef({})
  const hasPositionedRef = useRef(false)
  const dragRef = useRef({
    active: false,
    pointerId: null,
    startClientX: 0,
    lastClientX: 0,
    lastMoveAt: 0,
    vx: 0,
    startLeft: 0,
    width: 0,
    minLeft: 0,
    maxLeft: 0,
    micCenter: 0,
    metrics: [],
    dragging: false,
    previewTab: null,
    suppressClickUntil: 0
  })

  const [dragPreviewTab, setDragPreviewTab] = useState(null)
  const [isDraggingPill, setIsDraggingPill] = useState(false)

  const prefersReducedMotion = () =>
    typeof window !== 'undefined' &&
    window.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches

  const applyPillPosition = useCallback((leftPx, widthPx, animate = true, dragging = false, opacity = 1) => {
    const pill = pillRef.current
    if (!pill) return
    const noAnim = !animate || prefersReducedMotion()
    if (dragging) {
      pill.style.transition = 'opacity 0.14s ease, box-shadow 0.16s ease'
    } else if (noAnim) {
      pill.style.transition = 'none'
    } else {
      if (pill.style.transition) {
        pill.style.transition = ''
        void pill.offsetWidth
      } else {
        pill.style.transition = ''
      }
    }
    pill.style.width = `${widthPx}px`
    pill.style.opacity = widthPx > 0 ? String(opacity) : '0'
    pill.style.transform = dragging && !prefersReducedMotion()
      ? `translate3d(${leftPx}px, -50%, 0) scale(1.04)`
      : `translate3d(${leftPx}px, -50%, 0)`
  }, [])

  const getTabMetrics = useCallback(() => {
    const out = []
    for (const t of ALL_TABS) {
      const el = btnRefs.current[t.id]
      if (el && el.offsetWidth > 0) {
        out.push({
          id: t.id,
          left: el.offsetLeft,
          width: el.offsetWidth,
          center: el.offsetLeft + el.offsetWidth / 2
        })
      }
    }
    return out
  }, [])

  const syncPillToTab = useCallback((tabId, animate) => {
    const el = btnRefs.current[tabId]
    if (!el || el.offsetWidth <= 0) {
      hasPositionedRef.current = false
      if (pillRef.current) pillRef.current.style.opacity = '0'
      return
    }
    const shouldAnimate = animate && hasPositionedRef.current
    hasPositionedRef.current = true
    applyPillPosition(el.offsetLeft, el.offsetWidth, shouldAnimate, false)
  }, [applyPillPosition])

  useEffect(() => {
    if (!dragRef.current.dragging) {
      syncPillToTab(activeTab, true)
    }
  }, [activeTab, syncPillToTab])

  useEffect(() => {
    const nav = navRef.current
    if (!nav) return undefined

    const handleLayout = () => {
      if (!dragRef.current.dragging) {
        syncPillToTab(activeTab, false)
      }
    }

    let ro = null
    if (typeof ResizeObserver !== 'undefined') {
      ro = new ResizeObserver(handleLayout)
      ro.observe(nav)
    }
    window.addEventListener('resize', handleLayout)
    return () => {
      if (ro) ro.disconnect()
      window.removeEventListener('resize', handleLayout)
    }
  }, [activeTab, syncPillToTab])

  useEffect(() => {
    const interpolateWidth = (metrics, center) => {
      if (metrics.length === 0) return 0
      if (center <= metrics[0].center) return metrics[0].width
      if (center >= metrics[metrics.length - 1].center) return metrics[metrics.length - 1].width
      for (let i = 0; i < metrics.length - 1; i++) {
        const a = metrics[i]
        const b = metrics[i + 1]
        if (center >= a.center && center <= b.center) {
          const span = b.center - a.center
          const t = span > 0 ? (center - a.center) / span : 0
          return a.width + (b.width - a.width) * t
        }
      }
      return metrics[0].width
    }

    const handlePointerMove = (e) => {
      const d = dragRef.current
      if (!d.active || e.pointerId !== d.pointerId) return

      const now = performance.now()
      const dx = e.clientX - d.startClientX
      if (!d.dragging) {
        if (Math.abs(dx) < 6) return
        d.dragging = true
        d.lastClientX = e.clientX
        d.lastMoveAt = now
        d.vx = 0
        setIsDraggingPill(true)
      } else {
        const dt = now - d.lastMoveAt
        if (dt > 0) {
          const instVx = (e.clientX - d.lastClientX) / dt
          d.vx = d.vx * 0.5 + instVx * 0.5
        }
        d.lastClientX = e.clientX
        d.lastMoveAt = now
      }

      const rawLeft = Math.max(d.minLeft, Math.min(d.maxLeft, d.startLeft + dx))
      const pillCenter = rawLeft + d.width / 2
      const smoothWidth = interpolateWidth(d.metrics, pillCenter)

      // Fade pill gently as it crosses behind the center mic button
      const micDist = Math.abs(pillCenter - d.micCenter)
      const micOpacity = micDist < 34 ? Math.max(0.22, micDist / 34) : 1

      let nearest = d.metrics[0]
      let bestDist = Infinity
      for (const m of d.metrics) {
        const dist = Math.abs(pillCenter - m.center)
        if (dist < bestDist) {
          bestDist = dist
          nearest = m
        }
      }

      if (!nearest) return
      applyPillPosition(rawLeft, smoothWidth, false, true, micOpacity)
      if (nearest.id !== d.previewTab) {
        d.previewTab = nearest.id
        setDragPreviewTab(nearest.id)
        try {
          if (typeof navigator !== 'undefined' && navigator.vibrate) {
            navigator.vibrate(6)
          }
        } catch {
          // ignore if haptics unsupported
        }
      }
    }

    const finishDrag = (e, commit) => {
      const d = dragRef.current
      if (!d.active || (e && e.pointerId !== d.pointerId)) return

      const wasDragging = d.dragging
      let targetTab = d.previewTab
      if (wasDragging && commit && Math.abs(d.vx) > 0.35 && d.metrics.length > 1) {
        const idx = d.metrics.findIndex((m) => m.id === (targetTab || activeTab))
        if (idx >= 0) {
          const nextIdx = d.vx > 0
            ? Math.min(d.metrics.length - 1, idx + 1)
            : Math.max(0, idx - 1)
          targetTab = d.metrics[nextIdx].id
        }
      }

      const targetMetric = d.metrics.find((m) => m.id === (commit ? targetTab : activeTab)) ||
        d.metrics.find((m) => m.id === activeTab)

      d.active = false
      d.dragging = false
      d.pointerId = null
      d.previewTab = null
      d.vx = 0
      setIsDraggingPill(false)
      setDragPreviewTab(null)

      if (wasDragging) {
        d.suppressClickUntil = Date.now() + 150
        if (targetMetric) {
          applyPillPosition(targetMetric.left, targetMetric.width, true, false, 1)
        }
        if (commit && targetTab && targetTab !== activeTab) {
          onTabChange(targetTab)
        }
      }
    }

    const handlePointerUp = (e) => finishDrag(e, true)
    const handlePointerCancel = (e) => finishDrag(e, false)
    const handleScrollCancel = () => {
      if (dragRef.current.active) {
        finishDrag(null, false)
      }
    }

    window.addEventListener('pointermove', handlePointerMove)
    window.addEventListener('pointerup', handlePointerUp)
    window.addEventListener('pointercancel', handlePointerCancel)
    window.addEventListener('scroll', handleScrollCancel, { passive: true })
    return () => {
      window.removeEventListener('pointermove', handlePointerMove)
      window.removeEventListener('pointerup', handlePointerUp)
      window.removeEventListener('pointercancel', handlePointerCancel)
      window.removeEventListener('scroll', handleScrollCancel)
    }
  }, [activeTab, applyPillPosition, onTabChange])

  const handleDockPointerDown = (e) => {
    if (e.button != null && e.button !== 0) return
    if (e.target.closest?.('.mobile-dock-mic')) return

    const nav = navRef.current
    if (!nav) return
    const metrics = getTabMetrics()
    if (metrics.length < 2) return

    const anchorMetric = metrics.find((m) => m.id === activeTab) || metrics[0]
    const micEl = nav.querySelector('.mobile-dock-mic')
    const micCenter = micEl
      ? micEl.offsetLeft + micEl.offsetWidth / 2
      : nav.clientWidth / 2

    dragRef.current = {
      ...dragRef.current,
      active: true,
      pointerId: e.pointerId,
      startClientX: e.clientX,
      lastClientX: e.clientX,
      lastMoveAt: performance.now(),
      vx: 0,
      startLeft: anchorMetric.left,
      width: anchorMetric.width,
      minLeft: metrics[0].left,
      maxLeft: metrics[metrics.length - 1].left,
      micCenter,
      metrics,
      dragging: false,
      previewTab: activeTab
    }
  }

  const handleFocusTab = useCallback((tabId) => {
    if (!dragRef.current.dragging) {
      syncPillToTab(tabId, true)
    }
  }, [syncPillToTab])

  const handleBlurTab = useCallback(() => {
    if (!dragRef.current.dragging) {
      syncPillToTab(activeTab, true)
    }
  }, [activeTab, syncPillToTab])

  const handleSelectTab = (tabId) => {
    if (Date.now() < dragRef.current.suppressClickUntil) return
    onTabChange(tabId)
  }

  const displayedTab = dragPreviewTab || activeTab

  return (
    <nav
      ref={navRef}
      onPointerDown={handleDockPointerDown}
      className="mobile-bottom-dock"
      aria-label="Mobile Navigation Dock"
    >
      <div
        ref={pillRef}
        aria-hidden="true"
        className={`mobile-dock-slider-pill ${isDraggingPill ? 'is-dragging' : ''}`}
      />

      {LEFT_TABS.map((item) => (
        <DockTabButton
          key={item.id}
          item={item}
          active={displayedTab === item.id}
          onSelect={handleSelectTab}
          onFocusTab={handleFocusTab}
          onBlurTab={handleBlurTab}
          setButtonRef={(el) => { btnRefs.current[item.id] = el }}
        />
      ))}

      {/* Inline Elevated Center Voice Trigger */}
      <button
        type="button"
        onClick={onMicClick}
        className={`mobile-dock-mic ${isListening ? 'is-recording' : ''}`}
        aria-label={isListening ? 'Cancel Voice' : 'Voice AI Assistant'}
        aria-pressed={Boolean(isListening)}
      >
        <div className="mobile-mic-inner">
          {isListening ? (
            <svg
              xmlns="http://www.w3.org/2000/svg"
              width="22"
              height="22"
              viewBox="0 0 24 24"
              fill="none"
              style={{ display: 'block' }}
            >
              <path
                fill="none"
                stroke="#FFFFFF"
                strokeLinecap="round"
                strokeLinejoin="round"
                strokeWidth={2.2}
                d="m2.63 2.63l18.74 18.74M1.75 15.4V8.6m20.5 6.8V8.6m-8.2 6.53v-1m0-3.61V8.87m-4.1 8.45V10m-4.1 9.61V6.05m12.3 8.58V4.39m0 15.22V18.4"
              />
            </svg>
          ) : (
            <svg
              xmlns="http://www.w3.org/2000/svg"
              width="22"
              height="22"
              viewBox="0 0 24 24"
              fill="none"
              style={{ display: 'block' }}
            >
              <path
                fill="none"
                stroke="#FFFFFF"
                strokeLinecap="round"
                strokeLinejoin="round"
                strokeWidth={2.4}
                d="M3.75 10.5v3m2.75-6v9m5.5-8v7M17.5 7v10m2.75-7v4m-11-9.25v14.5m5.5-15.5v16.5"
              />
            </svg>
          )}
        </div>
      </button>

      {RIGHT_TABS.map((item) => (
        <DockTabButton
          key={item.id}
          item={item}
          active={displayedTab === item.id}
          onSelect={handleSelectTab}
          onFocusTab={handleFocusTab}
          onBlurTab={handleBlurTab}
          setButtonRef={(el) => { btnRefs.current[item.id] = el }}
        />
      ))}
    </nav>
  )
}
