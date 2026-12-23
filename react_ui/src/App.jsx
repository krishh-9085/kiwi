import React, { useState, useEffect, useCallback, useRef } from 'react'
import { flushSync } from 'react-dom'
import Sidebar from './components/Sidebar'
import ContentHeader from './components/ContentHeader'
import HomeView from './components/home/HomeView'
import FacesStudioView from './components/faces/FacesStudioView'
import SettingsView from './components/settings/SettingsView'
import OtaUpdateView from './components/ota/OtaUpdateView'
import RebootOverlay from './components/RebootOverlay'
import MobileBottomDock from './components/MobileBottomDock'
import Toast from './components/Toast'
import KiwiLogo from './components/KiwiLogo'
import ThemeToggle from './components/ThemeToggle'
import { Power } from './components/Icons'

class TabErrorBoundary extends React.Component {
  constructor(props) {
    super(props)
    this.state = { error: null }
  }

  static getDerivedStateFromError(error) {
    return { error }
  }

  componentDidCatch(error, info) {
    if (typeof console !== 'undefined' && console.error) {
      console.error('[Kiwi UI] Tab render error:', error, info)
    }
  }

  render() {
    if (this.state.error) {
      return (
        <div
          className="u102" style={{ padding: '24px', margin: '16px 0', borderRadius: '16px', background: 'rgba(239, 68, 68, 0.10)', color: 'var(--text-primary, #f8fafc)' }}
>
          <div className="u3 u122 u40">
            Something went wrong rendering this tab
          </div>
          <div className="u52 u111 u43 u59">
            {String(this.state.error?.message || this.state.error)}
          </div>
          <button
            type="button"
            className="btn-secondary"
            onClick={() => this.setState({ error: null })}
>
            Retry
          </button>
        </div>
      )
    }
    return this.props.children
  }
}

export default function App() {
  const [theme, setTheme] = useState(() => {
    const saved = localStorage.getItem('kiwi_theme')
    if (saved === 'dark' || saved === 'light') return saved
    return (typeof window !== 'undefined' && window.matchMedia && window.matchMedia('(prefers-color-scheme: dark)').matches) ? 'dark' : 'light'
  })

  useEffect(() => {
    localStorage.setItem('kiwi_theme', theme)
    const metaTheme = document.querySelector('meta[name="theme-color"]')
    const color = theme === 'dark' ? '#0D0F14' : '#F5F6F9'
    if (metaTheme) {
      metaTheme.setAttribute('content', color)
    }
    if (theme === 'dark') {
      document.documentElement.classList.add('dark')
      document.documentElement.setAttribute('data-theme', 'dark')
    } else {
      document.documentElement.classList.remove('dark')
      document.documentElement.setAttribute('data-theme', 'light')
    }
  }, [theme])

  const toggleTheme = useCallback(() => {
    if (typeof window === 'undefined') return

    const switchTheme = () => {
      setTheme(prev => {
        const next = prev === 'dark' ? 'light' : 'dark'
        if (next === 'dark') {
          document.documentElement.classList.add('dark')
          document.documentElement.setAttribute('data-theme', 'dark')
        } else {
          document.documentElement.classList.remove('dark')
          document.documentElement.setAttribute('data-theme', 'light')
        }
        localStorage.setItem('kiwi_theme', next)
        return next
      })
    }

    if (document.startViewTransition && !document.hidden) {
      try {
        const vt = document.startViewTransition(() => {
          flushSync(() => {
            switchTheme()
          })
        })
        vt?.ready?.catch?.(() => {})
        vt?.finished?.catch?.(() => {})
      } catch {
        switchTheme()
      }
    } else {
      switchTheme()
    }
  }, [])

  const [robotHost, setRobotHost] = useState(() => {
    const saved = localStorage.getItem('kiwi_robot_host')
    if (saved && saved !== 'http://192.168.1.16') return saved
    if (saved === 'http://192.168.1.16') {
      localStorage.removeItem('kiwi_robot_host')
    }
    return ''
  })
  const [activeTab, setActiveTab] = useState('live')
  const [activeOledScreen, setActiveOledScreen] = useState(null) // 'clock' | 'weather' | null
  const [status, setStatus] = useState(null)
  const [config, setConfig] = useState(null)
  const [connected, setConnected] = useState(false)
  const [toastMessage, setToastMessage] = useState(null)
  const [rebooting, setRebooting] = useState(false)
  const [rebootBootId, setRebootBootId] = useState(null)
  const [rebootUptimeMs, setRebootUptimeMs] = useState(null)
  const [rebootMessage, setRebootMessage] = useState('')
  const [localRecording, setLocalRecording] = useState(false)
  const [restartConfirm, setRestartConfirm] = useState(false)
  const toastTimerRef = useRef(null)
  const statusInFlightRef = useRef(false)
  const fastPollUntilRef = useRef(0)
  const pollFastRef = useRef(false)
  const triggerNextPollRef = useRef(null)
  const localRecordingTimerRef = useRef(null)
  const restartTimerRef = useRef(null)
  const actionSeqRef = useRef(0)
  const prevConnectedRef = useRef(false)
  const csrfTokenRef = useRef('')
  const manualOtaActiveRef = useRef(false)
  const rebootingRef = useRef(false)

  useEffect(() => {
    rebootingRef.current = rebooting
  }, [rebooting])

  const isMicRecording = localRecording || Boolean(
    status?.busy && (
      status?.emotion === 'listening' ||
      status?.state?.toLowerCase().includes('listen') ||
      status?.state?.toLowerCase().includes('transcrib')
    )
  )

  const isFastPoll = Boolean(
    isMicRecording ||
    status?.busy ||
    status?.emotion === 'listening' ||
    status?.emotion === 'speaking' ||
    status?.timer_active
  )

  useEffect(() => {
    pollFastRef.current = isFastPoll
  }, [isFastPoll])

  useEffect(() => () => {
    if (toastTimerRef.current) clearTimeout(toastTimerRef.current)
    if (localRecordingTimerRef.current) clearTimeout(localRecordingTimerRef.current)
    if (restartTimerRef.current) clearTimeout(restartTimerRef.current)
  }, [])

  const showToast = useCallback((msg) => {
    if (toastTimerRef.current) clearTimeout(toastTimerRef.current)
    setToastMessage(msg)
    toastTimerRef.current = setTimeout(() => {
      setToastMessage(null)
      toastTimerRef.current = null
    }, 3000)
  }, [])

  const saveRobotHost = (newHost) => {
    actionSeqRef.current += 1
    csrfTokenRef.current = ''
    setConnected(false)
    setStatus(null)
    setConfig(null)
    setRobotHost(newHost)
    localStorage.setItem('kiwi_robot_host', newHost)
    showToast(`Target set to: ${newHost || 'Local Host'}`)
  }

  const getBaseUrl = useCallback(() => {
    if (!robotHost) return ''
    return robotHost.replace(/\/$/, '')
  }, [robotHost])

  const ensureCsrfToken = useCallback(async (forceRefresh = false, externalSignal = null) => {
    if (!forceRefresh && csrfTokenRef.current) return csrfTokenRef.current
    if (externalSignal?.aborted) return ''
    const controller = new AbortController()
    const timeoutId = setTimeout(() => controller.abort(), 2500)
    const onExternalAbort = () => controller.abort()
    if (externalSignal) {
      externalSignal.addEventListener('abort', onExternalAbort, { once: true })
    }
    try {
      const url = getBaseUrl() ? `${getBaseUrl()}/csrf` : '/csrf'
      const res = await fetch(url, { signal: controller.signal })
      if (!res.ok) return ''
      const data = await res.json().catch(() => null)
      const tok = data?.csrf || data?.csrfToken || ''
      if (tok) csrfTokenRef.current = tok
      return tok
    } catch {
      return ''
    } finally {
      clearTimeout(timeoutId)
      if (externalSignal) {
        externalSignal.removeEventListener('abort', onExternalAbort)
      }
    }
  }, [getBaseUrl])

  const fetchStatus = useCallback(async () => {
    if (statusInFlightRef.current) return null
    statusInFlightRef.current = true
    const startSeq = actionSeqRef.current
    try {
      const url = getBaseUrl() ? `${getBaseUrl()}/status` : '/status'
      const res = await fetch(url, { signal: AbortSignal.timeout(2500) })
      if (!res.ok) throw new Error('status failed')
      const newStatus = await res.json()
      if (!newStatus || typeof newStatus !== 'object') throw new Error('invalid status')
      if (newStatus.csrfToken) {
        csrfTokenRef.current = newStatus.csrfToken
      }
      if (startSeq === actionSeqRef.current) {
        setStatus(prev => ({
          ...(prev || {}),
          ...newStatus
        }))
      }
      setConnected(true)
      return true
    } catch {
      setConnected(false)
      return false
    } finally {
      statusInFlightRef.current = false
    }
  }, [getBaseUrl])

  const loadDeviceConfig = useCallback(async () => {
    try {
      const url = getBaseUrl() ? `${getBaseUrl()}/config` : '/config'
      const res = await fetch(url, { signal: AbortSignal.timeout(3000) })
      if (!res.ok) return null
      const cfg = await res.json()
      if (cfg && typeof cfg === 'object' && cfg.csrfToken) {
        csrfTokenRef.current = cfg.csrfToken
      }
      return cfg && typeof cfg === 'object' ? cfg : null
    } catch {
      return null
    }
  }, [getBaseUrl])

  useEffect(() => {
    const wasConnected = prevConnectedRef.current
    prevConnectedRef.current = connected
    if (connected && !wasConnected) {
      let cancelled = false
      loadDeviceConfig().then((cfg) => {
        if (!cancelled && cfg) setConfig(cfg)
      })
      return () => { cancelled = true }
    }
  }, [connected, loadDeviceConfig])

  const fetchConfig = useCallback(async () => {
    const cfg = await loadDeviceConfig()
    if (cfg) setConfig(cfg)
    return cfg
  }, [loadDeviceConfig])

  useEffect(() => {
    if (activeTab !== 'settings') return
    let cancelled = false
    loadDeviceConfig().then((cfg) => {
      if (!cancelled && cfg) setConfig(cfg)
    })
    return () => { cancelled = true }
  }, [activeTab, loadDeviceConfig])

  useEffect(() => {
    let timerId = null
    let cancelled = false

    const scheduleNext = (delayMs) => {
      if (cancelled || document.hidden) return
      if (timerId) clearTimeout(timerId)
      const ms = delayMs ?? ((pollFastRef.current || Date.now() < fastPollUntilRef.current) ? 600 : 2000)
      timerId = setTimeout(tickPoll, ms)
    }

    const tickPoll = async () => {
      if (cancelled || document.hidden) return
      if (!manualOtaActiveRef.current && !rebootingRef.current) {
        await fetchStatus()
      }
      scheduleNext()
    }

    triggerNextPollRef.current = (delayMs = 35) => scheduleNext(delayMs)

    const handleVisibility = () => {
      if (document.hidden) {
        if (timerId) {
          clearTimeout(timerId)
          timerId = null
        }
      } else {
        scheduleNext(0)
      }
    }

    if (!document.hidden) scheduleNext(0)
    document.addEventListener('visibilitychange', handleVisibility)
    return () => {
      cancelled = true
      triggerNextPollRef.current = null
      if (timerId) clearTimeout(timerId)
      document.removeEventListener('visibilitychange', handleVisibility)
    }
  }, [fetchStatus, loadDeviceConfig])

  const triggerAction = useCallback(async (endpointAndQuery, extraBodyParams = null) => {
    try {
      actionSeqRef.current += 1
      fastPollUntilRef.current = Date.now() + 2500
      const qIdx = endpointAndQuery.indexOf('?')
      const params = new URLSearchParams(qIdx>= 0 ? endpointAndQuery.slice(qIdx + 1) : '')
      const timeoutMs =
        (extraBodyParams && extraBodyParams.ask != null) || params.has('ask') ? 15000 : 8000
      let encodedBody = null
      if (extraBodyParams && typeof extraBodyParams === 'object') {
        const bodyParams = new URLSearchParams()
        for (const [k, v] of Object.entries(extraBodyParams)) {
          if (v !== undefined && v !== null) {
            const s = String(v)
            bodyParams.append(k, s)
            params.set(k, s)
          }
        }
        encodedBody = bodyParams.toString()
      }

      const sendWithToken = async (tok) => {
        const headers = {}
        if (tok) headers['X-CSRF-Token'] = tok
        if (encodedBody !== null) {
          headers['Content-Type'] = 'application/x-www-form-urlencoded;charset=UTF-8'
        }
        const fetchOpts = {
          method: 'POST',
          signal: AbortSignal.timeout(timeoutMs)
        }
        if (Object.keys(headers).length> 0) fetchOpts.headers = headers
        if (encodedBody !== null) fetchOpts.body = encodedBody
        return fetch(`${getBaseUrl()}${endpointAndQuery}`, fetchOpts)
      }

      let tok = await ensureCsrfToken()
      let res = await sendWithToken(tok)
      if (res.status === 403) {
        const refreshed = await ensureCsrfToken(true)
        if (refreshed && refreshed !== tok) {
          res = await sendWithToken(refreshed)
        }
      }
      const rawText = await res.text()
      let data = null
      try {
        data = rawText ? JSON.parse(rawText) : null
      } catch {
        return { ok: false, status: res.status, error: 'Invalid non-JSON response from device' }
      }
      if (!data || typeof data !== 'object') {
        return { ok: false, status: res.status, error: 'Empty or invalid response from device' }
      }
      if (!res.ok) {
        return { ok: false, status: res.status, error: data.error || `HTTP ${res.status}`, ...data }
      }
      if (data.ok !== false) {
        actionSeqRef.current += 1
        setStatus(prev => {
          const next = { ...(prev || {}) }
          if (data.volume != null) next.volume = data.volume
          if (data.brightness != null) next.brightness = data.brightness
          if (data.night_mode != null) next.nightMode = data.night_mode
          if (data.night_bright != null) next.nightBrightness = data.night_bright
          if (data.mouth != null) next.mouth = data.mouth
          if (data.reducedMotion != null) next.reducedMotion = data.reducedMotion
          if (data.skin != null) next.skin = data.skin
          if (data.sleeping != null) next.sleeping = data.sleeping
          if (data.boredom != null) next.boredom = data.boredom
          if (data.boredom_mins != null) next.boredom_mins = data.boredom_mins
          if (data.timer != null) {
            next.timer_active = Boolean(data.timer)
            if (!data.timer) {
              next.timer_ringing = false
              next.timer_remaining = 0
            } else if (data.sec != null) {
              next.timer_remaining = data.sec
            }
          }
          if (params.get('e') === 'clear' || params.get('e') === 'forget' || data.historyCleared === true) {
            next.question = ''
            next.answer = ''
            next.history = 0
          }
          if (data.eco_sleep != null) {
            next.power = { ...(next.power || {}), ecoSleep: data.eco_sleep }
          }
          if (data.tz_min != null || data.localTime != null) {
            next.time = {
              ...(next.time || {}),
              ...(data.tz_min != null ? { tzMin: data.tz_min } : {}),
              ...(data.localTime != null ? { localTime: data.localTime } : {})
            }
          }
          if (data.rgb_en != null || data.rgb_bright != null || data.rgb_color != null || data.rgb_clear) {
            next.rgbLed = {
              ...(next.rgbLed || {}),
              ...(data.rgb_en != null ? { enabled: data.rgb_en } : {}),
              ...(data.rgb_bright != null ? { brightness: data.rgb_bright } : {}),
              ...(data.rgb_color != null ? { override: true, color: data.rgb_color } : {}),
              ...(data.rgb_clear ? { override: false } : {})
            }
          }
          if (data.greet_en != null) {
            next.greetings = { ...(next.greetings || {}), enabled: data.greet_en }
          }
          if (data.hunger_en != null) {
            next.hunger_en = data.hunger_en
            if (!data.hunger_en) {
              next.hunger = 'satisfied'
              next.hunger_sec = 0
              next.meal = 'generic'
            }
          }
          if (data.fed === true || data.reconciled === true) {
            next.hunger = 'satisfied'
            next.hunger_sec = 0
            next.meal = 'generic'
            next.emotion = data.fed ? 'hearts' : 'laughing'
          }
          if (data.hunger === true) {
            next.hunger = 'hungry'
            next.hunger_sec = 120
            const hParam = params.get('hunger')
            next.meal = (hParam === 'breakfast' || hParam === 'lunch' || hParam === 'dinner') ? hParam : 'generic'
            next.emotion = 'cute'
          }
          if (data.snd_react != null) {
            next.soundReactive = { ...(next.soundReactive || {}), enabled: data.snd_react }
          }
          const nextWwCutoff = data.ww_cutoff ?? data.cutoff
          if (data.ww_en != null || data.ww_model != null || nextWwCutoff != null ||
            data.ww_gain != null || data.ww_spike != null) {
            next.wakeWord = {
              ...(next.wakeWord || {}),
              ...(data.ww_en != null ? { enabled: data.ww_en } : {}),
              ...(data.ww_model != null ? { model: data.ww_model } : {}),
              ...(data.name != null ? { name: data.name } : {}),
              ...(nextWwCutoff != null ? { cutoff: nextWwCutoff } : {}),
              ...(data.ww_gain != null ? { gain: data.ww_gain } : {}),
              ...(data.ww_spike != null ? { spike: data.ww_spike } : {})
            }
          }
          if (data.micslot != null || data.micslot_lock != null) {
            next.mic = {
              ...(next.mic || {}),
              ...(data.micslot != null ? { slot: data.micslot } : {}),
              ...(data.micslot_lock != null ? { locked: data.micslot_lock } : {})
            }
          }
          if (data.face_tween != null) next.faceTweenMs = data.face_tween
          if (data.replang != null) next.replyLang = data.replang
          if (data.personality != null) next.personality = data.personality
          if (data.tts_pace != null) next.ttsPace = data.tts_pace
          if (data.circ_en != null || data.circ_start != null || data.circ_smin != null ||
            data.circ_end != null || data.circ_emin != null || data.startStr != null ||
            data.endStr != null || data.eco_sleep != null || data.skip_tonight != null ||
            data.tempWakeSec != null || data.active != null) {
            next.circadian = {
              ...(next.circadian || {}),
              ...(data.circ_en != null ? { enabled: data.circ_en } : {}),
              ...(data.circ_start != null ? { start: data.circ_start } : {}),
              ...(data.circ_smin != null ? { startMin: data.circ_smin } : {}),
              ...(data.circ_end != null ? { end: data.circ_end } : {}),
              ...(data.circ_emin != null ? { endMin: data.circ_emin } : {}),
              ...(data.startStr != null ? { startStr: data.startStr } : {}),
              ...(data.endStr != null ? { endStr: data.endStr } : {}),
              ...(data.eco_sleep != null ? { ecoSleep: data.eco_sleep } : {}),
              ...(data.skip_tonight != null ? { skipTonight: data.skip_tonight } : {}),
              ...(data.tempWakeSec != null ? { tempWakeSec: data.tempWakeSec } : {}),
              ...(data.active != null ? { active: data.active } : {})
            }
          }
          const eParam = params.get('e')
          if (eParam && eParam !== 'clock' && eParam !== 'weather' && eParam !== 'clear' && eParam !== 'forget') {
            next.emotion = eParam === 'wake' ? 'idle' : eParam
          }
          return next
        })
        if (data.personality != null) {
          setConfig((cPrev) => (cPrev ? {
            ...cPrev,
            personality: data.personality,
            ...(data.customPrompt != null ? { customPrompt: data.customPrompt, prompt: data.customPrompt } : {})
          } : cPrev))
        }
        if (data.tts_pace != null) {
          setConfig((cPrev) => (cPrev ? { ...cPrev, tts: { ...(cPrev.tts || {}), pace: data.tts_pace } } : cPrev))
        }
        const cfgWwCutoff = data.ww_cutoff ?? data.cutoff
        if (data.ww_en != null || data.ww_model != null || cfgWwCutoff != null ||
          data.ww_gain != null || data.ww_spike != null) {
          setConfig((cPrev) => {
            if (!cPrev) return cPrev
            const nextModel = data.ww_model != null ? Number(data.ww_model) : Number(cPrev.wakeWord?.model)
            let nextCutoffs = Array.isArray(cPrev.wakeWord?.cutoffs) ? [...cPrev.wakeWord.cutoffs] : undefined
            if (nextCutoffs && cfgWwCutoff != null && Number.isFinite(nextModel) && nextModel >= 0 && nextModel < nextCutoffs.length) {
              nextCutoffs[nextModel] = Number(cfgWwCutoff)
            }
            return {
              ...cPrev,
              wakeWord: {
                ...(cPrev.wakeWord || {}),
                ...(data.ww_en != null ? { enabled: data.ww_en } : {}),
                ...(data.ww_model != null ? { model: data.ww_model } : {}),
                ...(data.name != null ? { name: data.name } : {}),
                ...(cfgWwCutoff != null ? { cutoff: cfgWwCutoff } : {}),
                ...(nextCutoffs ? { cutoffs: nextCutoffs } : {}),
                ...(data.ww_gain != null ? { gain: data.ww_gain } : {}),
                ...(data.ww_spike != null ? { spike: data.ww_spike } : {})
              }
            }
          })
        }
        if (params.get('banner') != null || params.get('skin') != null) {
          setActiveOledScreen(null)
        } else {
          const eParam = params.get('e')
          if (eParam === 'clock' || eParam === 'weather') {
            setActiveOledScreen(eParam)
          } else if (eParam) {
            setActiveOledScreen(null)
          }
        }
      }
      if (triggerNextPollRef.current) {
        triggerNextPollRef.current(35)
      }
      return data
    } catch (err) {
      console.warn('Action failed:', err)
      return null
    }
  }, [ensureCsrfToken, getBaseUrl])

  const handleMicClick = async () => {
    if (isMicRecording) {
      if (localRecordingTimerRef.current) {
        clearTimeout(localRecordingTimerRef.current)
        localRecordingTimerRef.current = null
      }
      setLocalRecording(false)
      setStatus(prev => prev ? { ...prev, busy: false, emotion: 'idle', state: 'Ready' } : prev)
      const res = await triggerAction('/do?record=0')
      if (!res || res.ok === false) {
        showToast('Failed to stop listening — check connection')
        return
      }
      showToast('Listening cancelled')
    } else {
      if (!connected) {
        showToast('Kiwi is offline — cannot start listening')
        return
      }
      if (localRecordingTimerRef.current) clearTimeout(localRecordingTimerRef.current)
      setLocalRecording(true)
      localRecordingTimerRef.current = setTimeout(() => {
        setLocalRecording(false)
        localRecordingTimerRef.current = null
      }, 1800)
      setStatus(prev => prev ? { ...prev, busy: true, emotion: 'listening', state: 'Listening...' } : prev)
      const res = await triggerAction('/do?record=1')
      if (!res || res.ok === false) {
        if (localRecordingTimerRef.current) {
          clearTimeout(localRecordingTimerRef.current)
          localRecordingTimerRef.current = null
        }
        setLocalRecording(false)
        setStatus(prev => prev ? { ...prev, busy: false, emotion: 'idle', state: 'Ready' } : prev)
        showToast(res?.reason === 'ota_in_progress' ? 'OTA update in progress' : 'Failed to reach Kiwi')
        return
      }
      showToast('Kiwi is listening...')
    }
  }

  const handleSaveConfig = async (formDataParams, expectsReboot = false) => {
    try {
      const postSave = async (tok) => {
        const headers = { 'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8' }
        if (tok) headers['X-CSRF-Token'] = tok
        return fetch(`${getBaseUrl()}/save`, {
          method: 'POST',
          headers,
          body: formDataParams.toString(),
          signal: AbortSignal.timeout(8000)
        })
      }
      let tok = await ensureCsrfToken()
      let res = await postSave(tok)
      if (res.status === 403) {
        const refreshed = await ensureCsrfToken(true)
        if (refreshed && refreshed !== tok) {
          res = await postSave(refreshed)
        }
      }
      if (!res.ok) {
        throw new Error(`HTTP ${res.status}`)
      }
      const raw = await res.text()
      let data = {}
      try {
        data = raw ? JSON.parse(raw) : {}
      } catch {
        throw new Error('Invalid JSON response from /save')
      }
      if (data?.ok === false) {
        throw new Error(data.error || 'Settings rejected by device')
      }
      if (data?.reboot) {
        setRebootBootId(status?.bootId ?? null)
        setRebootUptimeMs(status?.uptimeMs ?? null)
        setRebootMessage(data.message || 'Settings saved. Kiwi is restarting...')
        setRebooting(true)
      } else {
        await fetchConfig()
      }
    } catch (err) {
      const isDisconnect =
        err?.name === 'TypeError' || err?.name === 'AbortError' || err?.name === 'TimeoutError'
      if (expectsReboot && isDisconnect) {
        setRebootBootId(status?.bootId ?? null)
        setRebootUptimeMs(status?.uptimeMs ?? null)
        setRebootMessage('Network settings sent! Kiwi is restarting to apply changes...')
        setRebooting(true)
        return
      }
      throw err
    }
  }

  const handleRefreshTelemetry = async () => {
    try {
      const results = await Promise.allSettled([fetchStatus(), fetchConfig()])
      const okCount = results.filter((r) => r.status === 'fulfilled' && r.value).length
      showToast(okCount> 0 ? 'Telemetry refreshed!' : 'Could not reach Kiwi — device offline')
    } catch {
      showToast('Could not reach Kiwi — device offline')
    }
  }

  const handleRestartKiwi = async () => {
    if (!restartConfirm) {
      setRestartConfirm(true)
      showToast('Tap again to restart Kiwi')
      if (restartTimerRef.current) clearTimeout(restartTimerRef.current)
      restartTimerRef.current = setTimeout(() => {
        setRestartConfirm(false)
        restartTimerRef.current = null
      }, 4500)
      return
    }
    if (restartTimerRef.current) {
      clearTimeout(restartTimerRef.current)
      restartTimerRef.current = null
    }
    setRestartConfirm(false)
    // Open RebootOverlay immediately without waiting for response (connection drops during restart)
    setRebootBootId(status?.bootId ?? null)
    setRebootUptimeMs(status?.uptimeMs ?? null)
    setRebootMessage('Kiwi is restarting...')
    setRebooting(true)
    try {
      const res = await triggerAction('/do?restart=1')
      if (res && res.ok === false && (res.status === 409 || res.status === 429 || res.status === 403)) {
        setRebooting(false)
        const errMsg =
          res.status === 409
            ? (res.error || 'Restart blocked while OTA update is active')
            : res.status === 429
              ? (res.error || 'Rate limited — please try restarting again')
              : (res.error || 'CSRF check failed — reload portal and retry')
        showToast(errMsg)
      }
    } catch {
      // Expected disconnect/timeout during restart: keep overlay open
    }
  }

  useEffect(() => {
    try {
      const url = new URL(window.location.href)
      if (url.searchParams.has('_r')) {
        url.searchParams.delete('_r')
        const clean = url.pathname + url.search + url.hash
        window.history.replaceState(null, '', clean || '/')
      }
    } catch { }
  }, [])

  const handleHardRefresh = useCallback(async () => {
    try {
      if (typeof window !== 'undefined' && 'caches' in window) {
        const keys = await window.caches.keys()
        await Promise.all(keys.map((k) => window.caches.delete(k)))
      }
    } catch { }
    try {
      const url = new URL(window.location.href)
      url.searchParams.set('_r', String(Date.now()))
      window.location.replace(url.toString())
    } catch {
      window.location.reload()
    }
  }, [])

  const handleUploadActiveChange = useCallback((active) => {
    manualOtaActiveRef.current = Boolean(active)
    if (!active && triggerNextPollRef.current) {
      triggerNextPollRef.current(150)
    }
  }, [])

  return (
    <>
      <div className={`flux-app-window ${theme}`} data-theme={theme}>
        {/* Left Dark Charcoal Sidebar matching reference */}
        <Sidebar
          activeTab={activeTab}
          onTabChange={setActiveTab}
          status={status}
          connected={connected}
          onTriggerAction={triggerAction}
        />

        {/* Right Workspace Canvas */}
        <div className="flux-workspace">
          {/* Top Header matching reference */}
          <ContentHeader
            status={status}
            config={config}
            connected={connected}
            robotHost={robotHost}
            onSetRobotHost={saveRobotHost}
            onRestart={handleRestartKiwi}
            restartConfirm={restartConfirm}
            theme={theme}
            onToggleTheme={toggleTheme}
          />

          {/* Mobile Top Bar (Global across all tabs: Live, Faces, Settings, OTA) */}
          <div className="mobile-top-bar">
            <button
              type="button"
              onClick={handleHardRefresh}
              className="mobile-user-pill"
              aria-label="Hard Refresh Page"
              title="Tap to hard refresh page"
>
              <div className="mobile-avatar">
                <KiwiLogo size={26} />
              </div>
              <span className="mobile-user-name">Kiwi</span>
            </button>

            <div className="mobile-header-actions">
              <ThemeToggle
                isDark={theme === 'dark'}
                onToggle={toggleTheme}
                mobile
              />

              <button
                type="button"
                onClick={handleRestartKiwi}
                className="mobile-icon-circle-btn"
                aria-label={restartConfirm ? 'Tap again to restart' : 'Restart Kiwi'}
                title={restartConfirm ? 'Tap again to restart' : 'Restart Kiwi'}
                style={restartConfirm ? { borderColor: '#EF4444', color: '#EF4444', background: 'rgba(239,68,68,0.12)' } : undefined}
>
                <Power size={15} />
              </button>
            </div>
          </div>

          {/* Active View Switcher */}
          <div
            key={activeTab}
            className="flux-tab-enter u30 u31 u0 u15"
            
>
            <TabErrorBoundary>
              {activeTab === 'live' && (
                <HomeView
                  status={status}
                  config={config}
                  connected={connected}
                  isListening={isMicRecording}
                  onMicToggle={handleMicClick}
                  onTriggerAction={triggerAction}
                  onToast={showToast}
                  onRefresh={handleRefreshTelemetry}
                  getBaseUrl={getBaseUrl}
                />
              )}

              {activeTab === 'faces' && (
                <FacesStudioView
                  status={status}
                  activeScreen={activeOledScreen}
                  onSetActiveScreen={setActiveOledScreen}
                  onTriggerAction={triggerAction}
                  onToast={showToast}
                />
              )}

              {activeTab === 'settings' && (
                <SettingsView
                  config={config}
                  onSaveConfig={handleSaveConfig}
                  onTriggerAction={triggerAction}
                  onToast={showToast}
                  getBaseUrl={getBaseUrl}
                />
              )}

              {activeTab === 'ota' && (
                <OtaUpdateView
                  status={status}
                  getBaseUrl={getBaseUrl}
                  ensureCsrfToken={ensureCsrfToken}
                  onToast={showToast}
                  onUploadActiveChange={handleUploadActiveChange}
                  onRebootTriggered={(msg) => {
                    manualOtaActiveRef.current = false
                    setRebootBootId(status?.bootId ?? null)
                    setRebootUptimeMs(status?.uptimeMs ?? null)
                    setRebootMessage(msg || 'Firmware update complete! Kiwi is restarting...')
                    setRebooting(true)
                  }}
                />
              )}
            </TabErrorBoundary>
          </div>
        </div>
      </div>

      <MobileBottomDock
        activeTab={activeTab}
        onTabChange={setActiveTab}
        isListening={isMicRecording}
        onMicClick={handleMicClick}
      />

      <RebootOverlay
        open={rebooting}
        message={rebootMessage}
        getBaseUrl={getBaseUrl}
        initialBootId={rebootBootId}
        initialUptimeMs={rebootUptimeMs}
        onClose={() => setRebooting(false)}
      />
      <Toast toast={toastMessage} onClose={() => setToastMessage(null)} />
    </>
  )
}
