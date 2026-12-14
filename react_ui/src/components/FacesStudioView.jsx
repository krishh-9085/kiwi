import React, { useState, useMemo, useCallback } from 'react'
import { Tooltip } from './Tooltip'
import {
  OLED_FACES,
  SKIN_FACES,
  ALL_42_EMOTIONS,
  ALL_SKINS,
  EMOTION_CATEGORIES
} from '../data/faceData'
import {
  Smile, EyeOff, MessageSquare, Send, StopCircle, Clock, CloudSun,
  Eye, Check, Search, RotateCcw, X, AudioLines
} from './Icons'

const QUICK_BANNERS = ['HELLO KIWI', 'FOCUS MODE', 'COFFEE BREAK', 'GG EZ']
const SOUND_FX_BUTTONS = [
  { id: 'coin', label: 'Coin' },
  { id: 'giggle', label: 'Giggle' },
  { id: 'laser', label: 'Laser' },
  { id: 'fanfare', label: 'Fanfare' },
  { id: 'sparkle', label: 'Sparkle' },
  { id: 'love', label: 'Love' },
  { id: 'kiss', label: 'Kiss' },
  { id: 'surprised', label: 'Surprised' },
  { id: 'violin', label: 'Sad Violin' },
  { id: 'sleepy', label: 'Yawn' },
  { id: 'laugh', label: 'Laugh' },
  { id: 'cry', label: 'Cry' },
  { id: 'chime', label: 'Chime' },
  { id: 'fart', label: 'Cheeky' }
]

const SVG_COLORS = ['#07090E', 'currentColor', 'none', '#000']

function renderSvgTuples(items) {
  if (!Array.isArray(items) || items.length === 0) return null
  return items.map((t, idx) => {
    const kind = t[0]
    if (kind === 'p') {
      const [, d, fill = 1, sw, flags = 0, st = 1] = t
      return (
        <path
          key={idx}
          d={d}
          fill={SVG_COLORS[fill]}
          stroke={sw ? SVG_COLORS[st] : undefined}
          strokeWidth={sw}
          strokeLinecap={(flags & 1) ? 'round' : undefined}
          strokeLinejoin={(flags & 2) ? 'round' : undefined}
        />
      )
    }
    if (kind === 'r') {
      const [, x, y, width, height, rx = 0, fill = 1, sw] = t
      return (
        <rect
          key={idx}
          x={x}
          y={y}
          width={width}
          height={height}
          rx={rx || undefined}
          fill={SVG_COLORS[fill]}
          stroke={sw ? 'currentColor' : undefined}
          strokeWidth={sw}
        />
      )
    }
    if (kind === 'c') {
      const [, cx, cy, r, fill = 1, sw] = t
      return (
        <circle
          key={idx}
          cx={cx}
          cy={cy}
          r={r}
          fill={SVG_COLORS[fill]}
          stroke={sw ? 'currentColor' : undefined}
          strokeWidth={sw}
        />
      )
    }
    if (kind === 'e') {
      const [, cx, cy, rx, ry, fill = 1, sw] = t
      return (
        <ellipse
          key={idx}
          cx={cx}
          cy={cy}
          rx={rx}
          ry={ry}
          fill={SVG_COLORS[fill]}
          stroke={sw ? 'currentColor' : undefined}
          strokeWidth={sw}
        />
      )
    }
    if (kind === 'l') {
      const [, x1, y1, x2, y2, sw, cap] = t
      return (
        <line
          key={idx}
          x1={x1}
          y1={y1}
          x2={x2}
          y2={y2}
          stroke="currentColor"
          strokeWidth={sw}
          strokeLinecap={cap ? 'round' : undefined}
        />
      )
    }
    if (kind === 'g') {
      return <polygon key={idx} points={t[1]} fill="currentColor" />
    }
    return null
  })
}

// Mini OLED Aperture Screen with CRT scanlines & vector glow - Expands to fill outer container
const FaceAperture = React.memo(function FaceAperture({ svgContent, color = '#38BDF8', width = '100%', height = 'auto', active = false, style = {} }) {
  const isNumericWidth = typeof width === 'number'
  const isNumericHeight = typeof height === 'number'
  const svgNodes = useMemo(() => renderSvgTuples(svgContent), [svgContent])

  return (
    <div
      style={{
        width: isNumericWidth ? `${width}px` : width,
        height: isNumericHeight ? `${height}px` : height,
        aspectRatio: !isNumericHeight ? '2 / 1' : undefined,
        background: '#07090E',
        borderRadius: '10px',
        boxShadow: 'inset 0 0 14px rgba(0, 0, 0, 0.95)',
        position: 'relative',
        overflow: 'hidden',
        display: 'flex',
        alignItems: 'center',
        justifyContent: 'center',
        color,
        flexShrink: 0,
        boxSizing: 'border-box',
        padding: '2px',
        ...style
      }}
>
      {/* Scanline CRT overlay */}
      <div
        className="u75 u93" style={{ inset: 0, background: 'repeating-linear-gradient(0deg, rgba(255, 255, 255, 0.035) 0px 1px, transparent 1px 3px)', zIndex: 2 }}
      />
      {svgNodes ? (
        <svg
          viewBox="0 0 64 32"
          fill="none"
          xmlns="http://www.w3.org/2000/svg"
          aria-hidden="true"
          preserveAspectRatio="xMidYMid meet"
          style={{
            width: '100%',
            height: '100%',
            display: 'block',
            color: 'inherit',
            filter: active ? 'drop-shadow(0 0 3.5px currentColor)' : 'none'
          }}
>
          {svgNodes}
        </svg>
      ) : null}
    </div>
  )
})

const PresetTile = React.memo(function PresetTile({
  item,
  label,
  sub,
  isActive,
  svgMarkup,
  onSelect,
  showCheck = false,
  compact = false
}) {
  return (
    <button
      type="button"
      onClick={() => onSelect(item)}
      className={`flux-preset-tile${isActive ? ' is-active' : ''}`}
      style={{
        padding: compact ? '6px 6px 8px' : '8px 8px 10px',
        borderRadius: compact ? '14px' : '16px',
        background: isActive ? 'rgba(14, 165, 233, 0.12)' : 'var(--card-subtle)',
        border: isActive ? '1.5px solid #0EA5E9' : '1px solid var(--border-light)',
        boxShadow: isActive ? '0 0 14px rgba(14, 165, 233, 0.22)' : 'none',
        display: 'flex',
        flexDirection: 'column',
        alignItems: 'center',
        gap: compact ? '6px' : '7px',
        cursor: 'pointer',
        transition: 'transform 0.15s, box-shadow 0.15s, border-color 0.15s, background 0.15s',
        userSelect: 'none',
        width: '100%',
        minWidth: 0,
        boxSizing: 'border-box',
        fontFamily: 'inherit'
      }}
>
      <FaceAperture
        svgContent={svgMarkup}
        color={isActive ? '#00E5FF' : '#38BDF8'}
        active={isActive}
        width="100%"
      />
      <div className="u77 u30 u21">
        <div
          style={{
            fontSize: compact ? '11px' : '12px',
            fontWeight: 700,
            color: isActive ? 'var(--text-dark)' : 'var(--text-muted)',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'center',
            gap: '4px',
            minWidth: 0
          }}
>
          <span className="u39 u49 u22">
            {label}
          </span>
          {isActive && (
            showCheck
              ? <Check size={11} className="u16" style={{ color: '#38BDF8' }} />
              : (
                <span
                  className="u92 u16" style={{ width: '6px', height: '6px', background: '#38BDF8' }}
                />
              )
          )}
        </div>
        {sub && (
          <div
            className="u35 u2 u22 u39 u49" style={{ opacity: 0.78, marginTop: '1px' }}
>
            {sub}
          </div>
        )}
      </div>
    </button>
  )
})

export default function FacesStudioView({
  status,
  activeScreen: controlledScreen,
  onSetActiveScreen,
  onTriggerAction,
  onToast
}) {
  const [bannerText, setBannerText] = useState('')
  const [searchQuery, setSearchQuery] = useState('')
  const [selectedCategory, setSelectedCategory] = useState('All')
  const [internalScreen, setInternalScreen] = useState(null)

  const activeScreen = controlledScreen !== undefined ? controlledScreen : internalScreen
  const setActiveScreen = useCallback((val) => {
    setInternalScreen(val)
    onSetActiveScreen?.(val)
  }, [onSetActiveScreen])

  const currentEmotion = status?.emotion || 'idle'
  const currentSkin = status?.skin || 'kiwi'
  const showMouth = status?.mouth ?? true
  const reducedMotion = status?.reducedMotion ?? false
  const activeSkinObj = useMemo(
    () => ALL_SKINS.find((s) => s.id.toLowerCase() === currentSkin.toLowerCase()),
    [currentSkin]
  )

  const notifyAction = useCallback((res, okMsg) => {
    if (!res || res.ok === false) {
      onToast('Device offline — command did not reach Kiwi.')
      return false
    }
    onToast(okMsg)
    return true
  }, [onToast])

  const sendBannerText = useCallback(async (rawText) => {
    const txt = rawText.trim()
    if (!txt) return
    setBannerText(txt)
    const res = await onTriggerAction('/do', { banner: txt })
    if (notifyAction(res, `Scrolling "${txt}" on OLED display`)) {
      setActiveScreen(null)
    }
  }, [onTriggerAction, notifyAction, setActiveScreen])

  const handleSendBanner = async (e) => {
    e.preventDefault()
    await sendBannerText(bannerText)
  }

  const handleStopBanner = async () => {
    const res = await onTriggerAction('/do?stopbanner=1')
    if (notifyAction(res, 'OLED banner stopped.')) {
      setActiveScreen(null)
    }
  }

  const handleToggleMouth = async () => {
    const nextVal = showMouth ? '0' : '1'
    const res = await onTriggerAction(`/do?mouth=${nextVal}`)
    notifyAction(res, showMouth ? 'Mouth hidden (speaking only)' : 'Mouth & Lips visible on OLED')
  }

  const handleToggleReducedMotion = async () => {
    const nextVal = reducedMotion ? '0' : '1'
    const res = await onTriggerAction(`/do?reduced_motion=${nextVal}`)
    notifyAction(
      res,
      reducedMotion
        ? 'Full lively idle motion restored'
        : 'Reduced Motion enabled (no sigh/yawn/head tilt)'
    )
  }

  const handleScreenToggle = async (mode, label, toastMsg) => {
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
  }

  const handleRestoreNormal = async () => {
    const res = await onTriggerAction('/do?e=idle&s=1')
    if (notifyAction(res, 'Restored normal Kiwi face!')) {
      setActiveScreen(null)
    }
  }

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

  const categoryCounts = useMemo(() => {
    const counts = { All: ALL_42_EMOTIONS.length }
    for (const emo of ALL_42_EMOTIONS) {
      counts[emo.category] = (counts[emo.category] || 0) + 1
    }
    return counts
  }, [])

  const filteredEmotions = useMemo(() => {
    const q = searchQuery.trim().toLowerCase()
    return ALL_42_EMOTIONS.filter((emo) => {
      const catOk = selectedCategory === 'All' || emo.category === selectedCategory
      if (!catOk) return false
      if (!q) return true
      return (
        emo.title.toLowerCase().includes(q) ||
        emo.desc.toLowerCase().includes(q) ||
        emo.id.toLowerCase().includes(q)
      )
    })
  }, [searchQuery, selectedCategory])

  const canSendBanner = Boolean(bannerText.trim())

  return (
    <div className="u0 u15 u89">
      {/* Title & Display Overlay Modes */}
      <div className="flux-title-section u0 u5 u1 u12 u36">
        <div>
          <h1 className="flux-main-title">Face &amp; Emotion Studio</h1>
        </div>

        <div
          className="flux-title-actions u63 u7 u30"
          style={{ gridTemplateColumns: '1fr 1fr auto', maxWidth: '460px' }}
>
          <Tooltip title={activeScreen === 'clock' ? 'Hide Clock (Restore Normal Face)' : 'Show Live Clock on Kiwi'}>
            <button
              type="button"
              onClick={() => handleScreenToggle('clock', 'Clock', 'Showing Live Clock on Kiwi screen')}
              className="flux-btn"
              style={{
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'center',
                gap: '7px',
                padding: '9px 12px',
                fontSize: '12.5px',
                fontWeight: 700,
                background: activeScreen === 'clock'
                  ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)'
                  : 'var(--card-muted)',
                color: activeScreen === 'clock' ? '#FFFFFF' : 'var(--text-dark)',
                border: activeScreen === 'clock' ? '1px solid #38BDF8' : '1px solid var(--border-light)',
                boxShadow: activeScreen === 'clock' ? '0 4px 14px rgba(14, 165, 233, 0.36)' : 'none',
                transition: 'all 0.15s ease'
              }}
>
              {activeScreen === 'clock' ? <EyeOff size={14} color="#FFFFFF" /> : <Clock size={14} color="var(--text-muted)" />}
              <span>{activeScreen === 'clock' ? 'Hide Clock' : 'Clock'}</span>
            </button>
          </Tooltip>

          <Tooltip title={activeScreen === 'weather' ? 'Hide Weather (Restore Normal Face)' : 'Show Weather Forecast'}>
            <button
              type="button"
              onClick={() => handleScreenToggle('weather', 'Weather', 'Showing Weather Forecast on Kiwi screen')}
              className="flux-btn"
              style={{
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'center',
                gap: '7px',
                padding: '9px 12px',
                fontSize: '12.5px',
                fontWeight: 700,
                background: activeScreen === 'weather'
                  ? 'linear-gradient(135deg, #F59E0B 0%, #D97706 100%)'
                  : 'var(--card-muted)',
                color: activeScreen === 'weather' ? '#FFFFFF' : 'var(--text-dark)',
                border: activeScreen === 'weather' ? '1px solid #FBBF24' : '1px solid var(--border-light)',
                boxShadow: activeScreen === 'weather' ? '0 4px 14px rgba(245, 158, 11, 0.34)' : 'none',
                transition: 'all 0.15s ease'
              }}
>
              {activeScreen === 'weather' ? <EyeOff size={14} color="#FFFFFF" /> : <CloudSun size={14} color="var(--text-muted)" />}
              <span>{activeScreen === 'weather' ? 'Hide Weather' : 'Weather'}</span>
            </button>
          </Tooltip>

          <Tooltip title="Restore Normal Kiwi Face">
            <button
              type="button"
              onClick={handleRestoreNormal}
              aria-label="Restore normal face"
              className="flux-btn u0 u1 u33 u28 u11 u3"
              style={{ padding: '9px 12px', background: 'var(--card-muted)', color: 'var(--text-muted)', border: '1px solid var(--border-light)' }}
>
              <RotateCcw size={13} />
              <span>Reset</span>
            </button>
          </Tooltip>
        </div>
      </div>

      {/* OLED Marquee Banner Generator Card */}
      <div className="flux-white-card u0 u15 u36">
        <div className="flux-card-header u57">
          <span className="flux-card-title">
            <MessageSquare size={15} />
            <span>OLED Marquee Banner</span>
          </span>
          <span
            className="u35 u50 u46 u72 u126 u90 u66 u10"
>
            128×64 OLED
          </span>
        </div>

        <form
          onSubmit={handleSendBanner}
          className="u0 u1 u8 u10 u20 u6" style={{ padding: '4px 4px 4px 14px' }}
>
          <input
            type="text"
            aria-label="OLED banner text"
            maxLength={120}
            value={bannerText}
            onChange={(e) => setBannerText(e.target.value)}
            placeholder="Enter banner text..."
            className="u31 u21 u114 u29 u26 u4 u52 u17"
          />
          <Tooltip title="Stop scrolling OLED banner">
            <button
              type="button"
              onClick={handleStopBanner}
              aria-label="Stop banner"
              className="u44 u92 u0 u1 u33 u16 u9 u25 u2 u6" style={{ width: '44px', height: '44px', transition: 'color 0.15s ease, border-color 0.15s ease' }}
>
              <StopCircle size={15} />
            </button>
          </Tooltip>
          <button
            type="submit"
            disabled={!canSendBanner}
            aria-label="Scroll banner"
            style={{
              height: '44px',
              padding: '0 14px',
              borderRadius: '999px',
              display: 'inline-flex',
              alignItems: 'center',
              justifyContent: 'center',
              gap: '6px',
              flexShrink: 0,
              fontSize: '12px',
              fontWeight: 700,
              fontFamily: 'inherit',
              cursor: canSendBanner ? 'pointer' : 'not-allowed',
              background: canSendBanner
                ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)'
                : 'var(--card-white)',
              color: canSendBanner ? '#FFFFFF' : 'var(--text-muted)',
              border: canSendBanner ? '1px solid rgba(56, 189, 248, 0.45)' : '1px solid var(--border-light)',
              boxShadow: canSendBanner ? '0 2px 10px rgba(14, 165, 233, 0.28)' : 'none',
              transition: 'all 0.15s ease'
            }}
>
            <Send size={13} />
            <span>Scroll</span>
          </button>
        </form>

        <div className="flux-chip-row">
          {QUICK_BANNERS.map((txt) => (
            <button
              key={txt}
              type="button"
              className="flux-hit-btn u80 u10 u24 u13 u17 u9 u22 u16"
              onClick={() => sendBannerText(txt)}
              style={{ background: 'var(--card-subtle)', border: '1px solid var(--border-light)', color: 'var(--text-muted)' }}
>
              {txt}
            </button>
          ))}
        </div>
      </div>

      {/* Soundboard FX Card */}
      <div className="flux-white-card u0 u15 u45" style={{ padding: '12px 16px' }}>
        <div className="flux-card-header u57">
          <span className="flux-card-title">
            <AudioLines size={15} />
            <span>Soundboard FX</span>
          </span>
          <span className="u19 u3 u2">
            Synced face + buzzer
          </span>
        </div>
        <div className="flux-chip-row">
          {SOUND_FX_BUTTONS.map((fx) => (
            <button
              key={fx.id}
              type="button"
              className="flux-hit-btn u78 u10 u23 u3 u17 u9 u22 u16"
              onClick={() => handleTriggerSoundFx(fx)}
              style={{ background: 'var(--card-subtle)', border: '1px solid var(--border-light)', color: 'var(--text-dark)' }}
>
              {fx.label}
            </button>
          ))}
        </div>
      </div>

      {/* Eye Skins Card (Responsive grid: 2-col phone, 3-col tablet, 6-up desktop) */}
      <div className="flux-white-card u0 u15 u53">
        <div
          className="flux-card-header u57 u12 u1"
          style={{ gap: '8px 12px' }}
>
          <div className="u14 u1 u7 u16">
            <span className="flux-card-title u22">
              <Eye size={15} />
              <span>Eye Skins</span>
            </span>
            <span
              className="u19 u3 u72 u126 u90 u66 u10 u22"
>
              {activeSkinObj?.label || currentSkin}
            </span>
          </div>

          <div className="u0 u1 u7 u12">
            <div
              className="u14 u1 u7 u127 u10 u34 u6 u16"
>
              <span className="u18 u3 u2">
                Mouth
              </span>
              <Tooltip title={showMouth ? 'Disable OLED animated mouth' : 'Enable OLED animated mouth'}>
                <label className="flux-toggle flux-toggle-sm u58 u128 u129 u9" style={{ '--toggle-accent': '#06B6D4' }}>
                  <input
                    type="checkbox"
                    checked={Boolean(showMouth)}
                    onChange={handleToggleMouth}
                  />
                  <span className="flux-toggle-slider" />
                  <span className="flux-sr-only">Toggle animated OLED mouth</span>
                </label>
              </Tooltip>
            </div>

            <div
              className="u14 u1 u7 u127 u10 u34 u6 u16"
>
              <span className="u18 u3 u2">
                Reduced Motion
              </span>
              <Tooltip title={reducedMotion ? 'Restore sigh, yawn, head tilt & normal blinks' : 'Disable sigh, yawn, head tilt & lower blink rate'}>
                <label className="flux-toggle flux-toggle-sm u58 u128 u129 u9" style={{ '--toggle-accent': '#8B5CF6' }}>
                  <input
                    type="checkbox"
                    checked={Boolean(reducedMotion)}
                    onChange={handleToggleReducedMotion}
                  />
                  <span className="flux-toggle-slider" />
                  <span className="flux-sr-only">Toggle reduced idle motion</span>
                </label>
              </Tooltip>
            </div>
          </div>
        </div>

        <div className="flux-skin-strip">
          {ALL_SKINS.map((s) => (
            <PresetTile
              key={s.id}
              item={s}
              label={s.label}
              sub={s.sub}
              isActive={currentSkin.toLowerCase() === s.id.toLowerCase()}
              svgMarkup={SKIN_FACES[s.id] || ''}
              onSelect={handleSwitchSkin}
              showCheck
            />
          ))}
        </div>
      </div>

      {/* Full 42 Expressions Matrix with Category Filters + Search */}
      <div className="flux-white-card u0 u15 u36">
        <div
          className="u0 u5 u1 u12 u45"
>
          <div className="u0 u1 u7">
            <span className="flux-card-title">
              <Smile size={15} />
              <span>Expressions</span>
            </span>
            <span
              className="u19 u50 u2 u34 u6 u69 u10"
>
              {filteredEmotions.length}
            </span>
          </div>

          <div
            className="u0 u1 u8 u20 u10 u78 u6 u121" style={{ maxWidth: '240px' }}
>
            <Search size={13} className="u2 u16" />
            <input
              type="text"
              aria-label="Filter face presets"
              maxLength={40}
              value={searchQuery}
              onChange={(e) => setSearchQuery(e.target.value)}
              placeholder="Filter presets..."
              className="u26 u29 u44 u4 u11 u17 u31 u21" style={{ lineHeight: 1.3 }}
            />
            {searchQuery && (
              <button
                type="button"
                className="flux-hit-btn u44 u9 u0 u1"
                onClick={() => setSearchQuery('')}
                aria-label="Clear search"
                style={{ border: 'none', background: 'transparent', color: 'var(--text-muted)' }}
>
                <X size={13} />
              </button>
            )}
          </div>
        </div>

        {/* Category Filter Tabs */}
        <div className="flux-chip-row">
          {EMOTION_CATEGORIES.map((cat) => {
            const activeCat = selectedCategory === cat
            return (
              <button
                key={cat}
                type="button"
                className="flux-hit-btn"
                onClick={() => setSelectedCategory(cat)}
                style={{
                  padding: '5px 12px',
                  borderRadius: '999px',
                  fontSize: '11px',
                  fontWeight: activeCat ? 700 : 600,
                  fontFamily: 'inherit',
                  whiteSpace: 'nowrap',
                  flexShrink: 0,
                  cursor: 'pointer',
                  background: activeCat ? 'rgba(14, 165, 233, 0.12)' : 'var(--card-subtle)',
                  color: activeCat ? '#0284C7' : 'var(--text-muted)',
                  border: activeCat ? '1px solid rgba(14, 165, 233, 0.38)' : '1px solid var(--border-light)',
                  transition: 'all 0.14s ease'
                }}
>
                {cat} ({categoryCounts[cat] || 0})
              </button>
            )
          })}
        </div>

        {/* Emotion Cards Grid */}
        <div className="flux-emotion-grid">
          {filteredEmotions.map((emo) => (
            <PresetTile
              key={`${emo.catId}-${emo.id}-${emo.key}`}
              item={emo}
              label={emo.title}
              isActive={currentEmotion.toLowerCase() === emo.id.toLowerCase()}
              svgMarkup={OLED_FACES[emo.key] || OLED_FACES[emo.id] || ''}
              onSelect={handleTriggerEmotion}
              compact
            />
          ))}
        </div>

        {filteredEmotions.length === 0 && (
          <div className="u77 u2 u27 u0 u15 u1 u7" style={{ padding: '28px 12px' }}>
            <span>No emotions matching "{searchQuery}".</span>
            <button
              type="button"
              onClick={() => {
                setSearchQuery('')
                setSelectedCategory('All')
              }}
              className="flux-btn u23 u78"
              style={{ background: 'var(--card-muted)', border: '1px solid var(--border-light)', color: 'var(--text-dark)' }}
>
              Reset filters
            </button>
          </div>
        )}
      </div>
    </div>
  )
}
