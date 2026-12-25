import React from 'react'
import { Activity, Cpu, Mic, MicOff, Send, Radio, MessageCircle } from '../Icons'
import FluxSelect from '../FluxSelect'
import RgbControlCard from '../RgbControlCard'
import { BOREDOM_INTERVAL_OPTIONS } from './homeOptions'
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

export default function DesktopHome({
  status,
  connected,
  getBaseUrl,
  onTriggerAction,
  vitals,
  statusBadge,
  controls,
  hungerProps,
  timerProps,
  reminderProps,
  sleepProps
}) {
  const wifiUp = Boolean(connected && status?.wifi?.connected)
  const wifiPct = wifiUp && status?.wifi?.pct != null ? Math.max(0, Math.min(100, status.wifi.pct)) : null

  return (
    <div className="desktop-console-layout">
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
                background: controls.isSleeping ? '#8E8E93' : 'var(--accent-lime)',
                color: '#16181D', fontSize: '11px', fontWeight: 800, padding: '2px 8px', borderRadius: '999px'
              }}>
                {statusBadge}
              </span>
            </div>

            <div className="kv-vitals-desk">
              <div className="u0 u1 u5 u30">
                <span className="u14 u1 u8 u11 u3 u46 u56" style={{ opacity: 0.9 }}>
                  <Cpu size={13} color="rgba(255, 255, 255, 0.72)" />
                  <span>Vitals</span>
                </span>
                <span style={{
                  fontSize: '9px', fontWeight: 800,
                  background: vitals.hasPsram ? 'rgba(52, 211, 153, 0.18)' : 'rgba(255, 255, 255, 0.18)',
                  color: vitals.hasPsram ? '#34D399' : '#FFFFFF',
                  border: vitals.hasPsram ? '1px solid rgba(52, 211, 153, 0.4)' : 'none',
                  padding: '2px 8px', borderRadius: '999px', letterSpacing: '0.04em', whiteSpace: 'nowrap'
                }}>
                  {vitals.cpuMhz != null
                    ? (vitals.hasPsram ? `ESP32-S3 · ${vitals.cpuMhz} MHz · +${vitals.psramTotalMb}MB` : `ESP32-S3 · ${vitals.cpuMhz} MHz`)
                    : 'ESP32-S3 · OFFLINE'}
                </span>
              </div>

              <div style={{ display: 'flex', flexDirection: 'column', gap: '10px', marginTop: '12px' }}>
                <div style={{
                  display: 'flex', alignItems: 'center', justifyContent: 'space-between',
                  padding: '8px 12px', borderRadius: '12px',
                  background: 'rgba(255, 255, 255, 0.05)', border: '1px solid rgba(255, 255, 255, 0.06)'
                }}>
                  <span className="u18 u13 u37" style={{ opacity: 0.8 }}>CPU Core Temp</span>
                  <span style={{ fontSize: '16px', fontWeight: 800, letterSpacing: '-0.02em', color: vitals.tempColor, fontVariantNumeric: 'tabular-nums' }}>
                    {vitals.cpuTemp != null ? <>{vitals.cpuTemp}°<span className="u52 u13 u111">C</span></> : '--'}
                  </span>
                </div>
                <VitalMeters vitals={vitals} flashUsedBytes={status?.flash?.used} flashTotalBytes={status?.flash?.total} isDark={true} />
              </div>
            </div>

            <PersonalityStrip currentPersonality={controls.currentPersonality} onSelect={controls.handlePersonalitySelect} compact={false} />

            <form onSubmit={(e) => { e.preventDefault(); controls.handleSendPrompt() }} className="u0 u1 u7 u43">
              <input
                type="text"
                aria-label="Ask Kiwi anything"
                maxLength={500}
                value={controls.promptText}
                onChange={(e) => controls.setPromptText(e.target.value)}
                placeholder={controls.isListening ? 'Listening...' : 'Ask Kiwi anything...'}
                style={{
                  flex: 1, minWidth: 0, height: '44px', boxSizing: 'border-box', padding: '0 16px',
                  borderRadius: '999px', background: 'var(--card-muted)',
                  border: `1px solid ${controls.isListening ? 'rgba(16, 185, 129, 0.5)' : 'var(--border-light)'}`,
                  color: 'var(--text-dark)', fontSize: '13px'
                }}
              />
              <button
                type="button"
                onClick={controls.handleMicToggle}
                aria-label={controls.isListening ? 'Stop voice listening' : 'Start voice listening'}
                title={controls.isListening ? 'Stop listening' : 'Tap to speak'}
                className="kv-round-btn-44"
                style={{
                  cursor: 'pointer',
                  background: controls.isListening ? 'rgba(239, 68, 68, 0.14)' : 'var(--card-muted)',
                  border: `1px solid ${controls.isListening ? 'rgba(239, 68, 68, 0.45)' : 'var(--border-light)'}`,
                  color: controls.isListening ? '#EF4444' : '#0EA5E9',
                  boxShadow: controls.isListening ? '0 0 12px rgba(239, 68, 68, 0.28)' : 'none',
                  transition: 'all 0.16s ease'
                }}
              >
                {controls.isListening ? <MicOff size={15} /> : <Mic size={15} />}
              </button>
              <button type="submit" disabled={controls.sendingPrompt || !controls.promptText.trim()} className="flux-btn kv-round-btn-44" aria-label="Send prompt">
                <Send size={14} />
              </button>
            </form>

            <LastChatCard
              question={status?.question}
              answer={status?.answer}
              history={status?.history}
              onClear={controls.handleClearConversation}
              extraStyle={{ marginBottom: '12px' }}
            />

            <OledMirrorPanel connected={connected} getBaseUrl={getBaseUrl} />

            <div className="u82 u38">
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
              />
            </div>
          </div>

          <div className="u73 u100" style={{ borderTop: '1px solid var(--border-subtle)' }}>
            <div className="flux-progress-row">
              <span className="flux-progress-val">{vitals.hasLiveHeap ? `${100 - vitals.ramUsedPct}%` : '--'}</span>
              <div className="flux-progress-track">
                <div className="flux-progress-fill-purple" style={{ width: vitals.hasLiveHeap ? `${100 - vitals.ramUsedPct}%` : '0%' }} />
              </div>
              <span className="flux-progress-label">Free Heap ({vitals.freeKb != null ? `${vitals.freeKb} KB` : '--'})</span>
            </div>

            {vitals.hasPsram && (
              <div className="flux-progress-row">
                <span className="flux-progress-val" style={{ color: '#34d399' }}>{`${100 - vitals.psramPct}%`}</span>
                <div className="flux-progress-track">
                  <div style={{ background: '#34d399', height: '100%', borderRadius: '4px', width: `${100 - vitals.psramPct}%` }} />
                </div>
                <span className="flux-progress-label" style={{ color: '#34d399' }}>Free PSRAM ({vitals.psramFreeKb} KB / {vitals.psramTotalMb}MB)</span>
              </div>
            )}

            <div className="flux-progress-row">
              <span className="flux-progress-val">{wifiPct != null ? `${wifiPct}%` : '--'}</span>
              <div className="flux-progress-track">
                <div className="flux-progress-fill-dark" style={{ width: `${wifiPct ?? 0}%` }} />
              </div>
              <span className="flux-progress-label">{wifiUp ? 'Wi-Fi Signal' : 'Wi-Fi Off'}</span>
            </div>

            <div className="flux-progress-row">
              <span className="flux-progress-val">{controls.vol}%</span>
              <div className="flux-progress-track">
                <div className="flux-progress-fill-lime" style={{ width: `${controls.vol}%` }} />
              </div>
              <span className="flux-progress-label">Volume</span>
            </div>
          </div>
        </div>

        {/* ================= COLUMN 2: WAKE WORD, SPEAKER & LIGHTS ================= */}
        <div className="flux-white-card u5">
          <div>
            <div className="flux-card-header">
              <span className="flux-card-title">
                <Radio size={15} />
                <span>Wake Word &amp; Sensing</span>
              </span>
              <span style={{
                background: controls.wwEnabled ? 'rgba(52,199,89,0.15)' : 'var(--card-muted)',
                color: controls.wwEnabled ? '#10B981' : 'var(--text-muted)',
                border: '1px solid ' + (controls.wwEnabled ? 'rgba(16,185,129,0.28)' : 'var(--border-light)'),
                fontSize: '10px', fontWeight: 800, padding: '2px 8px', borderRadius: '999px'
              }}>
                {controls.wwEnabled ? 'ACTIVE' : 'DISABLED'}
              </span>
            </div>

            <div className="u34 u6 u83 u84" style={{ padding: '12px 14px' }}>
              <div className="u0 u5 u1 u47">
                <label className="flux-toggle u68">
                  <input type="checkbox" checked={controls.wwEnabled} onChange={(e) => controls.handleWakeWordToggle(e.target.checked)} />
                  <span className="flux-toggle-slider" />
                  <span className="u52 u3 u4">Wake Word (&quot;{controls.currentWakeWordName}&quot;)</span>
                </label>
              </div>

              <div className="u0 u1 u7 u12">
                <span className="u18 u13 u2 u16">Model:</span>
                <div className="u14 u8">
                  {[{ id: 2, label: 'Kiwi' }, { id: 1, label: 'Hey Kiwi' }, { id: 3, label: 'Hey Kiwi 2.0' }, { id: 0, label: 'Alexa' }].map((m) => {
                    const active = controls.wwModel === m.id
                    return (
                      <button
                        key={m.id}
                        type="button"
                        onClick={() => controls.handleWakeWordModelChange(m.id)}
                        style={{
                          fontSize: '11.5px', fontWeight: 700, cursor: 'pointer', padding: '3px 10px', borderRadius: '999px',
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
                Bina touch kare <strong className="u4">&quot;{controls.currentWakeWordName}&quot;</strong> bol kar Kiwi ko activate karein.
              </div>
            </div>

            <div className="u43">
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
            </div>

            <QuickSoundboardStrip onPlayFx={controls.handleQuickSoundFx} />
          </div>
        </div>

        {/* ================= COLUMN 3: GREETINGS, CHATTER & SKINS ================= */}
        <div className="flux-white-card u5">
          <div>
            <div className="flux-card-header u48">
              <span className="flux-card-title">
                <MessageCircle size={15} />
                <span>Chatter &amp; Greetings</span>
              </span>
            </div>

            <div className="kv-subcard">
              <div className="kv-row-between u38">
                <label className="flux-toggle" style={{ '--toggle-accent': '#A855F7' }}>
                  <input type="checkbox" checked={controls.boredomEnabled} onChange={(e) => controls.handleBoredomToggle(e.target.checked)} />
                  <span className="flux-toggle-slider" />
                  <span className="u11 u3 u4">Autonomous Idle Chatter</span>
                </label>
              </div>
              <div className="u0 u1 u7">
                <label htmlFor="home-boredom-int" className="u18 u13 u2 u16">Interval:</label>
                <FluxSelect id="home-boredom-int" value={controls.boredomMins} onChange={(e) => controls.handleBoredomInterval(e.target.value)} options={BOREDOM_INTERVAL_OPTIONS} />
              </div>
            </div>
          </div>

          <div className="kv-subcard">
            <div className="kv-row-between u110">
              <label className="flux-toggle" style={{ '--toggle-accent': '#10B981' }}>
                <input type="checkbox" checked={controls.greetingsEnabled} onChange={(e) => controls.handleGreetingsToggle(e.target.checked)} />
                <span className="flux-toggle-slider" />
                <span className="u11 u3 u4">Greetings</span>
              </label>
              <span style={{
                fontSize: '10px', fontWeight: 800, padding: '2px 6px', borderRadius: '999px',
                background: controls.greetingsEnabled ? 'rgba(52,199,89,0.15)' : 'var(--card-muted)',
                color: controls.greetingsEnabled ? '#15803D' : 'var(--text-muted)'
              }}>
                {controls.greetingsEnabled ? 'ACTIVE' : 'OFF'}
              </span>
            </div>
            <div className="u18 u2 u101 u38">
              Kiwi bolega Good morning / afternoon / evening / night, har time slot mein ek baar.
            </div>
          </div>

          <div className="kv-subcard">
            <div className="kv-row-between u110">
              <label className="flux-toggle" style={{ '--toggle-accent': '#DC2626' }}>
                <input type="checkbox" checked={controls.festivalEnabled} onChange={(e) => controls.handleFestivalToggle(e.target.checked)} />
                <span className="flux-toggle-slider" />
                <span className="u11 u3 u4">Festival Cameos</span>
              </label>
              <span style={{
                fontSize: '10px', fontWeight: 800, padding: '2px 6px', borderRadius: '999px',
                background: status?.festival?.today ? 'rgba(220,38,38,0.15)' : 'var(--card-muted)',
                color: status?.festival?.today ? '#DC2626' : 'var(--text-muted)'
              }}>
                {status?.festival?.today ? `Today: ${status.festival.today}` : 'No festival today'}
              </span>
            </div>
            <div className="u18 u2 u101 u38">
              Har festival par Kiwi khud design karke face dikhayega — Diwali, Holi, Christmas, birthday sab.
            </div>
            <form
              className="u0 u1 u7"
              style={{ marginTop: '8px', gap: '6px' }}
              onSubmit={(e) => {
                e.preventDefault()
                const val = new FormData(e.currentTarget).get('bday') || ''
                controls.handleBirthdaySave(val)
              }}
            >
              <label htmlFor="home-bday" className="u18 u13 u2 u16">Birthday (MM-DD):</label>
              <input
                id="home-bday"
                name="bday"
                type="text"
                key={controls.birthdayValue || 'empty'}
                defaultValue={controls.birthdayValue || ''}
                placeholder="e.g. 08-15"
                maxLength={5}
                className="flux-input"
                style={{ width: '86px', padding: '4px 8px', fontSize: '11.5px' }}
              />
              <button type="submit" className="flux-btn-sm" style={{ padding: '4px 8px', fontSize: '11px' }}>Save</button>
              {controls.birthdayValue && (
                <button
                  type="button"
                  className="flux-btn-sm"
                  style={{ padding: '4px 8px', fontSize: '11px' }}
                  onClick={() => controls.handleBirthdaySave('')}
                >
                  Clear
                </button>
              )}
            </form>
          </div>

          <HungerPanel {...hungerProps} compact={true} />
          <TimerPanel {...timerProps} compact={true} />
          <RemindersPanel {...reminderProps} compact={true} />
          <SleepScheduleCard {...sleepProps} compact={true} />
        </div>
      </div>
    </div>
  )
}
