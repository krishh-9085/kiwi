import React, { useState, useRef, useEffect } from 'react'
import { Cpu, RotateCw, Sun, MessageCircle, Mic, MicOff, Send, SlidersHorizontal, Moon } from '../Icons'
import FluxSelect from '../FluxSelect'
import RgbControlCard from '../RgbControlCard'
import { MOBILE_BOREDOM_OPTIONS, QUICK_PROMPTS } from './homeOptions'
import QuickModeTile from './QuickModeTile'
import OledMirrorPanel from './OledMirrorPanel'
import PersonalityStrip from './PersonalityStrip'
import LastChatCard from './LastChatCard'
import VitalMeters from './VitalMeters'
import HardwareControlsCard from './HardwareControlsCard'
import QuickSoundboardStrip from './QuickSoundboardStrip'
import HungerPanel from './HungerPanel'
import TimerPanel from './TimerPanel'
import RemindersPanel from './RemindersPanel'
import SleepScheduleCard from './SleepScheduleCard'

export default function MobileHome({
  status,
  connected,
  getBaseUrl,
  onTriggerAction,
  onRefresh,
  ownerName,
  hostName,
  vitals,
  controls,
  hungerProps,
  timerProps,
  reminderProps,
  sleepProps
}) {
  const [linkRefreshing, setLinkRefreshing] = useState(false)
  const linkRefreshingTimerRef = useRef(null)

  useEffect(() => () => {
    if (linkRefreshingTimerRef.current) clearTimeout(linkRefreshingTimerRef.current)
  }, [])

  const activeQuickCount = [controls.greetingsEnabled, controls.boredomEnabled].filter(Boolean).length
  const canSend = Boolean(controls.promptText.trim()) && !controls.sendingPrompt

  return (
    <div className="mobile-console-layout">
      <div className="mobile-greeting-section u84">
        <h1 className="mobile-greeting-title">
          Welcome<br />back, {ownerName}
        </h1>
      </div>

      <div className="mobile-bento-grid">
        <div className="mobile-bento-col">
          <div className="kv-vitals-mob" style={{ zIndex: 20 }}>
            <div className="u0 u1 u5 u8 u30">
              <span className="u14 u1 u28 u24 u50 u4 u46 u56">
                <Cpu size={12} color="var(--text-muted)" />
                <span>Vitals</span>
              </span>
              <span className="u113 u50 u69 u10 u22" style={{ background: 'rgba(16, 185, 129, 0.14)', color: '#10B981', border: '1px solid rgba(16, 185, 129, 0.28)', letterSpacing: '0.03em' }}>
                {vitals.cpuMhz != null ? `S3 · ${vitals.cpuMhz}M` : 'ESP32-S3'}
              </span>
            </div>

            <div className="u0 u5 u1 u8 u20 u6 u98" style={{ padding: '4px 6px', gap: '4px', minWidth: 0 }}>
              <button
                type="button"
                aria-label="Refresh connection telemetry"
                title={`${hostName} · Tap to refresh`}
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
                  display: 'inline-flex', alignItems: 'center', gap: '4px', padding: '2px 6px', borderRadius: '999px',
                  border: '1px solid ' + (connected ? 'rgba(16, 185, 129, 0.28)' : 'rgba(239, 68, 68, 0.30)'),
                  background: connected ? 'rgba(16, 185, 129, 0.12)' : 'rgba(239, 68, 68, 0.12)',
                  color: connected ? '#10B981' : '#EF4444',
                  fontSize: '9px', fontWeight: 800, letterSpacing: '0.02em', fontFamily: 'inherit', cursor: 'pointer', flexShrink: 0
                }}
              >
                <span style={{
                  width: '5px', height: '5px', borderRadius: '50%',
                  background: connected ? '#10B981' : '#EF4444',
                  boxShadow: connected ? '0 0 6px rgba(16, 185, 129, 0.7)' : '0 0 6px rgba(239, 68, 68, 0.6)'
                }} />
                <span>{connected ? 'ONLINE' : 'OFFLINE'}</span>
                <RotateCw size={9} className={linkRefreshing ? 'spin-anim' : ''} />
              </button>

              <span style={{
                fontSize: '10px', fontWeight: 800, fontVariantNumeric: 'tabular-nums',
                padding: '2px 6px', borderRadius: '999px',
                background: vitals.cpuTemp != null ? `${vitals.tempColor}22` : 'var(--card-white)',
                color: vitals.tempColor, flexShrink: 0
              }}>
                {vitals.cpuTemp != null ? `${vitals.cpuTemp}°C` : '--'}
              </span>
            </div>

            <div className="u0 u15 u7">
              <VitalMeters vitals={vitals} flashUsedBytes={status?.flash?.used} flashTotalBytes={status?.flash?.total} isDark={false} />
            </div>
          </div>

          <RgbControlCard
            onColorChange={(hex) => onTriggerAction(`/do?rgb_color=${encodeURIComponent(hex.replace('#', ''))}`)}
            onClearOverride={() => onTriggerAction('/do?rgb_clear=1')}
            onToggleRgb={controls.handleRgbToggle}
            initialColor={status?.rgbLed?.color || '#38BDF8'}
            rgbOverride={Boolean(status?.rgbLed?.override)}
            currentEmotion={status?.emotion}
            rgbEnabled={status?.rgbLed?.enabled ?? true}
            showTitle={false}
            showHex={false}
            showPresets={false}
            className="u54"
            style={{ minHeight: '92px' }}
          />
        </div>

        <div className="mobile-bento-col">
          <OledMirrorPanel connected={connected} getBaseUrl={getBaseUrl} bento />

          <div className="u25 u6 u94 u0 u15 u33 u74 u95 u30 u54" style={{ padding: '11px 11px' }}>
            <div className="u0 u5 u1" style={{ marginBottom: '2px' }}>
              <span className="u24 u50 u4 u56 u46">Quick Modes</span>
              <span style={{
                fontSize: '9px', fontWeight: 800, padding: '2px 7px', borderRadius: '999px',
                background: activeQuickCount > 0 ? 'rgba(16, 185, 129, 0.14)' : 'var(--card-muted)',
                color: activeQuickCount > 0 ? '#10B981' : 'var(--text-muted)',
                border: '1px solid ' + (activeQuickCount > 0 ? 'rgba(16, 185, 129, 0.25)' : 'var(--border-light)')
              }}>
                {activeQuickCount}/2 ON
              </span>
            </div>

            <QuickModeTile
              title="Greetings"
              on={controls.greetingsEnabled}
              onToggle={() => controls.handleGreetingsToggle(!controls.greetingsEnabled)}
              accent="#10B981"
              icon={<Sun size={11} color="var(--text-muted)" />}
              sub={(
                <div style={{
                  fontSize: '9px', color: controls.greetingsEnabled ? '#10B981' : 'var(--text-muted)',
                  fontWeight: controls.greetingsEnabled ? 700 : 500, marginTop: '1px',
                  whiteSpace: 'nowrap', overflow: 'hidden', textOverflow: 'ellipsis'
                }}>
                  {controls.greetingsEnabled ? 'Daily active' : 'Off'}
                </div>
              )}
            />

            <QuickModeTile
              title="Idle Chatter"
              on={controls.boredomEnabled}
              onToggle={() => controls.handleBoredomToggle(!controls.boredomEnabled)}
              accent="#A855F7"
              icon={<MessageCircle size={11} color="var(--text-muted)" />}
              sub={(
                <div
                  role="presentation"
                  onClick={(e) => e.stopPropagation()}
                  onKeyDown={(e) => e.stopPropagation()}
                  style={{ display: 'inline-block', minWidth: '58px', marginTop: '2px', opacity: controls.boredomEnabled ? 1 : 0.55, transition: 'opacity 0.15s ease' }}
                >
                  <FluxSelect micro={true} value={controls.boredomMins} onChange={(e) => controls.handleBoredomInterval(e.target.value)} options={MOBILE_BOREDOM_OPTIONS} />
                </div>
              )}
            />
          </div>
        </div>
      </div>

      <div className="flux-white-card u85"><HungerPanel {...hungerProps} compact={false} /></div>
      <div className="flux-white-card u85"><TimerPanel {...timerProps} compact={false} /></div>
      <div className="flux-white-card u85"><RemindersPanel {...reminderProps} compact={false} /></div>

      {/* Ask Kiwi Card */}
      <div className="flux-white-card u86 u0 u15 u36">
        <div className="flux-card-header u57">
          <span className="flux-card-title">
            <MessageCircle size={15} />
            <span>Ask Kiwi</span>
          </span>
          <div className="u0 u1 u8">
            {(controls.isListening || controls.sendingPrompt) && (
              <span style={{
                fontSize: '9px', fontWeight: 800, letterSpacing: '0.05em', padding: '2px 7px', borderRadius: '999px',
                color: controls.sendingPrompt ? '#0284C7' : '#059669',
                background: controls.sendingPrompt ? 'rgba(14, 165, 233, 0.12)' : 'rgba(16, 185, 129, 0.12)',
                border: `1px solid ${controls.sendingPrompt ? 'rgba(14, 165, 233, 0.28)' : 'rgba(16, 185, 129, 0.28)'}`
              }}>
                {controls.sendingPrompt ? 'SENDING' : 'LISTENING'}
              </span>
            )}
            <button
              type="button"
              className="flux-hit-btn"
              onClick={controls.handleMicToggle}
              aria-label={controls.isListening ? 'Stop listening' : 'Start voice input'}
              style={{
                display: 'inline-flex', alignItems: 'center', gap: '5px', height: '26px', padding: '0 10px', borderRadius: '999px',
                cursor: 'pointer', fontSize: '10.5px', fontWeight: 700, fontFamily: 'inherit',
                color: controls.isListening ? '#EF4444' : 'var(--text-dark)',
                background: controls.isListening ? 'rgba(239, 68, 68, 0.12)' : 'var(--card-muted)',
                border: `1px solid ${controls.isListening ? 'rgba(239, 68, 68, 0.35)' : 'var(--border-light)'}`,
                transition: 'all 0.15s ease'
              }}
            >
              {controls.isListening ? <MicOff size={12} color="#EF4444" /> : <Mic size={12} color="var(--text-muted)" />}
              <span>{controls.isListening ? 'Stop' : 'Voice'}</span>
            </button>
          </div>
        </div>

        <form
          onSubmit={(e) => { e.preventDefault(); controls.handleSendPrompt() }}
          style={{
            display: 'flex', alignItems: 'center', gap: '8px', padding: '4px 4px 4px 14px', borderRadius: '999px',
            background: 'var(--card-muted)',
            border: `1px solid ${controls.isListening ? 'rgba(16, 185, 129, 0.42)' : 'var(--border-light)'}`
          }}
        >
          <input
            type="text"
            aria-label="Ask Kiwi anything"
            maxLength={500}
            value={controls.promptText}
            onChange={(e) => controls.setPromptText(e.target.value)}
            placeholder={controls.isListening ? 'Listening to you...' : 'Ask Kiwi anything...'}
            className="u31 u21 u114 u29 u26 u4 u52 u17"
          />
          <button
            type="submit"
            disabled={!canSend}
            aria-label="Send prompt"
            className="kv-round-btn-44"
            style={{
              background: canSend ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)' : 'var(--card-white)',
              color: canSend ? '#FFFFFF' : 'var(--text-muted)',
              border: canSend ? 'none' : '1px solid var(--border-light)',
              boxShadow: canSend ? '0 2px 10px rgba(14, 165, 233, 0.28)' : 'none',
              cursor: canSend ? 'pointer' : 'not-allowed', transition: 'all 0.16s ease'
            }}
          >
            <Send size={15} />
          </button>
        </form>

        <PersonalityStrip currentPersonality={controls.currentPersonality} onSelect={controls.handlePersonalitySelect} compact={true} />

        <div className="u0 u12 u8">
          {QUICK_PROMPTS.map((chip) => (
            <button
              key={chip.label}
              type="button"
              className="flux-hit-btn"
              disabled={controls.sendingPrompt}
              onClick={() => controls.handleSendPrompt(chip.prompt)}
              style={{
                padding: '5px 11px', borderRadius: '999px', background: 'var(--card-subtle)',
                border: '1px solid var(--border-light)', color: 'var(--text-muted)',
                fontSize: '11px', fontWeight: 600, fontFamily: 'inherit',
                cursor: controls.sendingPrompt ? 'default' : 'pointer',
                opacity: controls.sendingPrompt ? 0.55 : 1,
                transition: 'background 0.15s ease, color 0.15s ease'
              }}
            >
              {chip.label}
            </button>
          ))}
        </div>

        <LastChatCard
          question={status?.question}
          answer={status?.answer}
          history={status?.history}
          repeatReady={status?.repeatReady}
          onRepeat={controls.handleRepeatReply}
          onClear={controls.handleClearConversation}
        />
      </div>

      {/* Hardware Controls */}
      <div className="flux-white-card u86">
        <div className="flux-card-header u43">
          <span className="flux-card-title">
            <SlidersHorizontal size={15} />
            <span>Hardware Controls</span>
          </span>
          <span style={{
            display: 'inline-flex', alignItems: 'center', gap: '5px', fontSize: '10px', fontWeight: 800,
            padding: '2px 8px', borderRadius: '999px',
            background: connected ? 'rgba(52, 199, 89, 0.14)' : 'var(--card-muted)',
            color: connected ? '#15803D' : 'var(--text-muted)'
          }}>
            <span style={{ width: '6px', height: '6px', borderRadius: '50%', background: connected ? '#22C55E' : 'var(--text-muted)' }} />
            <span>{connected ? 'LIVE' : 'OFFLINE'}</span>
          </span>
        </div>

        <HardwareControlsCard
          vol={controls.vol}
          bright={controls.bright}
          rgbBright={controls.rgbBright}
          rgbEnabled={status?.rgbLed?.enabled ?? true}
          idleDimEnabled={status?.idleDim ?? false}
          onIdleDimToggle={controls.handleIdleDimToggle}
          onToggleMute={controls.handleToggleMute}
          onSpeakerPreset={controls.handleSpeakerPreset}
          setLastUnmutedVol={controls.setLastUnmutedVol}
          setSliderDraftHold={controls.setSliderDraftHold}
          clearSliderDraftSoon={controls.clearSliderDraftSoon}
          pushSliderValue={controls.pushSliderValue}
          onTriggerAction={onTriggerAction}
        />

        <div className="u87">
          <QuickSoundboardStrip onPlayFx={controls.handleQuickSoundFx} />
        </div>
      </div>

      {/* Sleep & Night Schedule */}
      <div className="flux-white-card u86 u0 u15 u36">
        <div className="flux-card-header" style={{ marginBottom: '0' }}>
          <span className="flux-card-title">
            <Moon size={16} color="var(--text-dark)" />
            <span>Sleep &amp; Night Schedule</span>
          </span>
        </div>
        <SleepScheduleCard {...sleepProps} compact={false} />
      </div>
    </div>
  )
}
