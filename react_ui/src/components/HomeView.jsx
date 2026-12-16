import React, { useState, useEffect, useMemo, useRef, useCallback } from 'react'

import WakeSlider from './ui/WakeSlider'

import {
  Activity, AudioLines, Lightbulb, MessageCircle,
  Moon, Volume2, VolumeX, Sun,
  Mic, MicOff, Send, SlidersHorizontal,
  Radio, Clock, RotateCw, RotateCcw,
  Cpu, Wifi, WifiOff, Utensils, Heart, Timer, Sparkles,
  Bell, Droplets, Plus, X
} from './Icons'

import FluxSelect from './FluxSelect'
import RgbControlCard from './RgbControlCard'
import { PERSONALITY_PRESETS, getPersonalityMeta } from '../data/personalities'







const BOREDOM_INTERVAL_OPTIONS = [

  { val: '1', lbl: 'Every 1m (Lively)' },

  { val: '2', lbl: 'Every 2m (Default)' },

  { val: '3', lbl: 'Every 3m' },

  { val: '5', lbl: 'Every 5m' },

  { val: '10', lbl: 'Every 10m' },

  { val: '15', lbl: 'Every 15m' },

  { val: '30', lbl: 'Every 30m' }

]



const MOBILE_BOREDOM_OPTIONS = [
  { val: '1', lbl: '1m' },
  { val: '2', lbl: '2m' },
  { val: '3', lbl: '3m' },
  { val: '5', lbl: '5m' },
  { val: '10', lbl: '10m' },
  { val: '15', lbl: '15m' },
  { val: '30', lbl: '30m' }
]

function formatTime24To12(hhmm) {
  if (!hhmm || !String(hhmm).includes(':')) return '--:--'
  const [hRaw, mRaw] = String(hhmm).split(':')
  const h = Number(hRaw)
  const m = Number(mRaw)
  if (Number.isNaN(h) || Number.isNaN(m)) return '--:--'
  const ap = h>= 12 ? 'PM' : 'AM'
  const h12 = (h % 12) === 0 ? 12 : (h % 12)
  return `${h12}:${String(m).padStart(2, '0')} ${ap}`
}

const HALF_HOUR_OPTIONS = Array.from({ length: 48 }).map((_, i) => {
  const h = Math.floor(i / 2)
  const m = (i % 2) * 30
  const val = `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}`
  return { val, lbl: formatTime24To12(val) }
})

const TZ_OPTIONS = [
  { val: '-480', lbl: 'PST (UTC-8:00)' },
  { val: '-420', lbl: 'MST (UTC-7:00)' },
  { val: '-360', lbl: 'CST (UTC-6:00)' },
  { val: '-300', lbl: 'EST (UTC-5:00)' },
  { val: '-240', lbl: 'EDT (UTC-4:00)' },
  { val: '-180', lbl: 'BRT (UTC-3:00)' },
  { val: '0', lbl: 'UTC / GMT (+0:00)' },
  { val: '60', lbl: 'CET / BST (+1:00)' },
  { val: '120', lbl: 'EET / CEST (+2:00)' },
  { val: '180', lbl: 'AST / MSK (+3:00)' },
  { val: '240', lbl: 'GST Dubai (+4:00)' },
  { val: '300', lbl: 'PKT (+5:00)' },
  { val: '330', lbl: 'IST India (+5:30)' },
  { val: '360', lbl: 'BST Dhaka (+6:00)' },
  { val: '420', lbl: 'ICT (+7:00)' },
  { val: '480', lbl: 'SGT / HKT (+8:00)' },
  { val: '540', lbl: 'JST / KST (+9:00)' },
  { val: '600', lbl: 'AEST (+10:00)' },
  { val: '720', lbl: 'NZST (+12:00)' }
]

function computeVitals(status) {
  const hasLiveHeap = Boolean(status?.heap?.total> 0)
  const hasLiveTemp = status?.temp != null
  const freeKb = hasLiveHeap ? Math.round(status.heap.free / 1024) : null
  const totalKb = hasLiveHeap ? Math.round(status.heap.total / 1024) : null
  const ramUsedPct = hasLiveHeap
    ? (status.heap.pct ?? Math.round(((totalKb - freeKb) / totalKb) * 100))
    : 0
  const cpuTemp = hasLiveTemp ? Math.round(status.temp) : null
  const cpuMhz = status?.power?.cpuMhz ?? null
  const tempColor = cpuTemp == null
    ? 'var(--text-muted)'
    : (cpuTemp>= 75 ? '#EF4444' : (cpuTemp>= 60 ? '#F59E0B' : '#10B981'))

  const psramSrc = status?.psram
  const hasPsram = Boolean(psramSrc && psramSrc.total> 0)
  const psramTotalKb = hasPsram ? Math.round(psramSrc.total / 1024) : 0
  const psramFreeKb = hasPsram ? Math.round(psramSrc.free / 1024) : 0
  const psramUsedKb = hasPsram ? Math.max(0, psramTotalKb - psramFreeKb) : 0
  const psramPct = hasPsram && psramTotalKb> 0 ? Math.round((psramUsedKb / psramTotalKb) * 100) : 0
  const psramFreeMb = hasPsram ? (psramFreeKb / 1024).toFixed(2) : '0'
  const psramTotalMb = hasPsram ? (psramTotalKb / 1024).toFixed(0) : '0'

  const hasLiveFlash = Boolean(status?.flash?.total> 0)
  const flashUsed = hasLiveFlash ? (status.flash.used ?? 0) : null
  const flashFree = hasLiveFlash ? (status.flash.free ?? 0) : null
  const flashTotal = hasLiveFlash ? status.flash.total : null
  const flashPct = hasLiveFlash ? (status.flash.pct ?? Math.round((flashUsed / flashTotal) * 100)) : 0
  const flashFreeKb = hasLiveFlash ? Math.round(flashFree / 1024) : null
  const flashFreeMb = hasLiveFlash ? (flashFree / (1024 * 1024)).toFixed(2) : null
  const flashUsedMb = hasLiveFlash ? (flashUsed / (1024 * 1024)).toFixed(2) : null
  const flashTotalMb = hasLiveFlash ? (flashTotal / (1024 * 1024)).toFixed(2) : null
  const flashChipMb = status?.flash?.chip ? Math.round(status.flash.chip / (1024 * 1024)) : null

  return {
    hasLiveHeap, hasLiveFlash,
    freeKb, totalKb, ramUsedPct, cpuTemp, cpuMhz, tempColor,
    hasPsram, psramTotalKb, psramFreeKb, psramUsedKb, psramPct, psramFreeMb, psramTotalMb,
    flashPct, flashFreeKb, flashFreeMb, flashUsedMb, flashTotalMb, flashChipMb
  }
}



function QuickModeTile({ title, on, onToggle, accent, icon, sub }) {
  return (
    <div
      role="button"
      tabIndex={0}
      aria-pressed={on}
      onClick={onToggle}
      onKeyDown={(e) => {
        if (e.key === 'Enter' || e.key === ' ') {
          e.preventDefault()
          onToggle?.()
        }
      }}
      className="u20 u6 u60 u0 u1 u5 u28 u9 u54" style={{ borderRadius: '11px', padding: '6px 7px', touchAction: 'manipulation', transition: 'border-color 0.18s ease, background 0.18s ease' }}
>
      <div className="u31 u21">
        <div className="u0 u1 u32 u19 u3 u4" style={{ lineHeight: 1.2 }}>
          <span className="u14 u1 u16">
            {icon}
          </span>
          <span className="u21 u22 u39 u49">
            {title}
          </span>
        </div>
        {sub}
      </div>

      {/* Visual-only toggle — pointer-events:none so clicks fall through to the
          outer div's onClick. The hidden input tracks checked state for CSS :checked. */}
      <div
        className="flux-toggle flux-toggle-sm"
        style={{ gap: 0, flexShrink: 0, '--toggle-accent': accent, pointerEvents: 'none' }}
        aria-hidden="true"
>
        <input
          type="checkbox"
          checked={on}
          onChange={() => {}}
          readOnly
          tabIndex={-1}
          className="u93"
        />
        <span className="flux-toggle-slider" />
      </div>
    </div>
  )
}

function OledMirrorPanel({ connected, getBaseUrl, compact = false, bento = false }) {
  const [live, setLive] = useState(Boolean(bento))
  const [inView, setInView] = useState(true)
  const canvasRef = useRef(null)
  const imgDataRef = useRef(null)

  useEffect(() => {
    const el = canvasRef.current
    if (!el || typeof IntersectionObserver === 'undefined') return
    const obs = new IntersectionObserver(
      (entries) => {
        if (entries[0]) setInView(entries[0].isIntersecting)
      },
      { threshold: 0.05 }
    )
    obs.observe(el)
    return () => obs.disconnect()
  }, [])

  useEffect(() => {
    if (!live || !connected) return
    let active = true
    let inFlight = false
    let timer = null
    let ctrl = null

    const drawFrame = (bytes) => {
      const canvas = canvasRef.current
      if (!canvas || !bytes || bytes.length < 1024) return
      const ctx = canvas.getContext('2d')
      if (!ctx) return
      if (!imgDataRef.current) {
        imgDataRef.current = ctx.createImageData(128, 64)
      }
      const img = imgDataRef.current
      const data = img.data
      for (let y = 0; y < 64; y++) {
        const pageOffset = (y>> 3) * 128
        const bitMask = 1 << (y & 7)
        for (let x = 0; x < 128; x++) {
          const on = (bytes[pageOffset + x] & bitMask) !== 0
          const idx = (y * 128 + x) * 4
          if (on) {
            data[idx] = 56
            data[idx + 1] = 189
            data[idx + 2] = 248
            data[idx + 3] = 255
          } else {
            data[idx] = 7
            data[idx + 1] = 10
            data[idx + 2] = 16
            data[idx + 3] = 255
          }
        }
      }
      ctx.putImageData(img, 0, 0)
    }

    let lastGen = 0

    const poll = async () => {
      if (!active || inFlight || document.hidden || !inView) {
        if (active) timer = setTimeout(poll, 300)
        return
      }
      inFlight = true
      ctrl = new AbortController()
      const timeoutId = setTimeout(() => ctrl?.abort(), 1400)
      try {
        const base = typeof getBaseUrl === 'function' ? getBaseUrl() : ''
        const qs = lastGen ? `?gen=${lastGen}` : ''
        const res = await fetch(`${base}/face-frame${qs}`, {
          signal: ctrl.signal,
          cache: 'no-store'
        })
        const nextGen = Number(res.headers.get('X-Frame-Gen') || 0)
        if (Number.isFinite(nextGen) && nextGen> 0) {
          lastGen = nextGen
        }
        if (res.status === 204) return
        if (res.ok && active) {
          const buf = new Uint8Array(await res.arrayBuffer())
          drawFrame(buf)
        }
      } catch {
        // ignore transient polling errors
      } finally {
        clearTimeout(timeoutId)
        inFlight = false
        if (active) timer = setTimeout(poll, 260)
      }
    }

    poll()
    return () => {
      active = false
      if (timer) clearTimeout(timer)
      if (ctrl) ctrl.abort()
    }
  }, [live, connected, inView, getBaseUrl])

  if (bento) {
    return (
      <div className="u25 u6 u94 u79 u95 u30 u54">
        <div className="u96 u79 u97 u0 u1 u33" style={{ borderRadius: '15px' }}>
          <canvas
            ref={canvasRef}
            width={128}
            height={64}
            style={{
              width: '100%',
              aspectRatio: '2 / 1',
              imageRendering: 'pixelated',
              borderRadius: '4px',
              display: 'block',
              opacity: connected ? 1 : 0.25
            }}
          />
        </div>
      </div>
    )
  }

  return (
    <div style={{
      background: 'var(--card-subtle)',
      border: '1px solid var(--border-light)',
      borderRadius: '14px',
      padding: compact ? '10px 12px' : '10px 14px',
      marginBottom: compact ? '0' : '12px'
    }}>
      <div className="u0 u1 u5 u7">
        <span className="u14 u1 u8 u23 u3 u4">
          <Sparkles size={12} color="#38BDF8" />
          <span>Live OLED Mirror (PSRAM)</span>
        </span>
        <button
          type="button"
          className="flux-hit-btn"
          disabled={!connected}
          onClick={() => setLive((v) => !v)}
          style={{
            padding: '4px 10px',
            borderRadius: '999px',
            border: `1px solid ${live && connected ? 'rgba(56, 189, 248, 0.45)' : 'var(--border-light)'}`,
            background: live && connected ? 'rgba(56, 189, 248, 0.14)' : 'var(--card-white)',
            color: live && connected ? '#38BDF8' : 'var(--text-muted)',
            fontSize: '10px',
            fontWeight: 800,
            fontFamily: 'inherit',
            cursor: connected ? 'pointer' : 'not-allowed'
          }}
>
          {live && connected ? 'LIVE · ON' : 'Preview'}
        </button>
      </div>
      {live && (
        <div className="u55 u96 u98 u79 u97 u0 u33">
          <canvas
            ref={canvasRef}
            width={128}
            height={64}
            className="u30 u99 u37" style={{ maxWidth: '256px', aspectRatio: '2 / 1', imageRendering: 'pixelated' }}
          />
        </div>
      )}
    </div>
  )
}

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

  const serverVol = status?.volume != null
    ? Math.round(status.volume / 5) * 5
    : (config?.volume != null ? Math.round(config.volume / 5) * 5 : 70)
  const serverBright = status?.brightness != null
    ? Math.max(5, Math.round(status.brightness / 5) * 5)
    : (config?.brightness != null ? Math.max(5, Math.round(config.brightness / 5) * 5) : 90)
  const serverNightBright = status?.nightBrightness != null
    ? Math.max(5, Math.round(status.nightBrightness / 5) * 5)
    : (config?.nightBrightness != null ? Math.max(5, Math.round(config.nightBrightness / 5) * 5) : 10)
  const serverRgbBright = status?.rgbLed?.brightness != null
    ? Math.round(status.rgbLed.brightness / 5) * 5
    : (config?.rgbLed?.brightness != null ? Math.round(config.rgbLed.brightness / 5) * 5 : 65)

  const [sliderDrafts, setSliderDrafts] = useState({})
  const [lastUnmutedVol, setLastUnmutedVol] = useState(70)
  const sliderDraftTimersRef = useRef({})
  const sliderMetaRef = useRef({})
  const sliderTimersRef = useRef({})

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
    if (holdMs> 0) {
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
    if (linkRefreshingTimerRef.current) clearTimeout(linkRefreshingTimerRef.current)
  }, [])

  const handleToggleMute = useCallback(() => {
    if (vol> 0) {
      setLastUnmutedVol(vol)
      setSliderDraftHold('vol', 0)
      pushSliderValue('vol', '/do?vol=0&commit=1', true)
    } else {
      const restoreVol = lastUnmutedVol> 0 ? lastUnmutedVol : 70
      setSliderDraftHold('vol', restoreVol)
      pushSliderValue('vol', `/do?vol=${restoreVol}&commit=1`, true)
    }
  }, [vol, lastUnmutedVol, setSliderDraftHold, pushSliderValue])

  const handleSpeakerPreset = useCallback((mode) => {
    let targetVol = 70
    if (mode === 'whisper') {
      if (vol> 0 && vol <= 30) {
        targetVol = lastUnmutedVol> 30 ? lastUnmutedVol : 70
      } else {
        if (vol> 30) setLastUnmutedVol(vol)
        targetVol = 25
      }
    } else if (mode === 'loud') {
      if (vol>= 90) {
        targetVol = 70
      } else {
        if (vol> 0 && vol < 90) setLastUnmutedVol(vol)
        targetVol = 95
      }
    }
    setSliderDraftHold('vol', targetVol)
    pushSliderValue('vol', `/do?vol=${targetVol}&commit=1`, true)
    onToast?.(
      targetVol <= 30
        ? `Whisper mode (${targetVol}%)`
        : (targetVol>= 90 ? `Loud boost (${targetVol}%)` : `Normal volume (${targetVol}%)`)
    )
  }, [vol, lastUnmutedVol, setSliderDraftHold, pushSliderValue, onToast])

  const [promptText, setPromptText] = useState('')

  const [sendingPrompt, setSendingPrompt] = useState(false)

  const [linkRefreshing, setLinkRefreshing] = useState(false)

  const linkRefreshingTimerRef = useRef(null)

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



  const isBusy = status?.busy

  const isListening = isListeningProp ?? Boolean(status?.state?.toLowerCase().includes('listen') || status?.emotion === 'listening')

  const isSpeaking = status?.state?.toLowerCase().includes('speak') || status?.emotion === 'speaking'

  const [localSleeping, setLocalSleeping] = useState(null)

  const serverSleeping = Boolean(
    status?.sleeping === true ||
    status?.sleeping === 1 ||
    status?.sleeping === 'true' ||
    status?.sleeping === '1' ||
    status?.emotion === 'sleeping' ||
    status?.state === 'sleep' ||
    status?.state === 'sleeping'
  )

  const isSleeping = localSleeping !== null ? localSleeping : serverSleeping

  const ownerName = status?.owner || config?.memory?.name || config?.ownerName || config?.mem_name || 'Friend'

  const hostName = status?.host || 'kiwi.local'
  const vitals = computeVitals(status)



  const [localGreetings, setLocalGreetings] = useState(null)
  const [localHungerEnabled, setLocalHungerEnabled] = useState(null)
  const [localWwEnabled, setLocalWwEnabled] = useState(null)
  const [localWwModel, setLocalWwModel] = useState(null)
  const [localBoredomEnabled, setLocalBoredomEnabled] = useState(null)
  const [localBoredomMins, setLocalBoredomMins] = useState(null)
  const [localPersonality, setLocalPersonality] = useState(null)

  const handleSleepToggle = async () => {
    const nextSleeping = !isSleeping
    setLocalSleeping(nextSleeping)
    if (onTriggerAction) {
      const res = await onTriggerAction(`/do?sleep=${nextSleeping ? '1' : '0'}`)
      setLocalSleeping(null)
      if (!res || res.ok === false) {
        onToast?.('Device offline — could not update sleep state')
        return
      }
    } else {
      setLocalSleeping(null)
    }
    if (onToast) {
      onToast(nextSleeping ? 'Putting Kiwi to sleep...' : 'Waking Kiwi up...')
    }
  }

  // Wake Word state
  const wwEnabled = localWwEnabled ?? status?.wakeWord?.enabled ?? config?.wakeWord?.enabled ?? true
  const serverWwModel = status?.wakeWord?.model ?? config?.wakeWord?.model ?? 1
  const wwModel = localWwModel !== null ? Number(localWwModel) : Number(serverWwModel)
  const currentWakeWordName = localWwModel !== null
    ? (wwModel === 1 ? 'Kiwi' : 'Alexa')
    : (status?.wakeWord?.name || config?.wakeWord?.name || (wwModel === 1 ? 'Kiwi' : 'Alexa'))

  // Boredom state
  const boredomEnabled = localBoredomEnabled ?? status?.boredom ?? config?.boredom?.enabled ?? true
  const boredomMins = String(localBoredomMins ?? status?.boredom_mins ?? config?.boredom?.minutes ?? 2)

  // Greetings state (CRITICAL - matches firmware default false until status/config arrives)
  const greetingsEnabled = localGreetings ?? status?.greetings?.enabled ?? config?.greetings?.enabled ?? false

  // Hunger state (matches firmware default true until status/config arrives)
  const hungerEnabled = localHungerEnabled ?? status?.hunger_en ?? config?.hunger?.enabled ?? true
  const hungerState = status?.hunger || 'satisfied'
  const hungerSec = Math.max(0, Number(status?.hunger_sec ?? 0))
  const hungerMeal = status?.meal && status.meal !== 'generic' ? status.meal : 'snack'
  const hungerTimerStr = `${String(Math.floor(hungerSec / 60)).padStart(2, '0')}:${String(hungerSec % 60).padStart(2, '0')}`

  const timerActive = Boolean(status?.timer_active)
  const timerRinging = Boolean(status?.timer_ringing)
  const timerSec = Math.max(0, Number(status?.timer_remaining ?? 0))
  const timerRemainStr = `${String(Math.floor(timerSec / 60)).padStart(2, '0')}:${String(timerSec % 60).padStart(2, '0')}`

  const remRinging = Boolean(status?.rem_ringing)
  const remRingLabel = status?.rem_ring_label || 'Reminder'
  const remindersList = Array.isArray(status?.reminders) ? status.reminders : []
  const waterReminder = remindersList.find((r) => {
    const l = String(r?.label || '').toLowerCase()
    return Number(r?.repeatSec)> 0 && (l.includes('paani') || l.includes('water'))
  })

  const [remComposerOpen, setRemComposerOpen] = useState(false)
  const [remMode, setRemMode] = useState('in')
  const [remLabel, setRemLabel] = useState('')
  const [remMins, setRemMins] = useState('15')
  const [remTimeVal, setRemTimeVal] = useState('08:00')
  const [remRepeat, setRemRepeat] = useState(false)
  const [remBusy, setRemBusy] = useState(false)

  // Circadian & Timezone state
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
  const skipTonight = Boolean(status?.circadian?.skipTonight)
  const tempWakeSec = status?.circadian?.tempWakeSec ?? 0
  const circScheduledActive = Boolean(status?.circadian?.active)
  const circManualActive = Boolean(status?.circadian?.manual)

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
    const sign = n>= 0 ? '+' : '-'
    const ah = Math.floor(Math.abs(n) / 60)
    const am = Math.abs(n) % 60
    return [{ val: tzMin, lbl: `UTC${sign}${ah}:${String(am).padStart(2, '0')}` }, ...TZ_OPTIONS]
  }, [tzMin])

  // Night Mode state (0: Same, 1: Dim, 2: Screen off) & Idle Auto-Dim
  const nightMode = status?.nightMode ?? config?.nightMode ?? 1
  const idleDimEnabled = status?.idleDim ?? config?.idleDim ?? false



  // RGB LED state

  const rgbEnabled = status?.rgbLed?.enabled ?? config?.rgbLed?.enabled ?? true



  const handleMicToggle = async () => {
    if (onMicToggle) {
      await onMicToggle()
      return
    }
    if (isListening) {
      const res = await onTriggerAction('/do?record=0')
      if (!res || res.ok === false) {
        onToast('Failed to stop listening — check connection')
        return
      }
      onToast('Listening stopped')
    } else {
      if (!connected) {
        onToast('Kiwi is offline — cannot start listening')
        return
      }
      const res = await onTriggerAction('/do?record=1')
      if (!res || res.ok === false) {
        onToast('Failed to reach Kiwi')
        return
      }
      onToast('Kiwi is listening...')
    }
  }



  const handleSendPrompt = async (textToSend) => {

    const q = (textToSend || promptText).trim()

    if (!q) return

    if (!connected) {
      onToast('Kiwi is offline — check connection before sending')
      return
    }

    setSendingPrompt(true)

    const res = await onTriggerAction('/do', { ask: q })

    setSendingPrompt(false)

    if (!res || res.ok === false) {
      onToast(res?.reason === 'ota_in_progress' ? 'OTA update in progress' : 'Failed to send prompt to Kiwi')
      return
    }

    if (!textToSend) setPromptText('')

    onToast(`Sent prompt: "${q}"`)

  }



  const handleQuickSoundFx = async (fxId, label) => {
    const res = await onTriggerAction(`/do?sound=${encodeURIComponent(fxId)}`)
    if (!res || res.ok === false) {
      onToast('Device offline — FX did not play')
      return
    }
    onToast(`Played FX: ${label}`)
  }

  const handleWakeWordToggle = async (checked) => {
    setLocalWwEnabled(checked)
    const res = await onTriggerAction(`/do?ww_en=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      // Revert optimistic update on failure
      setLocalWwEnabled(!checked)
      setTimeout(() => setLocalWwEnabled(null), 50)
      onToast('Device offline — Wake Word not changed')
      return
    }
    // Pin confirmed value briefly so status-poll race can't flip it back
    setLocalWwEnabled(res.ww_en ?? checked)
    setTimeout(() => setLocalWwEnabled(null), 400)
    onToast(`Wake Word ${checked ? 'Activated' : 'Disabled'}`)
  }

  const handleWakeWordModelChange = async (nextModel) => {
    const numModel = Number(nextModel)
    if (numModel === wwModel) return
    setLocalWwModel(numModel)
    const res = await onTriggerAction(`/do?ww_model=${numModel}`)
    if (!res || res.ok === false) {
      setLocalWwModel(null)
      onToast('Device offline — Wake Word model not changed')
      return
    }
    setLocalWwModel(res.ww_model != null ? Number(res.ww_model) : numModel)
    setTimeout(() => setLocalWwModel(null), 500)
    const label = res.name || (numModel === 2 ? 'Kiwi' : numModel === 1 ? 'Hey Kiwi' : 'Alexa')
    const co = res.cutoff != null ? ` (cutoff ${Number(res.cutoff).toFixed(2)})` : ''
    onToast(`Wake Word switched to "${label}"${co}`)
  }

  const handleBoredomToggle = async (checked) => {
    setLocalBoredomEnabled(checked)
    const res = await onTriggerAction(`/do?boredom=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      setLocalBoredomEnabled(!checked)
      setTimeout(() => setLocalBoredomEnabled(null), 50)
      onToast('Device offline — Idle Chatter not changed')
      return
    }
    setLocalBoredomEnabled(res.boredom ?? checked)
    setTimeout(() => setLocalBoredomEnabled(null), 400)
    onToast(`Autonomous Idle Chatter ${checked ? 'Enabled' : 'Disabled'}`)
  }

  const handleBoredomInterval = async (mins) => {
    setLocalBoredomMins(String(mins))
    const res = await onTriggerAction(`/do?boredom_mins=${mins}`)
    if (!res || res.ok === false) {
      setLocalBoredomMins(null)
      onToast('Device offline — interval not updated')
      return
    }
    setLocalBoredomMins(null)
    onToast(`Idle interval set to every ${mins} minute(s)`)
  }

  const handleGreetingsToggle = async (checked) => {
    setLocalGreetings(checked)
    const res = await onTriggerAction(`/do?greet_en=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      setLocalGreetings(!checked)
      setTimeout(() => setLocalGreetings(null), 50)
      onToast('Device offline — Greetings not changed')
      return
    }
    setLocalGreetings(res.greet_en ?? checked)
    setTimeout(() => setLocalGreetings(null), 400)
    onToast(`Greetings ${checked ? 'Enabled' : 'Disabled'}`)
  }

  const handleHungerToggle = async (checked) => {
    setLocalHungerEnabled(checked)
    const res = await onTriggerAction(`/do?hunger_en=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      setLocalHungerEnabled(!checked)
      setTimeout(() => setLocalHungerEnabled(null), 50)
      onToast('Device offline — Hunger Routine not changed')
      return
    }
    setLocalHungerEnabled(res.hunger_en ?? checked)
    setTimeout(() => setLocalHungerEnabled(null), 400)
    onToast(`Meal & Hunger Routine ${checked ? 'Enabled' : 'Disabled'}`)
  }

  const handleFeedKiwi = async () => {
    const res = await onTriggerAction('/do?feed=1')
    if (!res || res.ok === false) {
      if (res?.reason === 'angry' || hungerState === 'angry') {
        onToast('Kiwi is angry! Hold top 1.2s, 4× tap, or apologize first.')
      } else {
        onToast('Device offline — could not feed Kiwi')
      }
      return
    }
    if (res.fed) {
      onToast('Yummy! Kiwi is fed and happy!')
    } else {
      onToast(hungerState === 'angry' ? 'Kiwi is angry! Hold top 1.2s, 4× tap, or apologize first.' : 'Kiwi is already full!')
    }
  }

  const handleApologizeKiwi = async () => {
    const res = await onTriggerAction('/do?apologize=1')
    if (!res || res.ok === false) {
      onToast('Device offline — could not send apology')
      return
    }
    if (res.reconciled) {
      onToast('Kiwi forgave you and is giggling!')
    } else {
      onToast('Kiwi is not angry right now.')
    }
  }

  const handleTriggerSnack = async () => {
    if (!hungerEnabled) {
      onToast('Enable Meal & Hunger Routine first')
      return
    }
    const res = await onTriggerAction('/do?hunger=snack')
    if (!res || res.ok === false) {
      onToast('Device offline — could not trigger snack')
      return
    }
    onToast('Kiwi feels hungry! Feed within 2 minutes.')
  }

  const handleStartTimer = async (sec) => {
    const res = await onTriggerAction(`/do?timer=${sec}`)
    if (!res || res.ok === false) {
      onToast('Device offline — could not start timer')
      return
    }
    onToast(`Timer started for ${Math.round(sec / 60)}m!`)
  }

  const handleStopTimer = async () => {
    const cmd = timerRinging ? 'stop' : 'cancel'
    const res = await onTriggerAction(`/do?timer=${cmd}`)
    if (!res || res.ok === false) {
      onToast('Device offline — could not stop timer')
      return
    }
    onToast(timerRinging ? 'Timer alarm silenced!' : 'Timer cancelled.')
  }

  const handleSetWaterReminder = async (sec) => {
    setRemBusy(true)
    const isOff = sec <= 0
    const res = await onTriggerAction(`/do?rem=${isOff ? 'water:off' : `water:${sec}`}`)
    setRemBusy(false)
    if (!res || res.ok === false) {
      onToast(res?.error || 'Could not update water reminder')
      return
    }
    onToast(isOff ? 'Water reminder stopped.' : `Water reminder set (every ${Math.round(sec / 60)}m)!`)
  }

  const handleDismissReminder = async () => {
    const res = await onTriggerAction('/do?rem=stop')
    if (!res || res.ok === false) {
      onToast('Could not dismiss reminder')
      return
    }
    onToast('Reminder dismissed!')
  }

  const handleDeleteReminderSlot = async (slot) => {
    const res = await onTriggerAction(`/do?rem=del:${slot}`)
    if (!res || res.ok === false) {
      onToast('Could not delete reminder')
      return
    }
    onToast('Reminder removed.')
  }

  const handleAddCustomReminder = async (e) => {
    e?.preventDefault?.()
    const cleanLbl = remLabel.trim() || 'Reminder'
    let cmd = ''
    if (remMode === 'at') {
      if (!/^\d{2}:\d{2}$/.test(remTimeVal)) {
        onToast('Pick a valid time')
        return
      }
      cmd = `at:${remTimeVal}`
    } else {
      const m = Math.max(1, Math.min(10080, Number(remMins) || 15))
      cmd = `in:${Math.round(m * 60)}`
    }
    setRemBusy(true)
    const url = `/do?rem=${encodeURIComponent(cmd)}&lbl=${encodeURIComponent(cleanLbl)}&repeat=${remRepeat ? '1' : '0'}`
    const res = await onTriggerAction(url)
    setRemBusy(false)
    if (!res || res.ok === false) {
      onToast(res?.error || 'Could not add reminder')
      return
    }
    setRemLabel('')
    setRemComposerOpen(false)
    onToast(`Reminder set: ${cleanLbl}!`)
  }

  const currentPersonality = localPersonality || status?.personality || config?.personality || 'friendly'

  const handlePersonalitySelect = async (modeId) => {
    setLocalPersonality(modeId)
    const meta = getPersonalityMeta(modeId)
    if (!onTriggerAction) {
      setLocalPersonality(null)
      return
    }
    const res = await onTriggerAction(`/do?personality=${encodeURIComponent(modeId)}`)
    setLocalPersonality(null)
    if (!res || res.ok === false) {
      onToast?.('Device offline — personality not switched')
      return
    }
    onToast?.(`Personality switched to ${meta.label}!`)
  }

  const renderPersonalityStrip = (compact = false) => {
    const activeMeta = getPersonalityMeta(currentPersonality)
    return (
      <div style={{
        background: 'var(--card-subtle)',
        border: '1px solid var(--border-light)',
        borderRadius: '12px',
        padding: compact ? '8px 10px' : '9px 11px',
        marginBottom: compact ? '0' : '12px'
      }}>
        <div className="u0 u5 u1 u40 u7">
          <span className="u14 u1 u28 u24 u50 u2 u56 u46">
            <Sparkles size={11} color={activeMeta.accent} />
            <span>Personality</span>
          </span>
          <span style={{
            fontSize: '9.5px',
            fontWeight: 800,
            padding: '2px 7px',
            borderRadius: '999px',
            background: activeMeta.bgTint,
            color: activeMeta.accent
          }}>
            {activeMeta.label} · {activeMeta.badge}
          </span>
        </div>
        <div className="flux-chip-row">
          {PERSONALITY_PRESETS.map((p) => {
            const active = currentPersonality === p.id
            return (
              <button
                key={p.id}
                type="button"
                onClick={() => handlePersonalitySelect(p.id)}
                style={{
                  padding: compact ? '4px 10px' : '4px 11px',
                  borderRadius: '999px',
                  background: active ? p.bgTint : 'var(--card-white)',
                  border: active ? `1px solid ${p.accent}` : '1px solid var(--border-light)',
                  color: active ? p.accent : 'var(--text-dark)',
                  fontSize: '11px',
                  fontWeight: active ? 800 : 600,
                  fontFamily: 'inherit',
                  cursor: 'pointer',
                  whiteSpace: 'nowrap',
                  flexShrink: 0,
                  transition: 'all 0.14s ease'
                }}
>
                {p.label}
              </button>
            )
          })}
        </div>
      </div>
    )
  }

  const handleClearConversation = async () => {
    const res = await onTriggerAction('/do?e=clear')
    if (!res || res.ok === false) {
      onToast('Device offline — could not clear chat')
      return
    }
    onToast('Started a fresh topic!')
  }

  const handleRepeatReply = async () => {
    const res = await onTriggerAction('/do?repeat=1')
    if (!res || res.ok === false) {
      onToast(res?.reason === 'empty' ? 'No cached reply to repeat yet' : 'Device offline — cannot replay')
      return
    }
    onToast('Replaying last reply from PSRAM!')
  }

  const handleCircadianToggle = async (checked) => {
    const res = await onTriggerAction(`/do?circ_en=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Sleep Schedule not changed')
      return
    }
    onToast(`Sleep Schedule ${checked ? 'Enabled' : 'Disabled'}`)
  }

  const handleCircStartChange = async (val) => {
    const res = await onTriggerAction(`/do?circ_start=${encodeURIComponent(val)}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Sleep time not updated')
      return
    }
    onToast(`Sleep time set to ${formatTime24To12(val)}`)
  }

  const handleCircEndChange = async (val) => {
    const res = await onTriggerAction(`/do?circ_end=${encodeURIComponent(val)}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Wake time not updated')
      return
    }
    onToast(`Wake time set to ${formatTime24To12(val)}`)
  }

  const handleSnooze = async (mins = 15) => {
    const prevSleeping = isSleeping
    setLocalSleeping(false)
    const res = await onTriggerAction(`/do?snooze=${mins}`)
    if (!res || res.ok === false) {
      setLocalSleeping(prevSleeping)
      onToast('Device offline — could not snooze')
      return
    }
    onToast(`Snoozed sleep for ${mins} minutes`)
  }

  const handleEcoSleepToggle = async (checked) => {
    const res = await onTriggerAction(`/do?eco_sleep=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Sleep power mode not changed')
      return
    }
    onToast(checked ? 'Eco Hardware Deep Sleep enabled' : 'Desk Mode enabled (Wi-Fi & Zzz live)')
  }

  const handleTzChange = async (val) => {
    const res = await onTriggerAction(`/do?tz_min=${encodeURIComponent(val)}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Timezone not updated')
      return
    }
    onToast('Timezone updated & NTP syncing...')
  }

  const handleNightModeChange = async (mode) => {
    const res = await onTriggerAction(`/do?night_mode=${mode}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Night Mode not changed')
      return
    }
    onToast(`Night Mode set to ${mode === 0 ? 'Same' : (mode === 1 ? 'Dim' : 'Screen Off')}`)
  }

  const handleIdleDimToggle = async (checked) => {
    const res = await onTriggerAction(`/do?idle_dim=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      onToast('Device offline — Auto Dim not changed')
      return
    }
    onToast(checked ? 'Auto Dim enabled (dims after 60s idle)' : 'Auto Dim OFF (always stays bright)')
  }

  const handleRgbToggle = async (checked) => {
    const res = await onTriggerAction(`/do?rgb_en=${checked ? '1' : '0'}`)
    if (!res || res.ok === false) {
      onToast('Device offline — NeoPixel LED not changed')
      return
    }
    onToast(`NeoPixel LED ${checked ? 'Enabled' : 'Disabled'}`)
  }



  let statusBadge = 'READY'

  if (isListening) statusBadge = 'LISTENING'
  else if (isSpeaking) statusBadge = 'SPEAKING'
  else if (isBusy) statusBadge = 'THINKING'
  else if (isSleeping) statusBadge = 'SLEEPING'

  const renderQuickSoundboardStrip = () => (
    <div className="u34 u6 u61 u65">
      <div className="u0 u5 u1" style={{ marginBottom: '7px' }}>
        <span className="u14 u1 u8 u11 u3 u4">
          <AudioLines size={13} color="var(--text-muted)" />
          <span>Audio Soundboard FX</span>
        </span>
        <span className="u35 u3 u2">Quick FX</span>
      </div>
      <div className="flux-chip-row">
        {[
          { id: 'coin', lbl: 'Coin' },
          { id: 'giggle', lbl: 'Giggle' },
          { id: 'laser', lbl: 'Laser' },
          { id: 'fanfare', lbl: 'Fanfare' },
          { id: 'sparkle', lbl: 'Sparkle' },
          { id: 'love', lbl: 'Love' },
          { id: 'violin', lbl: 'Violin' },
          { id: 'fart', lbl: 'Cheeky' },
          { id: 'dance', lbl: 'Dance' },
          { id: 'chai', lbl: 'Chai Sip' },
          { id: 'cookie', lbl: 'Cookie' },
          { id: 'sneeze', lbl: 'Sneeze' },
          { id: 'bubble', lbl: 'Bubble' },
          { id: 'book', lbl: 'Book' },
          { id: 'lofi', lbl: 'Lo-Fi' },
          { id: 'stretch', lbl: 'Stretch' }
        ].map((fx) => (
          <button
            key={fx.id}
            type="button"
            onClick={() => handleQuickSoundFx(fx.id, fx.lbl)}
            className="u62 u10 u25 u6 u4 u24 u3 u17 u9 u22 u16"
>
            {fx.lbl}
          </button>
        ))}
      </div>
    </div>
  )

  const renderHardwareSliders = () => {
    const isMuted = vol === 0
    const isOledLow = bright <= 25
    return (
      <div className="u0 u15 u36">
        {/* Speaker Volume */}
        <div className="u34 u6 u61 u65">
          <div className="u0 u5 u1 u38 u7">
            <div className="u0 u1 u8">
              {isMuted ? <VolumeX size={13} color="#F59E0B" /> : <Volume2 size={13} color="var(--text-muted)" />}
              <span className="u11 u3 u4">
                Speaker Volume
              </span>
            </div>
            <div className="u0 u1 u28 u12" style={{ justifyContent: 'flex-end' }}>
              <button
                type="button"
                onClick={() => handleSpeakerPreset('whisper')}
                style={{
                  border: vol> 0 && vol <= 30 ? '1px solid rgba(168, 85, 247, 0.45)' : '1px solid var(--border-light)',
                  borderRadius: '999px',
                  padding: '2px 7px',
                  fontSize: '10px',
                  fontWeight: 700,
                  fontFamily: 'inherit',
                  cursor: 'pointer',
                  background: vol> 0 && vol <= 30 ? 'rgba(168, 85, 247, 0.16)' : 'var(--card-muted)',
                  color: vol> 0 && vol <= 30 ? '#A855F7' : 'var(--text-muted)'
                }}
>
                Whisper
              </button>
              <button
                type="button"
                onClick={() => handleSpeakerPreset('loud')}
                style={{
                  border: vol>= 90 ? '1px solid rgba(14, 165, 233, 0.45)' : '1px solid var(--border-light)',
                  borderRadius: '999px',
                  padding: '2px 7px',
                  fontSize: '10px',
                  fontWeight: 700,
                  fontFamily: 'inherit',
                  cursor: 'pointer',
                  background: vol>= 90 ? 'rgba(14, 165, 233, 0.16)' : 'var(--card-muted)',
                  color: vol>= 90 ? '#0EA5E9' : 'var(--text-muted)'
                }}
>
                Loud
              </button>
              <button
                type="button"
                onClick={handleToggleMute}
                style={{
                  border: '1px solid var(--border-light)',
                  borderRadius: '999px',
                  padding: '2px 8px',
                  fontSize: '10px',
                  fontWeight: 700,
                  fontFamily: 'inherit',
                  cursor: 'pointer',
                  background: isMuted ? 'rgba(245, 158, 11, 0.16)' : 'var(--card-muted)',
                  color: isMuted ? '#F59E0B' : 'var(--text-muted)'
                }}
>
                {isMuted ? 'Unmute' : 'Mute'}
              </button>
              <strong style={{
                fontSize: '12px',
                fontVariantNumeric: 'tabular-nums',
                minWidth: '34px',
                textAlign: 'right',
                color: isMuted ? '#F59E0B' : 'var(--text-dark)'
              }}>
                {vol}%
              </strong>
            </div>
          </div>
          <WakeSlider
            value={vol}
            min={0}
            max={100}
            step={5}
            bars={34}
            height={48}
            restHeight={10}
            gap={4}
            fillColor={isMuted ? '#64748B' : 'var(--slider-fill)'}
            trackColor="var(--slider-track)"
            crestColor="#D2FA4B"
            onDragStart={() => { setSliderDraftHold('vol', vol, 0) }}
            onDragEnd={() => {
              clearSliderDraftSoon('vol', 1500)
            }}
            onChange={(v) => {
              if (v> 0) setLastUnmutedVol(v)
              setSliderDraftHold('vol', v, 0)
              pushSliderValue('vol', `/do?vol=${v}&drag=1`, false)
            }}
            onCommit={(v) => {
              if (v> 0) setLastUnmutedVol(v)
              setSliderDraftHold('vol', v, 1500)
              pushSliderValue('vol', `/do?vol=${v}&commit=1`, true)
            }}
            ariaLabel="Speaker Volume"
          />
        </div>

        {/* OLED Brightness */}
        <div className="u34 u6 u61 u65">
          <div className="u0 u5 u1 u38 u7">
            <div className="u0 u1 u8">
              <Sun size={13} color="var(--text-muted)" />
              <span className="u11 u3 u4">
                OLED Brightness
              </span>
            </div>
            <div className="u0 u1 u8">
              <button
                type="button"
                onClick={() => {
                  const nextB = isOledLow ? 80 : 15
                  setSliderDraftHold('bright', nextB, 1500)
                  pushSliderValue('bright', `/do?brightness=${nextB}`, true)
                }}
                className="u6 u10 u66 u19 u3 u9 u20 u2"
>
                {isOledLow ? 'Bright' : 'Low'}
              </button>
              <strong className="u11 u51 u4" style={{ minWidth: '34px', textAlign: 'right' }}>
                {bright}%
              </strong>
            </div>
          </div>
          <WakeSlider
            value={bright}
            min={0}
            max={100}
            step={5}
            bars={34}
            height={48}
            restHeight={10}
            gap={4}
            fillColor="#0ea5e9"
            trackColor="var(--slider-track)"
            crestColor="#38bdf8"
            onDragStart={() => { setSliderDraftHold('bright', bright, 0) }}
            onDragEnd={() => {
              clearSliderDraftSoon('bright', 1500)
            }}
            onChange={(v) => {
              const clamped = Math.max(5, v)
              setSliderDraftHold('bright', clamped, 0)
              pushSliderValue('bright', `/do?brightness=${clamped}`, false)
            }}
            onCommit={(v) => {
              const clamped = Math.max(5, v)
              setSliderDraftHold('bright', clamped, 1500)
              pushSliderValue('bright', `/do?brightness=${clamped}`, true)
            }}
            ariaLabel="OLED Brightness"
          />
          <div className="u0 u5 u1 u7 u100 u67 u41">
            <label className="flux-toggle u68">
              <input
                type="checkbox"
                checked={idleDimEnabled}
                onChange={(e) => handleIdleDimToggle(e.target.checked)}
              />
              <span className="flux-toggle-slider" />
              <span className="u23 u3 u4">
                Auto Dim (60s Idle)
              </span>
            </label>
            <span className="u35 u3 u2">
              {idleDimEnabled ? 'Eco 10% on Idle' : 'Always Bright'}
            </span>
          </div>
        </div>

        {/* NeoPixel RGB Brightness (Slider Only; toggle lives in RGB Light card) */}
        <div className="u34 u6 u61 u65">
          <div className="u0 u5 u1 u38 u7">
            <div className="u0 u1 u8">
              <Lightbulb size={13} color="var(--text-muted)" />
              <span className="u11 u3 u4">
                NeoPixel RGB
              </span>
            </div>
            <div className="u0 u1 u8">
              {!rgbEnabled && (
                <span className="u35 u3 u69 u10 u20 u2 u6">
                  OFF
                </span>
              )}
              <strong style={{
                fontSize: '12px',
                fontVariantNumeric: 'tabular-nums',
                minWidth: '34px',
                textAlign: 'right',
                color: rgbEnabled ? '#10B981' : 'var(--text-muted)'
              }}>
                {rgbBright}%
              </strong>
            </div>
          </div>
          <WakeSlider
            value={rgbBright}
            min={0}
            max={100}
            step={5}
            bars={34}
            height={48}
            restHeight={10}
            gap={4}
            fillColor={rgbEnabled ? '#10B981' : '#64748B'}
            trackColor="var(--slider-track)"
            crestColor="#34D399"
            onDragStart={() => { setSliderDraftHold('rgbBright', rgbBright, 0) }}
            onDragEnd={() => {
              clearSliderDraftSoon('rgbBright', 1500)
            }}
            onChange={(v) => {
              setSliderDraftHold('rgbBright', v, 0)
              if (rgbEnabled) {
                pushSliderValue('rgbBright', `/do?rgb_bright=${v}`, false)
              }
            }}
            onCommit={(v) => {
              setSliderDraftHold('rgbBright', v, 1500)
              if (!rgbEnabled && v> 0) {
                onTriggerAction?.('/do?rgb_en=1')
              }
              pushSliderValue('rgbBright', `/do?rgb_bright=${v}`, true)
            }}
            ariaLabel="NeoPixel RGB Brightness"
          />
        </div>
      </div>
    )
  }

  const isEqualSchedule = circEnabled && circStart === circEnd

  let sleepBadgeText = 'AWAKE'
  let sleepBadgeColor = '#15803D'
  let sleepBadgeBg = 'rgba(52, 199, 89, 0.15)'
  if (isSleeping) {
    sleepBadgeText = circManualActive && !circScheduledActive ? 'MANUAL SLEEP' : 'SCHEDULED SLEEP'
    sleepBadgeColor = '#DC2626'
    sleepBadgeBg = '#FEE2E2'
  } else if (tempWakeSec> 0) {
    sleepBadgeText = tempWakeSec>= 60 ? `SNOOZE ${Math.ceil(tempWakeSec / 60)}M` : `PEEK ${tempWakeSec}S`
    sleepBadgeColor = '#B45309'
    sleepBadgeBg = '#FEF3C7'
  } else if (skipTonight) {
    sleepBadgeText = 'OVERRIDE'
    sleepBadgeColor = '#0284C7'
    sleepBadgeBg = 'rgba(14, 165, 233, 0.15)'
  }

  const renderHungerPanel = (isCompact = true) => {
    const isHungry = hungerEnabled && hungerState === 'hungry'
    const isAngry = hungerEnabled && hungerState === 'angry'
    const badgeBg = !hungerEnabled
      ? 'var(--card-muted)'
      : isAngry
        ? 'rgba(239, 68, 68, 0.16)'
        : isHungry
          ? 'rgba(245, 158, 11, 0.18)'
          : 'rgba(16, 185, 129, 0.15)'
    const badgeColor = !hungerEnabled
      ? 'var(--text-muted)'
      : isAngry
        ? '#EF4444'
        : isHungry
          ? '#D97706'
          : '#10B981'
    const badgeLabel = !hungerEnabled
      ? 'OFF'
      : isAngry
        ? 'ANGRY'
        : isHungry
          ? `HUNGRY · ${hungerTimerStr}`
          : 'SATISFIED'

    return (
      <div style={{
        background: isCompact ? 'var(--card-subtle)' : 'transparent',
        border: isCompact ? `1px solid ${isAngry ? 'rgba(239,68,68,0.35)' : (isHungry ? 'rgba(245,158,11,0.38)' : 'var(--border-light)')}` : 'none',
        borderRadius: isCompact ? '12px' : 0,
        padding: isCompact ? '10px 12px' : 0,
        marginBottom: isCompact ? '10px' : 0
      }}>
        <div className="u0 u5 u1 u7 u40">
          <label className="flux-toggle" style={{ '--toggle-accent': isAngry ? '#EF4444' : '#F59E0B' }}>
            <input
              type="checkbox"
              checked={hungerEnabled}
              onChange={(e) => handleHungerToggle(e.target.checked)}
            />
            <span className="flux-toggle-slider" />
            <span className="u11 u3 u4 u14 u1 u28">
              <Utensils size={12} color={isAngry ? '#EF4444' : 'var(--text-muted)'} />
              <span>Meal &amp; Hunger</span>
            </span>
          </label>

          <span style={{
            fontSize: '9.5px',
            fontWeight: 800,
            padding: '2px 7px',
            borderRadius: '999px',
            background: badgeBg,
            color: badgeColor,
            fontVariantNumeric: 'tabular-nums',
            whiteSpace: 'nowrap'
          }}>
            {badgeLabel}
          </span>
        </div>

        <div className="u0 u1 u5 u7 u12">
          <span className="u18 u2 u101 u31" style={{ minWidth: '140px' }}>
            {!hungerEnabled
              ? 'Meal reminders paused.'
              : isAngry
                ? `Missed ${hungerMeal}! Hold top 1.2s, 4× tap, or apologize to make up.`
                : isHungry
                  ? `Asking for ${hungerMeal}! Hold top 1.2s or feed within ${hungerTimerStr}.`
                  : 'Breakfast 8:30 · Lunch 1:00 · Dinner 8:00'}
          </span>

          {hungerEnabled && (
            isHungry ? (
              <button
                type="button"
                onClick={handleFeedKiwi}
                className="u14 u1 u28 u80 u10 u70 u18 u3 u17 u9 u16" style={{ border: '1px solid rgba(245, 158, 11, 0.45)', background: 'linear-gradient(135deg, #F59E0B 0%, #D97706 100%)' }}
>
                <Utensils size={11} />
                <span>Feed Now</span>
              </button>
            ) : isAngry ? (
              <button
                type="button"
                onClick={handleApologizeKiwi}
                className="u14 u1 u28 u80 u10 u102 u103 u70 u18 u3 u17 u9 u16"
>
                <Heart size={11} />
                <span>Apologize</span>
              </button>
            ) : (
              <button
                type="button"
                onClick={handleTriggerSnack}
                className="u14 u1 u32 u10 u6 u25 u4 u24 u3 u17 u9 u16" style={{ padding: '4px 9px' }}
>
                <Utensils size={10} color="var(--text-muted)" />
                <span>Ask Snack</span>
              </button>
            )
          )}
        </div>
      </div>
    )
  }

  const renderTimerPanel = (isCompact = true) => {
    const pillColor = timerRinging ? '#DC2626' : (timerActive ? '#0284C7' : 'var(--text-muted)')
    const pillBg = timerRinging
      ? 'rgba(239, 68, 68, 0.16)'
      : (timerActive ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-muted)')
    const pillText = timerRinging ? 'RINGING' : (timerActive ? timerRemainStr : 'IDLE')

    return (
      <div style={{
        background: timerRinging ? 'rgba(239, 68, 68, 0.06)' : 'var(--card-subtle)',
        border: timerRinging
          ? '1px solid rgba(239, 68, 68, 0.35)'
          : (timerActive ? '1px solid rgba(14, 165, 233, 0.32)' : '1px solid var(--border-light)'),
        borderRadius: '12px',
        padding: isCompact ? '10px 12px' : '12px 14px',
        marginBottom: isCompact ? '10px' : '0',
        display: 'flex',
        flexDirection: 'column',
        gap: '8px'
      }}>
        <div className="u0 u5 u1 u7">
          <span className="u14 u1 u8 u11 u3 u4">
            <Timer size={13} color={timerRinging ? '#EF4444' : 'var(--text-muted)'} />
            <span>Robot Timer</span>
          </span>
          <span style={{
            fontSize: '9.5px',
            fontWeight: 800,
            padding: '2px 8px',
            borderRadius: '999px',
            background: pillBg,
            color: pillColor,
            fontVariantNumeric: 'tabular-nums'
          }}>
            {pillText}
          </span>
        </div>

        <div className="u0 u1 u5 u8 u12">
          {(timerActive || timerRinging) ? (
            <>
              <span style={{ fontSize: '11px', color: timerRinging ? '#EF4444' : 'var(--text-muted)', fontWeight: 600 }}>
                {timerRinging ? 'Alarm ringing on Kiwi!' : `${timerRemainStr} remaining`}
              </span>
              <button
                type="button"
                onClick={handleStopTimer}
                style={{
                  padding: '4px 10px',
                  borderRadius: '999px',
                  border: '1px solid rgba(239, 68, 68, 0.38)',
                  background: timerRinging ? 'linear-gradient(135deg, #EF4444 0%, #DC2626 100%)' : 'var(--card-white)',
                  color: timerRinging ? '#FFFFFF' : '#DC2626',
                  fontSize: '10.5px',
                  fontWeight: 700,
                  fontFamily: 'inherit',
                  cursor: 'pointer'
                }}
>
                {timerRinging ? 'Stop Alarm' : 'Cancel Timer'}
              </button>
            </>
          ) : (
            <>
              <span className="u18 u2">Quick start:</span>
              <div className="u0 u28">
                {[
                  { sec: 60, lbl: '1m' },
                  { sec: 300, lbl: '5m' },
                  { sec: 600, lbl: '10m' }
                ].map((p) => (
                  <button
                    key={p.sec}
                    type="button"
                    onClick={() => handleStartTimer(p.sec)}
                    className="u104 u10 u6 u25 u4 u24 u3 u17 u9"
>
                    {p.lbl}
                  </button>
                ))}
              </div>
            </>
          )}
        </div>
      </div>
    )
  }

  const renderRemindersPanel = (isCompact = true) => {
    const activeCount = remindersList.length
    const pillColor = remRinging ? '#DC2626' : (activeCount> 0 ? '#0284C7' : 'var(--text-muted)')
    const pillBg = remRinging
      ? 'rgba(239, 68, 68, 0.16)'
      : (activeCount> 0 ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-muted)')
    const pillText = remRinging ? 'RINGING' : (activeCount> 0 ? `${activeCount} ACTIVE` : 'NONE')

    const fmtRepeat = (sec, wallClock, dueStr) => {
      if (!sec) return wallClock ? dueStr : `In ${dueStr}`
      if (wallClock && sec === 86400) return `Daily ${dueStr}`
      if (sec>= 3600 && sec % 3600 === 0) return `Every ${sec / 3600}h`
      return `Every ${Math.max(1, Math.round(sec / 60))}m`
    }

    return (
      <div style={{
        background: remRinging ? 'rgba(239, 68, 68, 0.06)' : 'var(--card-subtle)',
        border: remRinging
          ? '1px solid rgba(239, 68, 68, 0.35)'
          : (activeCount> 0 ? '1px solid rgba(14, 165, 233, 0.30)' : '1px solid var(--border-light)'),
        borderRadius: '12px',
        padding: isCompact ? '10px 12px' : '12px 14px',
        marginBottom: isCompact ? '10px' : '0',
        display: 'flex',
        flexDirection: 'column',
        gap: '8px'
      }}>
        <div className="u0 u5 u1 u7">
          <span className="u14 u1 u8 u11 u3 u4">
            <Bell size={13} color={remRinging ? '#EF4444' : 'var(--text-muted)'} />
            <span>Reminders &amp; Water</span>
          </span>
          <div className="u14 u1 u8">
            <button
              type="button"
              onClick={() => setRemComposerOpen((v) => !v)}
              title="Add reminder"
              className="u14 u1 u105 u69 u10 u6 u25 u4 u35 u3 u17 u9"
>
              <Plus size={10} />
              <span>{remComposerOpen ? 'Close' : 'Add'}</span>
            </button>
            <span style={{
              fontSize: '9.5px', fontWeight: 800, padding: '2px 8px',
              borderRadius: '999px', background: pillBg, color: pillColor
            }}>
              {pillText}
            </span>
          </div>
        </div>

        {remRinging && (
          <div className="u0 u1 u5 u7">
            <span className="u23 u3 u106">
              {remRingLabel}
            </span>
            <button
              type="button"
              onClick={handleDismissReminder}
              className="u62 u10 u26 u103 u70 u24 u3 u17 u9"
>
              Dismiss
            </button>
          </div>
        )}

        {/* Quick Water Reminder Strip */}
        <div className="u0 u1 u5 u8 u12">
          <span style={{ display: 'inline-flex', alignItems: 'center', gap: '4px', fontSize: '11px', color: waterReminder ? '#0284C7' : 'var(--text-muted)', fontWeight: waterReminder ? 700 : 500 }}>
            <Droplets size={12} color={waterReminder ? '#0EA5E9' : 'var(--text-muted)'} />
            <span>Water:</span>
          </span>
          <div className="u0 u32 u12">
            {[
              { sec: 600, lbl: '10m' },
              { sec: 1200, lbl: '20m' },
              { sec: 1800, lbl: '30m' },
              { sec: 3600, lbl: '1h' }
            ].map((w) => {
              const activeMatch = Number(waterReminder?.repeatSec) === w.sec
              return (
                <button
                  key={w.sec}
                  type="button"
                  disabled={remBusy}
                  onClick={() => handleSetWaterReminder(activeMatch ? 0 : w.sec)}
                  style={{
                    padding: '3px 8px', borderRadius: '999px',
                    border: activeMatch ? '1px solid #0EA5E9' : '1px solid var(--border-light)',
                    background: activeMatch ? 'rgba(14, 165, 233, 0.16)' : 'var(--card-white)',
                    color: activeMatch ? '#0284C7' : 'var(--text-dark)',
                    fontSize: '10px', fontWeight: 700, fontFamily: 'inherit', cursor: 'pointer'
                  }}
>
                  {w.lbl}
                </button>
              )
            })}
            {waterReminder && (
              <button
                type="button"
                disabled={remBusy}
                onClick={() => handleSetWaterReminder(0)}
                className="u10 u25 u19 u3 u17 u9" style={{ padding: '3px 7px', border: '1px solid rgba(239, 68, 68, 0.35)', color: '#DC2626' }}
>
                Off
              </button>
            )}
          </div>
        </div>

        {/* Inline Add Reminder Composer */}
        {remComposerOpen && (
          <form onSubmit={handleAddCustomReminder} className="u0 u15 u8 u41" style={{ paddingTop: '6px' }}>
            <input
              type="text"
              value={remLabel}
              maxLength={40}
              onChange={(e) => setRemLabel(e.target.value)}
              placeholder="Reminder (e.g. Gym, Medicine)"
              className="u30 u54 u42 u6 u25 u4 u18 u17" style={{ padding: '6px 9px', outline: 'none' }}
            />
            <div className="u0 u1 u8 u12">
              <button
                type="button"
                onClick={() => setRemMode((m) => (m === 'in' ? 'at' : 'in'))}
                className="u71 u42 u6 u25 u4 u24 u3 u17 u9"
>
                {remMode === 'in' ? 'In (min)' : 'At Time'}
              </button>
              {remMode === 'in' ? (
                <input
                  type="number"
                  min={1}
                  max={10080}
                  value={remMins}
                  onChange={(e) => setRemMins(e.target.value)}
                  className="u42 u6 u25 u4 u18 u17" style={{ width: '62px', padding: '4px 7px' }}
                />
              ) : (
                <input
                  type="time"
                  value={remTimeVal}
                  onChange={(e) => setRemTimeVal(e.target.value)}
                  className="u42 u6 u25 u4 u18 u17" style={{ padding: '3px 6px' }}
                />
              )}
              <label className="u14 u1 u32 u24 u2 u9">
                <input type="checkbox" checked={remRepeat} onChange={(e) => setRemRepeat(e.target.checked)} />
                <span>{remMode === 'at' ? 'Daily' : 'Repeat'}</span>
              </label>
              <button
                type="submit"
                disabled={remBusy}
                className="u62 u42 u26 u70 u24 u3 u17 u9" style={{ marginLeft: 'auto', background: '#0284C7' }}
>
                Save
              </button>
            </div>
          </form>
        )}

        {/* Active Reminders List */}
        {activeCount> 0 && (
          <div className="u0 u15 u32" style={{ paddingTop: '2px' }}>
            {remindersList.map((r) => (
              <div key={r.slot} className="u0 u1 u5 u8 u71 u42 u25 u6">
                <div className="u0 u1 u8 u21">
                  <span className="u18 u3 u4 u39 u49 u22">
                    {r.label}
                  </span>
                  <span className="u35 u3 u72 u107 u108 u10 u16">
                    {fmtRepeat(Number(r.repeatSec || 0), Boolean(r.wallClock), r.dueStr)}
                  </span>
                </div>
                <button
                  type="button"
                  onClick={() => handleDeleteReminderSlot(r.slot)}
                  title="Remove reminder"
                  className="u26 u29 u81 u9 u14 u2"
>
                  <X size={12} />
                </button>
              </div>
            ))}
          </div>
        )}
      </div>
    )
  }

  const renderSleepSchedulePanel = (isCompact = true) => (
    <div style={{ display: 'flex', flexDirection: 'column', gap: isCompact ? '8px' : '10px' }}>
      {/* Live Clock Sync & Power State Row */}
      <div className="u0 u5 u1 u8 u12">
        <span style={{
          display: 'inline-flex',
          alignItems: 'center',
          gap: '4px',
          fontSize: '10px',
          fontWeight: 700,
          padding: '2px 8px',
          borderRadius: '999px',
          background: timeSynced ? 'var(--card-muted)' : '#FEF3C7',
          color: timeSynced ? 'var(--text-dark)' : '#B45309',
          border: '1px solid var(--border-light)'
        }}>
          <Clock size={10} />
          <span>{timeSynced ? formatTime24To12(localTimeStr) : 'Waiting NTP...'}</span>
        </span>
        <span style={{
          fontSize: '9.5px',
          fontWeight: 800,
          padding: '2px 8px',
          borderRadius: '999px',
          background: sleepBadgeBg,
          color: sleepBadgeColor,
          letterSpacing: '0.03em'
        }}>
          {sleepBadgeText}
        </span>
      </div>

      {/* Put to Sleep / Wake Up + Snooze 15m */}
      <div className="u0 u8">
        <button
          type="button"
          onClick={handleSleepToggle}
          className="flux-btn"
          style={{
            flex: 1,
            padding: isCompact ? '10px 12px' : '11px 16px',
            borderRadius: '12px',
            background: isSleeping ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)' : 'var(--card-dark)',
            color: '#FFFFFF',
            fontWeight: 800,
            fontSize: isCompact ? '12px' : '13px',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'center',
            gap: '7px',
            cursor: 'pointer',
            border: isSleeping ? '1px solid #38BDF8' : 'none',
            boxShadow: isSleeping ? '0 4px 14px rgba(14, 165, 233, 0.35)' : '0 4px 14px rgba(0, 0, 0, 0.14)',
            transition: 'all 0.2s ease'
          }}
>
          {isSleeping ? <Sun size={isCompact ? 14 : 16} /> : <Moon size={isCompact ? 14 : 16} />}
          <span>{isSleeping ? 'Wake Kiwi Up' : 'Put to Sleep'}</span>
        </button>
        {isSleeping && (
          <button
            type="button"
            onClick={() => handleSnooze(15)}
            className="flux-btn"
            title="Wake briefly for 15 minutes without disabling schedule"
            style={{
              padding: isCompact ? '10px 11px' : '11px 14px',
              borderRadius: '12px',
              background: 'var(--card-subtle)',
              color: 'var(--text-dark)',
              border: '1px solid var(--border-light)',
              fontWeight: 800,
              fontSize: '11px',
              whiteSpace: 'nowrap',
              cursor: 'pointer'
            }}
>
            +15m
          </button>
        )}
      </div>

      {/* Sleep Schedule (Circadian) Box */}
      <div style={{
        background: 'var(--card-subtle)',
        border: '1px solid var(--border-light)',
        borderRadius: '12px',
        padding: isCompact ? '10px 12px' : '12px 14px',
        display: 'flex',
        flexDirection: 'column',
        gap: '8px'
      }}>
        <div className="u0 u5 u1">
          <label className="flux-toggle" style={{ '--toggle-accent': '#6366F1' }}>
            <input
              type="checkbox"
              checked={circEnabled}
              onChange={(e) => handleCircadianToggle(e.target.checked)}
            />
            <span className="flux-toggle-slider" />
            <span className="u11 u3 u4">
              Sleep Schedule
            </span>
          </label>
          <span style={{
            fontSize: '10px',
            fontWeight: 800,
            color: circEnabled ? '#15803D' : 'var(--text-muted)',
            background: circEnabled ? 'rgba(52, 199, 89, 0.15)' : 'var(--card-muted)',
            padding: '2px 8px',
            borderRadius: '999px'
          }}>
            {circEnabled ? 'SCHEDULE ON' : 'OFF'}
          </span>
        </div>

        <div className="u63 u7" style={{ gridTemplateColumns: 'minmax(0, 1fr) minmax(0, 1fr)' }}>
          <div className="u21">
            <label htmlFor={`circ-start-${isCompact ? 'm' : 'd'}`} className="u19 u2 u37 u109 u13">Sleep At</label>
            <FluxSelect
              id={`circ-start-${isCompact ? 'm' : 'd'}`}
              compact={isCompact}
              dark={false}
              value={circStart}
              onChange={(e) => handleCircStartChange(e.target.value)}
              options={startOptions}
            />
          </div>
          <div className="u21">
            <label htmlFor={`circ-end-${isCompact ? 'm' : 'd'}`} className="u19 u2 u37 u109 u13">Wake At</label>
            <FluxSelect
              id={`circ-end-${isCompact ? 'm' : 'd'}`}
              compact={isCompact}
              dark={false}
              value={circEnd}
              onChange={(e) => handleCircEndChange(e.target.value)}
              options={endOptions}
            />
          </div>
        </div>

        {isEqualSchedule && (
          <div className="u19 u71 u42 u13" style={{ color: '#B45309', background: '#FEF3C7' }}>
            Sleep At and Wake At are identical — schedule is paused until changed.
          </div>
        )}

        {/* Night Display Mode */}
        <div className="u41 u67">
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '6px', marginBottom: nightMode === 1 ? '8px' : '0' }}>
            <span className="u18 u13 u2">Night Display</span>
            <div className="u0 u32 u20 u81 u42 u6">
              {[
                { m: 0, l: 'Same' },
                { m: 1, l: 'Dim' },
                { m: 2, l: 'Off' }
              ].map((opt) => (
                <button
                  key={opt.m}
                  type="button"
                  onClick={() => handleNightModeChange(opt.m)}
                  style={{
                    border: 'none',
                    borderRadius: '6px',
                    padding: '3px 8px',
                    fontSize: '10px',
                    fontWeight: 700,
                    cursor: 'pointer',
                    background: nightMode === opt.m ? 'var(--card-dark)' : 'transparent',
                    color: nightMode === opt.m ? '#FFFFFF' : 'var(--text-muted)'
                  }}
>
                  {opt.l}
                </button>
              ))}
            </div>
          </div>
          {nightMode === 1 && (
            <div>
              <div className="u0 u5 u24 u110">
                <span className="u2 u13">Night Brightness</span>
                <strong className="u4">{nightBright}%</strong>
              </div>
              <WakeSlider
                value={nightBright}
                min={5}
                max={100}
                step={5}
                bars={30}
                height={38}
                restHeight={9}
                gap={3}
                fillColor="#6366F1"
                trackColor="var(--slider-track)"
                crestColor="#818CF8"
                onDragStart={() => { setSliderDraftHold('nightBright', nightBright, 0) }}
                onDragEnd={() => {
                  clearSliderDraftSoon('nightBright', 1500)
                }}
                onChange={(v) => {
                  setSliderDraftHold('nightBright', v, 0)
                  pushSliderValue('nightBright', `/do?night_bright=${v}`)
                }}
                onCommit={(v) => {
                  setSliderDraftHold('nightBright', v, 1500)
                  pushSliderValue('nightBright', `/do?night_bright=${v}&commit=1`, true)
                }}
                ariaLabel="Night OLED Brightness"
              />
            </div>
          )}
        </div>

        {/* Desk Mode vs Eco Deep Sleep + Timezone */}
        <div className="u41 u67 u0 u15 u7">
          <div className="u0 u5 u1 u7">
            <label className="flux-toggle" style={{ '--toggle-accent': '#14B8A6' }}>
              <input
                type="checkbox"
                checked={ecoSleepEnabled}
                onChange={(e) => handleEcoSleepToggle(e.target.checked)}
              />
              <span className="flux-toggle-slider" />
              <span className="u23 u3 u4">
                Eco Deep Sleep
              </span>
            </label>
            <span className="u35 u3 u2">
              {ecoSleepEnabled ? 'Battery (Wi-Fi Off)' : 'Desk (Zzz + Web)'}
            </span>
          </div>

          <div className="u0 u1 u5 u7">
            <span className="u24 u2 u13 u22">Timezone</span>
            <div className="u31 u21" style={{ maxWidth: '175px' }}>
              <FluxSelect
                compact
                dark={false}
                value={tzMin}
                onChange={(e) => handleTzChange(e.target.value)}
                options={tzOptions}
              />
            </div>
          </div>
        </div>
      </div>
    </div>
  )

  const renderLastChatCard = (extraStyle = {}) => {
    if (!(status?.question || status?.answer || (status?.history ?? 0)> 0)) return null
    return (
      <div
        style={{
          background: 'var(--card-subtle)',
          border: '1px solid var(--border-light)',
          borderRadius: '12px',
          padding: '10px 12px',
          fontSize: '12px',
          lineHeight: 1.45,
          display: 'flex',
          flexDirection: 'column',
          gap: '5px',
          overflowWrap: 'anywhere',
          wordBreak: 'break-word',
          maxHeight: '170px',
          overflowY: 'auto',
          ...extraStyle
        }}
>
        <div className="u0 u5 u1 u7">
          <span className="u19 u50 u2 u56 u46">
            Last Chat{status?.history ? ` · ${status.history} turns` : ''}
          </span>
          <div className="u14 u1 u8">
            {status?.repeatReady && (
              <button
                type="button"
                className="flux-hit-btn u14 u1 u32 u62 u10 u19 u3 u17 u9"
                onClick={handleRepeatReply}
                title="Replay last audio instantly from PSRAM"
                style={{ border: '1px solid rgba(16, 185, 129, 0.35)', background: 'rgba(16, 185, 129, 0.12)', color: '#059669' }}
>
                <Volume2 size={10} />
                <span>Repeat</span>
              </button>
            )}
            <button
              type="button"
              className="flux-hit-btn u14 u1 u32 u62 u10 u19 u3 u17 u9"
              onClick={handleClearConversation}
              style={{ border: '1px solid var(--border-light)', background: 'var(--card-white)', color: 'var(--text-muted)' }}
>
              <RotateCcw size={10} />
              <span>New Topic</span>
            </button>
          </div>
        </div>
        {status?.question && (
          <div><strong className="u2">You:</strong> {status.question}</div>
        )}
        {status?.answer && (
          <div><strong className="u4">Kiwi:</strong> {status.answer}</div>
        )}
      </div>
    )
  }

  const renderVitalMeters = (isDark) => {
    const meters = [
      {
        key: 'sram',
        label: isDark ? 'SRAM (Heap)' : 'SRAM',
        labelColor: isDark ? undefined : 'var(--text-dark)',
        freeText: vitals.freeKb != null ? `${vitals.freeKb} KB` : '--',
        freeColor: '#38BDF8',
        pct: vitals.ramUsedPct,
        barColor: vitals.ramUsedPct> 85 ? (isDark ? '#F43F5E' : '#EF4444') : (isDark ? '#38BDF8' : '#0EA5E9'),
        leftSub: vitals.hasLiveHeap ? `${vitals.ramUsedPct}% used` : '--',
        rightSub: vitals.totalKb != null ? `${vitals.totalKb} KB${isDark ? ' total' : ''}` : '--'
      },
      ...(vitals.hasPsram ? [{
        key: 'psram',
        label: isDark ? '2MB PSRAM' : `${vitals.psramTotalMb}MB PSRAM`,
        labelColor: isDark ? '#34D399' : '#10B981',
        freeText: vitals.psramFreeKb>= 1024 ? `${vitals.psramFreeMb} MB` : `${vitals.psramFreeKb} KB`,
        freeColor: isDark ? '#34D399' : '#10B981',
        pct: vitals.psramPct,
        barColor: isDark ? '#34D399' : '#10B981',
        leftSub: isDark ? `${vitals.psramPct}% used (${vitals.psramUsedKb} KB)` : `${vitals.psramPct}% (${vitals.psramUsedKb} KB)`,
        rightSub: isDark ? `${vitals.psramTotalMb} MB Chip` : `${vitals.psramTotalMb} MB`
      }] : []),
      {
        key: 'flash',
        label: isDark ? 'Flash App' : 'App Flash',
        labelColor: isDark ? undefined : 'var(--text-dark)',
        freeText: vitals.flashFreeKb != null ? (vitals.flashFreeKb>= 1024 ? `${vitals.flashFreeMb} MB` : `${vitals.flashFreeKb} KB`) : '--',
        freeColor: '#A78BFA',
        pct: vitals.flashPct,
        barColor: vitals.flashPct> 90 ? (isDark ? '#F43F5E' : '#EF4444') : (isDark ? '#A78BFA' : '#8B5CF6'),
        leftSub: vitals.hasLiveFlash ? `${vitals.flashPct}% (${vitals.flashUsedMb}M)` : '--',
        rightSub: vitals.flashTotalMb != null ? `${vitals.flashTotalMb}M App` : '--'
      }
    ]
    const lblSz = isDark ? '11px' : '10px'
    const subSz = isDark ? '9px' : '8.5px'
    const freeWordColor = isDark ? '#FFFFFF' : 'var(--text-muted)'
    return meters.map((m) => (
      <div key={m.key} style={isDark ? { minWidth: 0 } : undefined}>
        <div className="kv-meter-head" style={isDark ? undefined : { marginBottom: '4px' }}>
          <span style={{ fontSize: lblSz, opacity: isDark ? 0.8 : 1, color: m.labelColor, fontWeight: isDark ? 600 : 700, whiteSpace: isDark ? undefined : 'nowrap' }}>{m.label}</span>
          <span style={{ fontSize: lblSz, fontWeight: isDark ? 700 : 800, color: m.freeColor, fontVariantNumeric: 'tabular-nums', whiteSpace: isDark ? undefined : 'nowrap' }}>
            {m.freeText}{m.freeText !== '--' && <span style={{ opacity: isDark ? 0.75 : 0.65, fontWeight: 500, color: freeWordColor }}> free</span>}
          </span>
        </div>
        <div className="kv-meter-track">
          <div className="kv-meter-fill" style={{ width: `${Math.min(100, Math.max(0, m.pct))}%`, background: m.barColor }} />
        </div>
        <div className="kv-meter-sub">
          <span style={{ fontSize: subSz, opacity: isDark ? 0.7 : 1, color: isDark ? undefined : 'var(--text-muted)' }}>{m.leftSub}</span>
          <span style={{ fontSize: subSz, opacity: isDark ? 0.7 : 1, color: isDark ? undefined : 'var(--text-muted)' }}>{m.rightSub}</span>
        </div>
      </div>
    ))
  }

  return (

    <div>

      {/* ================= DESKTOP / MOBILE EXCLUSIVE LAYOUT (via matchMedia) ================= */}
      {!isMobile ? (
        <div className="desktop-console-layout">

          {/* 3 EQUALLY DIVIDED COLUMNS GRID */}
          <div className="desktop-3col-grid">

            {/* ================= COLUMN 1: KIWI CORE & EYES ================= */}

            <div className="flux-white-card u5">

              <div>

                <div className="flux-card-header">

                  <span className="flux-card-title">

                    <Activity size={15} />

                    <span>Kiwi Live Console</span>

                  </span>

                  <span style={{

                    background: isSleeping ? '#8E8E93' : 'var(--accent-lime)',

                    color: '#16181D',

                    fontSize: '11px',

                    fontWeight: 800,

                    padding: '2px 8px',

                    borderRadius: '999px'

                  }}>

                    {statusBadge}

                  </span>

                </div>



                {/* Desktop Vitals Deck (Live Hardware Telemetry) */}
                <div className="kv-vitals-desk">
                  {/* Header */}
                  <div className="u0 u1 u5 u30">
                    <span className="u14 u1 u8 u11 u3 u46 u56" style={{ opacity: 0.9 }}>
                      <Cpu size={13} color="rgba(255, 255, 255, 0.72)" />
                      <span>Vitals</span>
                    </span>
                    <span style={{
                      fontSize: '9px',
                      fontWeight: 800,
                      background: vitals.hasPsram ? 'rgba(52, 211, 153, 0.18)' : 'rgba(255, 255, 255, 0.18)',
                      color: vitals.hasPsram ? '#34D399' : '#FFFFFF',
                      border: vitals.hasPsram ? '1px solid rgba(52, 211, 153, 0.4)' : 'none',
                      padding: '2px 8px',
                      borderRadius: '999px',
                      letterSpacing: '0.04em',
                      whiteSpace: 'nowrap'
                    }}>
                      {vitals.cpuMhz != null
                        ? (vitals.hasPsram ? `ESP32-S3 · ${vitals.cpuMhz} MHz · +${vitals.psramTotalMb}MB` : `ESP32-S3 · ${vitals.cpuMhz} MHz`)
                        : 'ESP32-S3 · OFFLINE'}
                    </span>
                  </div>

                  {/* Stats Grid (2x2 avoids horizontal clipping on narrow laptop widths) */}
                  <div className="kv-vitals-grid">
                    {/* CPU Core Temp */}
                    <div className="u21">
                      <span className="u18 u13 u37" style={{ opacity: 0.8 }}>CPU Temp</span>
                      <span style={{ fontSize: '22px', fontWeight: 800, letterSpacing: '-0.02em', color: vitals.tempColor, fontVariantNumeric: 'tabular-nums' }}>
                        {vitals.cpuTemp != null ? <>{vitals.cpuTemp}°<span className="u52 u13 u111">C</span></> : '--'}
                      </span>
                    </div>

                    {renderVitalMeters(true)}
                  </div>
                </div>



                {/* Personality Quick Switcher */}
                {renderPersonalityStrip(false)}

                {/* Prompt Box + Glowing Mic */}
                <form onSubmit={(e) => { e.preventDefault(); handleSendPrompt(); }} className="u0 u1 u7 u43">
                  <input
                    type="text"
                    aria-label="Ask Kiwi anything"
                    maxLength={500}
                    value={promptText}
                    onChange={(e) => setPromptText(e.target.value)}
                    placeholder={isListening ? 'Listening...' : 'Ask Kiwi anything...'}
                    style={{
                      flex: 1,
                      minWidth: 0,
                      height: '44px',
                      boxSizing: 'border-box',
                      padding: '0 16px',
                      borderRadius: '999px',
                      background: 'var(--card-muted)',
                      border: `1px solid ${isListening ? 'rgba(16, 185, 129, 0.5)' : 'var(--border-light)'}`,
                      color: 'var(--text-dark)',
                      fontSize: '13px'
                    }}
                  />
                  <button
                    type="button"
                    onClick={handleMicToggle}
                    aria-label={isListening ? 'Stop voice listening' : 'Start voice listening'}
                    title={isListening ? 'Stop listening' : 'Tap to speak'}
                    className="kv-round-btn-44"
                    style={{
                      cursor: 'pointer',
                      background: isListening ? 'rgba(239, 68, 68, 0.14)' : 'var(--card-muted)',
                      border: `1px solid ${isListening ? 'rgba(239, 68, 68, 0.45)' : 'var(--border-light)'}`,
                      color: isListening ? '#EF4444' : '#0EA5E9',
                      boxShadow: isListening ? '0 0 12px rgba(239, 68, 68, 0.28)' : 'none',
                      transition: 'all 0.16s ease'
                    }}
>
                    {isListening ? <MicOff size={15} /> : <Mic size={15} />}
                  </button>
                  <button
                    type="submit"
                    disabled={sendingPrompt || !promptText.trim()}
                    className="flux-btn kv-round-btn-44"
                    aria-label="Send prompt"
>
                    <Send size={14} />
                  </button>
                </form>



                {/* Last Conversation Bubble */}
                {renderLastChatCard({ marginBottom: '12px' })}

                {/* Live OLED Face Mirror (1KB PSRAM Snapshot) */}
                <OledMirrorPanel connected={connected} getBaseUrl={getBaseUrl} />

                {/* Desktop WS2812 RGB LED (Pin 48) HeroUI ColorPicker */}
                <div className="u82 u38">
                  <RgbControlCard
                    onColorChange={(hex) => onTriggerAction(`/do?rgb_color=${encodeURIComponent(hex.replace('#', ''))}`)}
                    onClearOverride={() => onTriggerAction('/do?rgb_clear=1')}
                    onToggleRgb={handleRgbToggle}
                    initialColor={status?.rgbLed?.color || '#38BDF8'}
                    rgbOverride={Boolean(status?.rgbLed?.override)}
                    currentEmotion={status?.emotion}
                    rgbEnabled={status?.rgbLed?.enabled ?? true}
                    showTitle={false}
                    showHex={false}
                  />
                </div>

              </div>



              {/* Telemetry Progress Bars */}
              <div className="u73 u100" style={{ borderTop: '1px solid var(--border-subtle)' }}>
                <div className="flux-progress-row">
                  <span className="flux-progress-val">{vitals.hasLiveHeap ? `${100 - vitals.ramUsedPct}%` : '--'}</span>
                  <div className="flux-progress-track">
                    <div className="flux-progress-fill-purple" style={{ width: vitals.hasLiveHeap ? `${100 - vitals.ramUsedPct}%` : '0%' }} />
                  </div>
                  <span className="flux-progress-label">Free Heap ({vitals.freeKb != null ? `${vitals.freeKb} KB` : '--'})</span>
                </div>

                {vitals.hasPsram ? (
                  <div className="flux-progress-row">
                    <span className="flux-progress-val" style={{ color: '#34d399' }}>{`${100 - vitals.psramPct}%`}</span>
                    <div className="flux-progress-track">
                      <div style={{ background: '#34d399', height: '100%', borderRadius: '4px', width: `${100 - vitals.psramPct}%` }} />
                    </div>
                    <span className="flux-progress-label" style={{ color: '#34d399' }}>Free PSRAM ({vitals.psramFreeKb} KB / {vitals.psramTotalMb}MB)</span>
                  </div>
                ) : null}

                {(() => {
                  const wifiUp = Boolean(connected && status?.wifi?.connected)
                  const wifiPct = wifiUp && status?.wifi?.pct != null ? Math.max(0, Math.min(100, status.wifi.pct)) : null
                  return (
                    <div className="flux-progress-row">
                      <span className="flux-progress-val">{wifiPct != null ? `${wifiPct}%` : '--'}</span>
                      <div className="flux-progress-track">
                        <div className="flux-progress-fill-dark" style={{ width: `${wifiPct ?? 0}%` }} />
                      </div>
                      <span className="flux-progress-label">{wifiUp ? 'Wi-Fi Signal' : 'Wi-Fi Off'}</span>
                    </div>
                  )
                })()}

                <div className="flux-progress-row">
                  <span className="flux-progress-val">{vol}%</span>
                  <div className="flux-progress-track">
                    <div className="flux-progress-fill-lime" style={{ width: `${vol}%` }} />
                  </div>
                  <span className="flux-progress-label">Volume</span>
                </div>
              </div>

            </div>



            {/* ================= COLUMN 2: WAKE WORD, SPEAKER & LIGHTS ================= */}

            <div className="flux-white-card u5">

              <div>

                {/* Header: Wake Word & Audio Sensing */}

                <div className="flux-card-header">

                  <span className="flux-card-title">

                    <Radio size={15} />

                    <span>Wake Word & Sensing</span>

                  </span>

                  <span style={{

                    background: wwEnabled ? 'rgba(52,199,89,0.15)' : 'var(--card-muted)',

                    color: wwEnabled ? '#10B981' : 'var(--text-muted)',

                    border: '1px solid ' + (wwEnabled ? 'rgba(16,185,129,0.28)' : 'var(--border-light)'),

                    fontSize: '10px',

                    fontWeight: 800,

                    padding: '2px 8px',

                    borderRadius: '999px'

                  }}>

                    {wwEnabled ? 'ACTIVE' : 'DISABLED'}

                  </span>

                </div>



                {/* Wake Word Controls Card Panel (UNTITLED UI ROUNDED DROPDOWN) */}

                <div className="u34 u6 u83 u84" style={{ padding: '12px 14px' }}>

                  <div className="u0 u5 u1 u47">

                    <label className="flux-toggle u68">

                      <input

                        type="checkbox"

                        checked={wwEnabled}

                        onChange={(e) => handleWakeWordToggle(e.target.checked)}

                      />

                      <span className="flux-toggle-slider" />

                      <span className="u52 u3 u4">

                        Wake Word ("{currentWakeWordName}")

                      </span>

                    </label>

                  </div>



                  {/* Active Wake Word Model */}
                  <div className="u0 u1 u7 u12">
                    <span className="u18 u13 u2 u16">
                      Model:
                    </span>
                    <div className="u14 u8">
                      {[
                        { id: 2, label: 'Kiwi' },
                        { id: 1, label: 'Hey Kiwi' },
                        { id: 0, label: 'Alexa' }
                      ].map((m) => {
                        const active = wwModel === m.id
                        return (
                          <button
                            key={m.id}
                            type="button"
                            onClick={() => handleWakeWordModelChange(m.id)}
                            style={{
                              fontSize: '11.5px',
                              fontWeight: 700,
                              cursor: 'pointer',
                              padding: '3px 10px',
                              borderRadius: '999px',
                              border: active ? '1px solid #0EA5E9' : '1px solid var(--border-light)',
                              background: active ? 'rgba(14, 165, 233, 0.16)' : 'var(--card-muted)',
                              color: active ? '#0EA5E9' : 'var(--text-muted)',
                              transition: 'all 0.15s ease'
                            }}
>
                            {m.label}
                          </button>
                        )
                      })}
                    </div>
                  </div>



                  <div className="u18 u2 u55" style={{ lineHeight: 1.4 }}>

                    Bina touch kare <strong className="u4">"{currentWakeWordName}"</strong> bol kar Kiwi ko activate karein.

                  </div>

                </div>



                {/* Hardware Sliders: Volume, OLED Brightness & NeoPixel RGB */}
                <div className="u43">
                  {renderHardwareSliders()}
                </div>

                {renderQuickSoundboardStrip()}

              </div>

            </div>



            {/* ================= COLUMN 3: GREETINGS, CHATTER & SKINS ================= */}

            <div className="flux-white-card u5">

              <div>

                <div className="flux-card-header u48">

                  <span className="flux-card-title">

                    <MessageCircle size={15} />

                    <span>Chatter & Greetings</span>

                  </span>

                </div>



                {/* Autonomous Idle Chatter (Boredom) Panel (UNTITLED UI ROUNDED DROPDOWN) */}
                <div className="kv-subcard">
                  <div className="kv-row-between u38">
                    <label className="flux-toggle" style={{ '--toggle-accent': '#A855F7' }}>
                      <input
                        type="checkbox"
                        checked={boredomEnabled}
                        onChange={(e) => handleBoredomToggle(e.target.checked)}
                      />
                      <span className="flux-toggle-slider" />
                      <span className="u11 u3 u4">
                        Autonomous Idle Chatter
                      </span>
                    </label>
                  </div>
                  <div className="u0 u1 u7">
                    <label htmlFor="home-boredom-int" className="u18 u13 u2 u16">
                      Interval:
                    </label>
                    <FluxSelect
                      id="home-boredom-int"
                      value={boredomMins}
                      onChange={(e) => handleBoredomInterval(e.target.value)}
                      options={BOREDOM_INTERVAL_OPTIONS}
                    />
                  </div>
                </div>
              </div>

              {/* GREETINGS TOGGLE PANEL (PROMINENT - MATCHING LEGACY HTML) */}
              {/* GREETINGS & SOUND-REACTIVE FACE PANEL */}
              <div className="kv-subcard">
                <div className="kv-row-between u110">
                  <label className="flux-toggle" style={{ '--toggle-accent': '#10B981' }}>
                    <input
                      type="checkbox"
                      checked={greetingsEnabled}
                      onChange={(e) => handleGreetingsToggle(e.target.checked)}
                    />
                    <span className="flux-toggle-slider" />
                    <span className="u11 u3 u4">
                      Greetings
                    </span>
                  </label>
                  <span style={{
                    fontSize: '10px',
                    fontWeight: 800,
                    padding: '2px 6px',
                    borderRadius: '999px',
                    background: greetingsEnabled ? 'rgba(52,199,89,0.15)' : 'var(--card-muted)',
                    color: greetingsEnabled ? '#15803D' : 'var(--text-muted)'
                  }}>
                    {greetingsEnabled ? 'ACTIVE' : 'OFF'}
                  </span>
                </div>
                <div className="u18 u2 u101 u38">
                  Kiwi bolega Good morning / afternoon / evening / night, har time slot mein ek baar.
                </div>
              </div>



              {/* MEAL & HUNGER PANEL */}
              {renderHungerPanel(true)}

              {/* ROBOT TIMER PANEL */}
              {renderTimerPanel(true)}

              {/* REMINDERS & WATER PANEL */}
              {renderRemindersPanel(true)}

              {/* PUT TO SLEEP / SCHEDULE PANEL */}
              {renderSleepSchedulePanel(true)}

            </div>

          </div>

        </div>
      ) : (
        <div className="mobile-console-layout">
          {/* Hero Greeting: Welcome back, {ownerName} */}

          <div className="mobile-greeting-section u84">

            <h1 className="mobile-greeting-title">

              Welcome<br />back, {ownerName}

            </h1>

          </div>



          {/* Bento 2-Column Grid (Top Left: Vitals, Top Right: Online | Bottom Left: Color, Bottom Right: Suggestions) */}
          <div className="mobile-bento-grid">
            {/* Left Column: Vitals (Top) + Color Picker (Bottom) */}
            <div className="mobile-bento-col">
              {/* Card 1: Live Hardware Telemetry (RAM, Flash & CPU Temp) */}
              <div className="kv-vitals-mob">
                {/* Header */}
                <div className="u0 u1 u5 u8 u30">
                  <span className="u14 u1 u28 u24 u50 u4 u46 u56">
                    <Cpu size={12} color="var(--text-muted)" />
                    <span>Vitals</span>
                  </span>
                  <span className="u113 u50 u69 u10 u22" style={{ background: 'rgba(16, 185, 129, 0.14)', color: '#10B981', border: '1px solid rgba(16, 185, 129, 0.28)', letterSpacing: '0.03em' }}>
                    ESP32-S3
                  </span>
                </div>

                {/* CPU Core Clock & Thermal Pill */}
                <div className="u0 u5 u1 u8 u20 u6 u98" style={{ padding: '5px 8px' }}>
                  <span className="u35 u2 u3 u51">
                    {vitals.cpuMhz != null ? `CPU · ${vitals.cpuMhz} MHz` : 'CPU · --'}
                  </span>
                  <span style={{
                    fontSize: '10.5px',
                    fontWeight: 800,
                    fontVariantNumeric: 'tabular-nums',
                    padding: '1px 6px',
                    borderRadius: '999px',
                    background: vitals.cpuTemp != null ? `${vitals.tempColor}22` : 'var(--card-white)',
                    color: vitals.tempColor
                  }}>
                    {vitals.cpuTemp != null ? `${vitals.cpuTemp}°C` : '--'}
                  </span>
                </div>

                {/* Memory & Storage Meters */}
                <div className="u0 u15 u7">
                  {renderVitalMeters(false)}
                </div>
              </div>

              {/* Card 2: Bottom Left - ESP32-S3 Pin 48 RGB LED Mood Light */}
              <RgbControlCard
                onColorChange={(hex) => onTriggerAction(`/do?rgb_color=${encodeURIComponent(hex.replace('#', ''))}`)}
                onClearOverride={() => onTriggerAction('/do?rgb_clear=1')}
                onToggleRgb={handleRgbToggle}
                initialColor={status?.rgbLed?.color || '#38BDF8'}
                rgbOverride={Boolean(status?.rgbLed?.override)}
                currentEmotion={status?.emotion}
                rgbEnabled={status?.rgbLed?.enabled ?? true}
                showTitle={false}
                showHex={false}
                className="u31 u54" style={{ minHeight: '92px' }}
              />
            </div>

            {/* Right Column: Live OLED Mirror (Top) + Quick Modes (2 items) + Online Link (Bottom) */}
            <div className="mobile-bento-col">
              {/* Card 3: Top Right - Live OLED Mirror */}
              <OledMirrorPanel connected={connected} getBaseUrl={getBaseUrl} bento />

              {/* Card 4: Middle Right - Quick Auto Controls (Greetings & Idle Chatter) */}
              <div className="u25 u6 u94 u0 u15 u33 u74 u95 u30 u54" style={{ padding: '11px 11px' }}>
                {/* Header */}
                <div className="u0 u5 u1" style={{ marginBottom: '2px' }}>
                  <span className="u24 u50 u4 u56 u46">
                    Quick Modes
                  </span>
                  {(() => {
                    const activeCount = [greetingsEnabled, boredomEnabled].filter(Boolean).length
                    return (
                      <span style={{
                        fontSize: '9px',
                        fontWeight: 800,
                        padding: '2px 7px',
                        borderRadius: '999px',
                        background: activeCount> 0 ? 'rgba(16, 185, 129, 0.14)' : 'var(--card-muted)',
                        color: activeCount> 0 ? '#10B981' : 'var(--text-muted)',
                        border: '1px solid ' + (activeCount> 0 ? 'rgba(16, 185, 129, 0.25)' : 'var(--border-light)')
                      }}>
                        {activeCount}/2 ON
                      </span>
                    )
                  })()}
                </div>

                <QuickModeTile
                  title="Greetings"
                  on={greetingsEnabled}
                  onToggle={() => handleGreetingsToggle(!greetingsEnabled)}
                  accent="#10B981"
                  icon={<Sun size={11} color="var(--text-muted)" />}
                  sub={(
                    <div style={{
                      fontSize: '9px',
                      color: greetingsEnabled ? '#10B981' : 'var(--text-muted)',
                      fontWeight: greetingsEnabled ? 700 : 500,
                      marginTop: '1px',
                      whiteSpace: 'nowrap',
                      overflow: 'hidden',
                      textOverflow: 'ellipsis'
                    }}>
                      {greetingsEnabled ? 'Daily active' : 'Off'}
                    </div>
                  )}
                />
                <QuickModeTile
                  title="Idle Chatter"
                  on={boredomEnabled}
                  onToggle={() => handleBoredomToggle(!boredomEnabled)}
                  accent="#A855F7"
                  icon={<MessageCircle size={11} color="var(--text-muted)" />}
                  sub={(
                    <div
                      role="presentation"
                      onClick={(e) => e.stopPropagation()}
                      onKeyDown={(e) => e.stopPropagation()}
                      style={{
                        display: 'inline-block',
                        minWidth: '58px',
                        marginTop: '2px',
                        opacity: boredomEnabled ? 1 : 0.55,
                        transition: 'opacity 0.15s ease'
                      }}
>
                      <FluxSelect
                        micro={true}
                        value={boredomMins}
                        onChange={(e) => handleBoredomInterval(e.target.value)}
                        options={MOBILE_BOREDOM_OPTIONS}
                      />
                    </div>
                  )}
                />
              </div>

              {/* Card 5: Bottom Right - Online / Offline Link Status */}
              <button
                type="button"
                aria-label="Refresh connection telemetry"
                onClick={() => {
                  setLinkRefreshing(true)
                  Promise.resolve(onRefresh?.()).finally(() => {
                    if (linkRefreshingTimerRef.current) clearTimeout(linkRefreshingTimerRef.current)
                    linkRefreshingTimerRef.current = setTimeout(() => {
                      setLinkRefreshing(false)
                      linkRefreshingTimerRef.current = null
                    }, 450)
                  })
                }}
                style={{
                  width: '100%',
                  flex: 1,
                  textAlign: 'left',
                  fontFamily: 'inherit',
                  background: 'var(--card-white)',
                  backgroundImage: connected
                    ? 'radial-gradient(circle at top right, rgba(16, 185, 129, 0.16), transparent 72%)'
                    : 'radial-gradient(circle at top right, rgba(239, 68, 68, 0.18), transparent 72%)',
                  borderRadius: '22px',
                  padding: '12px 12px',
                  color: 'var(--text-dark)',
                  cursor: 'pointer',
                  display: 'flex',
                  flexDirection: 'column',
                  justifyContent: 'space-between',
                  gap: '8px',
                  boxShadow: 'var(--shadow-card)',
                  border: '1px solid ' + (connected ? 'rgba(16, 185, 129, 0.30)' : 'rgba(239, 68, 68, 0.34)'),
                  position: 'relative',
                  overflow: 'hidden',
                  boxSizing: 'border-box',
                  transition: 'all 0.2s cubic-bezier(0.16, 1, 0.3, 1)'
                }}
>
                <div className="u0 u1 u5 u8">
                  <div className="u0 u1 u74 u21">
                    <div style={{
                      width: '26px',
                      height: '26px',
                      borderRadius: '9px',
                      background: connected ? 'rgba(16, 185, 129, 0.15)' : 'rgba(239, 68, 68, 0.15)',
                      border: '1px solid ' + (connected ? 'rgba(16, 185, 129, 0.32)' : 'rgba(239, 68, 68, 0.32)'),
                      display: 'flex',
                      alignItems: 'center',
                      justifyContent: 'center',
                      flexShrink: 0
                    }}>
                      {connected
                        ? <Wifi size={13} color="#10B981" />
                        : <WifiOff size={13} color="#EF4444" />}
                    </div>
                    <div className="u21">
                      <div className="u0 u1 u28">
                        <span style={{
                          width: '6px',
                          height: '6px',
                          borderRadius: '50%',
                          background: connected ? '#10B981' : '#EF4444',
                          boxShadow: connected ? '0 0 8px rgba(16, 185, 129, 0.7)' : '0 0 8px rgba(239, 68, 68, 0.6)',
                          flexShrink: 0
                        }} />
                        <span style={{
                          fontSize: '11.5px',
                          fontWeight: 800,
                          letterSpacing: '0.03em',
                          color: connected ? '#10B981' : '#EF4444'
                        }}>
                          {connected ? 'ONLINE' : 'OFFLINE'}
                        </span>
                      </div>
                    </div>
                  </div>

                  <span className="u14 u1 u33 u42 u20 u6 u2 u16" style={{ width: '22px', height: '22px' }}>
                    <RotateCw size={11} className={linkRefreshing ? 'spin-anim' : ''} />
                  </span>
                </div>

                <div className="u0 u1 u5 u8 u20 u6 u71" style={{ borderRadius: '9px' }}>
                  <span className="u35 u13 u2 u22 u39 u49 u21">
                    {hostName}
                  </span>
                  <span className="u50 u4 u51 u16" style={{ fontSize: '9px' }}>
                    {connected && status?.power?.cpuMhz ? `${status.power.cpuMhz} MHz` : (status?.version || 'v2.0')}
                  </span>
                </div>
              </button>
            </div>
          </div>


          {/* Mobile Meal & Hunger Routine Card */}
          <div className="flux-white-card u85">
            {renderHungerPanel(false)}
          </div>

          {/* Mobile Robot Timer Card */}
          <div className="flux-white-card u85">
            {renderTimerPanel(false)}
          </div>

          {/* Mobile Reminders & Water Card */}
          <div className="flux-white-card u85">
            {renderRemindersPanel(false)}
          </div>

          {/* Voice & Text Prompt Box for Mobile */}
          {(() => {
            const canSend = Boolean(promptText.trim()) && !sendingPrompt
            const quickPrompts = [
              { label: 'Tell a joke', prompt: 'Tell me a short funny joke' },
              { label: 'Fun fact', prompt: 'Tell me one surprising fun fact' },
              { label: 'How are you?', prompt: 'How are you feeling today?' }
            ]
            return (
              <div className="flux-white-card u86 u0 u15 u36">
                <div className="flux-card-header u57">
                  <span className="flux-card-title">
                    <MessageCircle size={15} />
                    <span>Ask Kiwi</span>
                  </span>
                  <div className="u0 u1 u8">
                    {(isListening || sendingPrompt) && (
                      <span
                        style={{
                          fontSize: '9px',
                          fontWeight: 800,
                          letterSpacing: '0.05em',
                          padding: '2px 7px',
                          borderRadius: '999px',
                          color: sendingPrompt ? '#0284C7' : '#059669',
                          background: sendingPrompt ? 'rgba(14, 165, 233, 0.12)' : 'rgba(16, 185, 129, 0.12)',
                          border: `1px solid ${sendingPrompt ? 'rgba(14, 165, 233, 0.28)' : 'rgba(16, 185, 129, 0.28)'}`
                        }}
>
                        {sendingPrompt ? 'SENDING' : 'LISTENING'}
                      </span>
                    )}
                    <button
                      type="button"
                      className="flux-hit-btn"
                      onClick={handleMicToggle}
                      aria-label={isListening ? 'Stop listening' : 'Start voice input'}
                      style={{
                        display: 'inline-flex',
                        alignItems: 'center',
                        gap: '5px',
                        height: '26px',
                        padding: '0 10px',
                        borderRadius: '999px',
                        cursor: 'pointer',
                        fontSize: '10.5px',
                        fontWeight: 700,
                        fontFamily: 'inherit',
                        color: isListening ? '#EF4444' : 'var(--text-dark)',
                        background: isListening ? 'rgba(239, 68, 68, 0.12)' : 'var(--card-muted)',
                        border: `1px solid ${isListening ? 'rgba(239, 68, 68, 0.35)' : 'var(--border-light)'}`,
                        transition: 'all 0.15s ease'
                      }}
>
                      {isListening ? <MicOff size={12} color="#EF4444" /> : <Mic size={12} color="var(--text-muted)" />}
                      <span>{isListening ? 'Stop' : 'Voice'}</span>
                    </button>
                  </div>
                </div>

                <form
                  onSubmit={(e) => { e.preventDefault(); handleSendPrompt(); }}
                  style={{
                    display: 'flex',
                    alignItems: 'center',
                    gap: '8px',
                    padding: '4px 4px 4px 14px',
                    borderRadius: '999px',
                    background: 'var(--card-muted)',
                    border: `1px solid ${isListening ? 'rgba(16, 185, 129, 0.42)' : 'var(--border-light)'}`
                  }}
>
                  <input
                    type="text"
                    aria-label="Ask Kiwi anything"
                    maxLength={500}
                    value={promptText}
                    onChange={(e) => setPromptText(e.target.value)}
                    placeholder={isListening ? 'Listening to you...' : 'Ask Kiwi anything...'}
                    className="u31 u21 u114 u29 u26 u4 u52 u17"
                  />
                  <button
                    type="submit"
                    disabled={!canSend}
                    aria-label="Send prompt"
                    className="kv-round-btn-44"
                    style={{
                      background: canSend
                        ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)'
                        : 'var(--card-white)',
                      color: canSend ? '#FFFFFF' : 'var(--text-muted)',
                      border: canSend ? 'none' : '1px solid var(--border-light)',
                      boxShadow: canSend ? '0 2px 10px rgba(14, 165, 233, 0.28)' : 'none',
                      cursor: canSend ? 'pointer' : 'not-allowed',
                      transition: 'all 0.16s ease'
                    }}
>
                    <Send size={15} />
                  </button>
                </form>

                {renderPersonalityStrip(true)}

                <div className="u0 u12 u8">
                  {quickPrompts.map((chip) => (
                    <button
                      key={chip.label}
                      type="button"
                      className="flux-hit-btn"
                      disabled={sendingPrompt}
                      onClick={() => handleSendPrompt(chip.prompt)}
                      style={{
                        padding: '5px 11px',
                        borderRadius: '999px',
                        background: 'var(--card-subtle)',
                        border: '1px solid var(--border-light)',
                        color: 'var(--text-muted)',
                        fontSize: '11px',
                        fontWeight: 600,
                        fontFamily: 'inherit',
                        cursor: sendingPrompt ? 'default' : 'pointer',
                        opacity: sendingPrompt ? 0.55 : 1,
                        transition: 'background 0.15s ease, color 0.15s ease'
                      }}
>
                      {chip.label}
                    </button>
                  ))}
                </div>

                {renderLastChatCard()}
              </div>
            )
          })()}



          {/* Hardware Sliders: Volume, Brightness & NeoPixel RGB */}
          <div className="flux-white-card u86">
            <div className="flux-card-header u43">
              <span className="flux-card-title">
                <SlidersHorizontal size={15} />
                <span>Hardware Controls</span>
              </span>
              <span style={{
                display: 'inline-flex',
                alignItems: 'center',
                gap: '5px',
                fontSize: '10px',
                fontWeight: 800,
                padding: '2px 8px',
                borderRadius: '999px',
                background: connected ? 'rgba(52, 199, 89, 0.14)' : 'var(--card-muted)',
                color: connected ? '#15803D' : 'var(--text-muted)'
              }}>
                <span style={{
                  width: '6px',
                  height: '6px',
                  borderRadius: '50%',
                  background: connected ? '#22C55E' : 'var(--text-muted)'
                }} />
                <span>{connected ? 'LIVE' : 'OFFLINE'}</span>
              </span>
            </div>

            {renderHardwareSliders()}

            <div className="u87">
              {renderQuickSoundboardStrip()}
            </div>
          </div>



          {/* Sleep Engine & Night Schedule for Mobile (Matches Desktop) */}
          <div className="flux-white-card u86 u0 u15 u36">
            <div className="flux-card-header" style={{ marginBottom: '0' }}>
              <span className="flux-card-title">
                <Moon size={16} color="var(--text-dark)" />
                <span>Sleep &amp; Night Schedule</span>
              </span>
            </div>

            {renderSleepSchedulePanel(false)}

          </div>



        </div>
      )}

    </div>

  )

}

