import React, { useState, useEffect, useRef } from 'react'
import {
  Wifi, Key, Mic, Brain, Volume2, Hand, CloudSun, Mail, Sparkles, User, Save, RefreshCw,
  Plus, Trash2, CheckCircle2, Eye, EyeOff, ChevronDown, X
} from 'lucide-react'
import FluxSelect from './FluxSelect'
import { Tooltip } from './Tooltip'
import WakeSlider from './ui/WakeSlider'
import { PERSONALITY_PRESETS, getPersonalityMeta } from '../data/personalities'

const SETTING_TABS = [
  { id: 'all', lbl: 'All' },
  { id: 'network', lbl: 'Wi-Fi & Keys' },
  { id: 'voice', lbl: 'Voice AI' },
  { id: 'touch', lbl: 'Touch' },
  { id: 'weather', lbl: 'Weather' },
  { id: 'gmail', lbl: 'Gmail' },
  { id: 'persona', lbl: 'Personality' },
  { id: 'diary', lbl: 'Memory' }
]

const API_KEY_FIELDS = [
  { name: 'llmkey', label: 'GOOGLE GEMINI API', placeholder: 'AIzaSy...' },
  { name: 'ttskey', label: 'SARVAM AI API', placeholder: 'sk_...' },
  { name: 'sttkey', label: 'SARVAM STT API (OPTIONAL)', placeholder: 'Shares Sarvam AI key if blank' },
  { name: 'groqkey', label: 'GROQ CLOUD API', placeholder: 'gsk_...' },
  { name: 'groqsttkey', label: 'GROQ STT API (OPTIONAL)', placeholder: 'Shares Groq Cloud key if blank' },
  { name: 'fishkey', label: 'FISH AUDIO API', placeholder: 'fa_...' },
  { name: 'geminittskey', label: 'GEMINI TTS API (OPTIONAL)', placeholder: 'Shares Google Gemini key if blank' }
]

const VAD_FIELDS = [
  { name: 'stt_trail_ms', label: 'Trailing Silence Cutoff', min: 100, max: 4000, step: 50, unit: 'ms', decimals: 0, hint: 'Default 1400 ms wait after speech finishes.' },
  { name: 'stt_noise_k', label: 'Noise Floor Multiplier (K_noise)', min: 1.1, max: 10.0, step: 0.1, unit: 'x', decimals: 1, hint: 'Default 2.2x. Speech gate = noiseFloor * K.' },
  { name: 'stt_rel_k', label: 'Relative Peak Multiplier (K_rel)', min: 0.05, max: 1.0, step: 0.05, unit: '', decimals: 2, hint: 'Default 0.20 (20%) silence threshold.' },
  { name: 'stt_max_sil', label: 'Max Silence Hard-Cap', min: 300, max: 6000, step: 100, unit: 'ms', decimals: 0, hint: 'Default 2600 ms hard cutoff.' }
]

const MIC_MODE_OPTIONS = [
  { val: 'auto', lbl: 'Auto Detect' },
  { val: '0', lbl: 'Left Mic (Ch 0)' },
  { val: '1', lbl: 'Right Mic (Ch 1)' }
]

const WAKE_WORD_MODEL_OPTIONS = [
  { val: '1', lbl: 'Kiwi (Custom · 0.86)' },
  { val: '0', lbl: 'Alexa (0.90)' }
]

const REPLY_LANG_OPTIONS = [
  { val: '', lbl: 'Auto (Match User Language)' },
  { val: 'hi', lbl: 'Hindi / Hinglish' },
  { val: 'en', lbl: 'English Only' }
]

const CHAT_HIST_OPTIONS = [
  { val: '4', lbl: '4 Turns (Compact)' },
  { val: '8', lbl: '8 Turns' },
  { val: '12', lbl: '12 Turns' },
  { val: '16', lbl: '16 Turns (PSRAM Default)' },
  { val: '20', lbl: '20 Turns (Long)' },
  { val: '24', lbl: '24 Turns (Max PSRAM)' }
]

const TOUCH_ACTION_OPTIONS = [
  { val: 'listen', lbl: 'Voice Prompt / Mic Record' },
  { val: 'clock', lbl: 'Show Clock Screen' },
  { val: 'weather', lbl: 'Show Weather Screen' },
  { val: 'skin', lbl: 'Cycle OLED Eye Skin' },
  { val: 'cameo', lbl: 'Play Fun Gesture (Chai/Cookie/Sneeze...)' },
  { val: 'pet', lbl: 'Pet Reaction / Cuddle' },
  { val: 'tickle', lbl: 'Tickle Laugh Mode' },
  { val: 'vol_up', lbl: 'Volume Up (+10%)' },
  { val: 'vol_dn', lbl: 'Volume Down (-10%)' },
  { val: 'dismiss', lbl: 'Look Around / Dismiss' },
  { val: 'none', lbl: 'Disabled' }
]

const TOP_TOUCH_FIELDS = [
  { name: 'act_top_tap', label: 'Single Tap (1×)' },
  { name: 'act_top_dbl', label: 'Double Tap (2×)' },
  { name: 'act_top_tpl', label: 'Triple Tap (3×)' },
  { name: 'act_top_hld', label: 'Hold 1.5s' }
]

const STT_PROVIDER_OPTIONS = [
  { val: 'sarvam', lbl: 'Sarvam AI' },
  { val: 'groq', lbl: 'Groq Whisper' }
]

const STT_LANG_OPTIONS = [
  { val: 'auto', lbl: 'Auto (Hindi + English)' },
  { val: 'hi', lbl: 'Force Hindi' },
  { val: 'en', lbl: 'Force English' }
]

const STT_SARVAM_MODELS = [
  { val: 'saaras:v4', lbl: 'saaras:v4' },
  { val: 'saaras:v3', lbl: 'saaras:v3' }
]

const STT_GROQ_MODELS = [
  { val: 'whisper-large-v3-turbo', lbl: 'whisper-large-v3-turbo (fast)' },
  { val: 'whisper-large-v3', lbl: 'whisper-large-v3 (accurate)' },
  { val: 'distil-whisper-large-v3-en', lbl: 'distil-whisper-large-v3-en' }
]

const LLM_PROVIDER_OPTIONS = [
  { val: 'gemini', lbl: 'Google Gemini' },
  { val: 'groq', lbl: 'Groq Cloud' }
]

const LLM_GEMINI_MODELS = [
  { val: 'gemini-3.5-flash-lite', lbl: 'gemini-3.5-flash-lite (Fastest)' },
  { val: 'gemini-3.8-flash', lbl: 'gemini-3.8-flash' },
  { val: 'gemini-3.1-flash-lite', lbl: 'gemini-3.1-flash-lite' },
  { val: 'gemini-2.5-flash', lbl: 'gemini-2.5-flash' },
  { val: 'gemini-2.5-flash-lite', lbl: 'gemini-2.5-flash-lite (Legacy)' }
]

const LLM_GROQ_MODELS = [
  { val: 'openai/gpt-oss-120b', lbl: 'openai/gpt-oss-120b' },
  { val: 'openai/gpt-oss-20b', lbl: 'openai/gpt-oss-20b' }
]

const TTS_PROVIDER_OPTIONS = [
  { val: 'sarvam', lbl: 'Sarvam AI' },
  { val: 'gemini', lbl: 'Google Gemini TTS' },
  { val: 'fish', lbl: 'Fish Audio' }
]

const TTS_GEMINI_MODELS = [
  { val: 'gemini-3.8-flash-lite-tts', lbl: 'gemini-3.8-flash-lite-tts (Fast · Default)' },
  { val: 'gemini-3.8-flash-tts', lbl: 'gemini-3.8-flash-tts (High Fidelity)' }
]

const TTS_GEMINI_VOICES = [
  { val: 'Puck', lbl: 'Puck (Upbeat · Default)' },
  { val: 'Kore', lbl: 'Kore (Firm · Clear)' },
  { val: 'Zephyr', lbl: 'Zephyr (Bright)' },
  { val: 'Charon', lbl: 'Charon (Informative)' },
  { val: 'Fenrir', lbl: 'Fenrir (Excitable)' },
  { val: 'Leda', lbl: 'Leda (Youthful)' },
  { val: 'Orus', lbl: 'Orus (Firm)' },
  { val: 'Aoede', lbl: 'Aoede (Breezy)' },
  { val: 'Callirrhoe', lbl: 'Callirrhoe (Easy-going)' },
  { val: 'Autonoe', lbl: 'Autonoe (Bright)' },
  { val: 'Enceladus', lbl: 'Enceladus (Breathy)' },
  { val: 'Iapetus', lbl: 'Iapetus (Clear)' },
  { val: 'Umbriel', lbl: 'Umbriel (Easy-going)' },
  { val: 'Algieba', lbl: 'Algieba (Smooth)' },
  { val: 'Despina', lbl: 'Despina (Smooth)' },
  { val: 'Erinome', lbl: 'Erinome (Clear)' },
  { val: 'Algenib', lbl: 'Algenib (Gravelly)' },
  { val: 'Rasalgethi', lbl: 'Rasalgethi (Informative)' },
  { val: 'Laomedeia', lbl: 'Laomedeia (Upbeat)' },
  { val: 'Achernar', lbl: 'Achernar (Soft)' },
  { val: 'Alnilam', lbl: 'Alnilam (Firm)' },
  { val: 'Schedar', lbl: 'Schedar (Even)' },
  { val: 'Gacrux', lbl: 'Gacrux (Mature)' },
  { val: 'Pulcherrima', lbl: 'Pulcherrima (Forward)' },
  { val: 'Achird', lbl: 'Achird (Friendly)' },
  { val: 'Zubenelgenubi', lbl: 'Zubenelgenubi (Casual)' },
  { val: 'Vindemiatrix', lbl: 'Vindemiatrix (Gentle)' },
  { val: 'Sadachbia', lbl: 'Sadachbia (Lively)' },
  { val: 'Sadaltager', lbl: 'Sadaltager (Knowledgeable)' },
  { val: 'Sulafat', lbl: 'Sulafat (Warm)' }
]

const TTS_SARVAM_MODELS = [
  { val: 'bulbul:v3', lbl: 'bulbul:v3' },
  { val: 'bulbul:v4-flash', lbl: 'bulbul:v4-flash' }
]

const TTS_SARVAM_VOICES = [
  { val: 'amit', lbl: 'Amit (Male · Clear & Expressive)' },
  { val: 'priya', lbl: 'Priya (Female · Default)' },
  { val: 'aditya', lbl: 'Aditya (Male · Dynamic)' },
  { val: 'ritu', lbl: 'Ritu (Female · Natural)' },
  { val: 'ashutosh', lbl: 'Ashutosh (Male · Deep Voice)' },
  { val: 'neha', lbl: 'Neha (Female · Warm)' },
  { val: 'rahul', lbl: 'Rahul (Male · Casual)' },
  { val: 'pooja', lbl: 'Pooja (Female · Friendly)' },
  { val: 'rohan', lbl: 'Rohan (Male · Young)' },
  { val: 'simran', lbl: 'Simran (Female · Cheerful)' },
  { val: 'kabir', lbl: 'Kabir (Male · Authoritative)' },
  { val: 'shreya', lbl: 'Shreya (Female · Sweet)' },
  { val: 'varun', lbl: 'Varun (Male · Energetic)' },
  { val: 'ishita', lbl: 'Ishita (Female · Professional)' },
  { val: 'kavya', lbl: 'Kavya (Female · Soft)' },
  { val: 'dev', lbl: 'Dev (Male · Modern)' },
  { val: 'ratan', lbl: 'Ratan (Male · Classic)' },
  { val: 'manan', lbl: 'Manan (Male)' },
  { val: 'sumit', lbl: 'Sumit (Male)' },
  { val: 'roopa', lbl: 'Roopa (Female)' },
  { val: 'aayan', lbl: 'Aayan (Male)' },
  { val: 'shubh', lbl: 'Shubh (Male)' },
  { val: 'advait', lbl: 'Advait (Male)' },
  { val: 'anand', lbl: 'Anand (Male)' },
  { val: 'tanya', lbl: 'Tanya (Female)' },
  { val: 'tarun', lbl: 'Tarun (Male)' },
  { val: 'sunny', lbl: 'Sunny (Male)' },
  { val: 'mani', lbl: 'Mani (Male)' },
  { val: 'gokul', lbl: 'Gokul (Male)' }
]

const TTS_FISH_MODELS = [
  { val: 's2.1-pro-free', lbl: 's2.1-pro-free' },
  { val: 's1', lbl: 's1' },
  { val: 'speech-1.5', lbl: 'speech-1.5' }
]

const TTS_FISH_VOICES = [
  { val: '', lbl: 'Default Voice (Fish Audio)' },
  { val: '11a2a8934f7b4f799c6579cc9dce0c8a', lbl: 'Shinchan' },
  { val: '817eba7f1aea469f9802326568d427b9', lbl: 'Jarvis (Hindi)' },
  { val: '2b9e2a84cb664489a7ab9ca71af5dff5', lbl: 'Indian Girl' },
  { val: 'a32f14ad4d66457193d68abb997ed6c1', lbl: 'Doraemon' },
  { val: 'fb05f07c94d941c8be1b1ebb84422ef0', lbl: 'Alexa' },
  { val: '__custom__', lbl: 'Custom Reference ID...' }
]

const fieldLabelStyle = {
  fontSize: '11px',
  fontWeight: 700,
  color: 'var(--text-muted)',
  display: 'block',
  marginBottom: '6px'
}

const subPanelStyle = {
  background: 'var(--card-subtle)',
  border: '1px solid var(--border-light)',
  borderRadius: '14px',
  padding: '15px'
}

const neutralBtnStyle = {
  background: 'var(--card-muted)',
  border: '1px solid var(--border-light)',
  color: 'var(--text-dark)',
  borderRadius: '999px'
}

function PasswordEyeBtn({ visible, onClick, label }) {
  return (
    <button
      type="button"
      onClick={onClick}
      aria-label={label}
      style={{
        position: 'absolute',
        right: 0,
        top: '50%',
        transform: 'translateY(-50%)',
        background: 'transparent',
        border: 'none',
        color: 'var(--text-muted)',
        cursor: 'pointer',
        minWidth: '44px',
        minHeight: '44px',
        padding: 0,
        display: 'flex',
        alignItems: 'center',
        justifyContent: 'center'
      }}
    >
      {visible ? <EyeOff size={15} /> : <Eye size={15} />}
    </button>
  )
}

export default function SettingsView({
  config,
  onSaveConfig,
  onTriggerAction,
  onToast,
  getBaseUrl
}) {
  const [formData, setFormData] = useState({
    ssid: '',
    pass: '',
    llmkey: '',
    ttskey: '',
    sttkey: '',
    groqkey: '',
    groqsttkey: '',
    fishkey: '',
    geminittskey: '',
    sttprovider: 'sarvam',
    sttlang: 'auto',
    stturl: 'https://api.sarvam.ai/speech-to-text',
    sttmodel: 'saaras:v4',
    groqstturl: 'https://api.groq.com/openai/v1/audio/transcriptions',
    groqsttmodel: 'whisper-large-v3-turbo',
    stt_trail_ms: 1400,
    stt_noise_k: 2.2,
    stt_rel_k: 0.20,
    stt_max_sil: 2600,
    ww_en: '1',
    ww_model: '1',
    ww_cutoff: 0.85,
    ww_gain: 8.0,
    ww_spike: '0',
    fup_q: '1',
    mic_mode: 'auto',
    llmprovider: 'gemini',
    replang: '',
    chat_hist: '16',
    llmmodel: 'gemini-3.5-flash-lite',
    llmurl: 'https://generativelanguage.googleapis.com/v1beta/models/gemini-3.5-flash-lite:generateContent',
    groqmodel: 'openai/gpt-oss-120b',
    groqurl: 'https://api.groq.com/openai/v1/chat/completions',
    ttsprovider: 'sarvam',
    ttsurl: 'https://api.sarvam.ai/text-to-speech',
    ttsmodel: 'bulbul:v3',
    ttsvoice: 'priya',
    tts_pace: 1.0,
    fishurl: 'https://api.fish.audio/v1/tts',
    fishmodel: 's2.1-pro-free',
    fishvoice: 'default',
    geminittsurl: 'https://generativelanguage.googleapis.com/v1beta/models/gemini-3.8-flash-lite-tts:generateContent',
    geminittsmodel: 'gemini-3.8-flash-lite-tts',
    geminittsvoice: 'Puck',
    tch_snd: '1',
    tch_deb: 30,
    face_tween: 220,
    act_top_tap: 'pet',
    act_top_dbl: 'clock',
    act_top_tpl: 'skin',
    act_top_hld: 'listen',
    wthr_city: '',
    wthr_lat: '',
    wthr_lon: '',
    mail_url: '',
    mail_tok: '',
    music_url: '',
    mail_alrt: '1',
    mail_spk: '1',
    mail_mins: '2',
    personality: 'friendly',
    prompt: '',
    mem_name: '',
    mem_friends: '',
    new_mem: ''
  })

  const [activeSection, setActiveSection] = useState('all')
  const [facts, setFacts] = useState([])
  const [newFamName, setNewFamName] = useState('')
  const [newFamRel, setNewFamRel] = useState('')
  const [editingFamIdx, setEditingFamIdx] = useState(null)
  const [pendingFollowUp, setPendingFollowUp] = useState('')
  const [confirmClearMem, setConfirmClearMem] = useState(false)
  const [showAllKeys, setShowAllKeys] = useState(false)
  const [revealedKeys, setRevealedKeys] = useState({})
  const [showPass, setShowPass] = useState(false)
  const [showMailTok, setShowMailTok] = useState(false)
  const [checkingMail, setCheckingMail] = useState(false)
  const [mailTestInfo, setMailTestInfo] = useState(null)
  const [showVad, setShowVad] = useState(false)
  const [scanningWifi, setScanningWifi] = useState(false)
  const [wifiNetworks, setWifiNetworks] = useState([])
  const [savedWifis, setSavedWifis] = useState([])
  const [saving, setSaving] = useState(false)
  const [saved, setSaved] = useState(false)
  const [customFishVoice, setCustomFishVoice] = useState(false)
  const dirtyFieldsRef = useRef(new Set())
  const dirtyFactsRef = useRef(false)
  const customPromptDraftRef = useRef('')
  const clearMemTimerRef = useRef(null)
  const savedTimerRef = useRef(null)
  const scanAbortRef = useRef(null)
  const scanTimerRef = useRef(null)

  useEffect(() => () => {
    if (clearMemTimerRef.current) clearTimeout(clearMemTimerRef.current)
    if (savedTimerRef.current) clearTimeout(savedTimerRef.current)
    if (scanTimerRef.current) clearTimeout(scanTimerRef.current)
    if (scanAbortRef.current) scanAbortRef.current.abort()
  }, [])

  useEffect(() => {
    if (!config) return
    if (Array.isArray(config.wifi?.saved)) {
      setSavedWifis(config.wifi.saved)
    }
    const dirty = dirtyFieldsRef.current
    const pick = (name, nextVal) => (dirty.has(name) ? undefined : nextVal)
    const rawCustom = config.customPrompt ?? config.prompt ?? config.systemPrompt
    if (rawCustom && !dirty.has('prompt')) {
      customPromptDraftRef.current = rawCustom
    }

    setFormData((prev) => {
      const loadedLlmModel = config.llm?.model || config.llmModel || prev.llmmodel
      let loadedLlmUrl = config.llm?.url || config.llmEndpoint || prev.llmurl
      if (loadedLlmUrl && loadedLlmUrl.includes('generativelanguage.googleapis.com') && loadedLlmModel) {
        loadedLlmUrl = `https://generativelanguage.googleapis.com/v1beta/models/${loadedLlmModel}:generateContent`
      }
      const loadedGemTtsModel = config.tts?.geminiModel || prev.geminittsmodel
      let loadedGemTtsUrl = config.tts?.geminiUrl || prev.geminittsurl
      if (loadedGemTtsUrl && loadedGemTtsUrl.includes('generativelanguage.googleapis.com') && loadedGemTtsModel) {
        loadedGemTtsUrl = `https://generativelanguage.googleapis.com/v1beta/models/${loadedGemTtsModel}:generateContent`
      }

      const incoming = {
        ssid: config.wifi?.ssid || config.wifiSSID || config.ssid || prev.ssid,
        pass: config.wifi?.password || config.wifiPassword || config.pass || prev.pass,
        llmkey: config.llm?.key || config.llmKey || prev.llmkey,
        ttskey: config.tts?.key || config.ttsKey || prev.ttskey,
        sttkey: config.stt?.key || config.sttKey || prev.sttkey,
        groqkey: config.llm?.groqKey || config.groqKey || prev.groqkey,
        groqsttkey: config.stt?.groqKey || config.groqSttKey || prev.groqsttkey,
        fishkey: config.tts?.fishKey || config.fishKey || prev.fishkey,
        geminittskey: config.tts?.geminiKey || prev.geminittskey,
        sttprovider: config.stt?.provider || config.sttProvider || prev.sttprovider,
        sttlang: config.stt?.lang || config.sttLang || prev.sttlang,
        stturl: config.stt?.url || config.sttEndpoint || prev.stturl,
        sttmodel: config.stt?.model || config.sttModel || prev.sttmodel,
        groqstturl: config.stt?.groqUrl || config.groqSttEndpoint || prev.groqstturl,
        groqsttmodel: config.stt?.groqModel || config.groqSttModel || prev.groqsttmodel,
        stt_trail_ms: config.sttVad?.trailingMs ?? prev.stt_trail_ms,
        stt_noise_k: config.sttVad?.noiseK ?? prev.stt_noise_k,
        stt_rel_k: config.sttVad?.relK ?? prev.stt_rel_k,
        stt_max_sil: config.sttVad?.maxSilenceMs ?? prev.stt_max_sil,
        ww_en: config.wakeWord?.enabled != null ? (config.wakeWord.enabled ? '1' : '0') : prev.ww_en,
        ww_model: config.wakeWord?.model != null ? String(config.wakeWord.model) : prev.ww_model,
        ww_cutoff: config.wakeWord?.cutoff ?? prev.ww_cutoff,
        ww_gain: config.wakeWord?.gain ?? prev.ww_gain,
        ww_spike: config.wakeWord?.spike != null ? (config.wakeWord.spike ? '1' : '0') : prev.ww_spike,
        fup_q: config.wakeWord?.listenOnQ != null ? (config.wakeWord.listenOnQ ? '1' : '0') : prev.fup_q,
        mic_mode: config.mic ? (config.mic.locked ? String(config.mic.slot ?? 0) : 'auto') : prev.mic_mode,
        llmprovider: config.llm?.provider || config.llmProvider || prev.llmprovider,
        replang: config.replyLang ?? prev.replang,
        chat_hist: config.maxChatHistory != null ? String(config.maxChatHistory) : prev.chat_hist,
        llmmodel: loadedLlmModel,
        llmurl: loadedLlmUrl,
        groqmodel: config.llm?.groqModel || config.groqModel || prev.groqmodel,
        groqurl: config.llm?.groqUrl || config.groqEndpoint || prev.groqurl,
        ttsprovider: config.tts?.provider || config.ttsProvider || prev.ttsprovider,
        ttsurl: config.tts?.url || config.ttsEndpoint || prev.ttsurl,
        ttsmodel: config.tts?.model || config.ttsModel || prev.ttsmodel,
        ttsvoice: config.tts?.voice || config.ttsVoice || prev.ttsvoice,
        tts_pace: config.tts?.pace ?? prev.tts_pace,
        fishurl: config.tts?.fishUrl || config.fishEndpoint || prev.fishurl,
        fishmodel: config.tts?.fishModel || config.fishModel || prev.fishmodel,
        fishvoice: config.tts?.fishVoice || config.fishVoice || prev.fishvoice,
        geminittsurl: loadedGemTtsUrl,
        geminittsmodel: loadedGemTtsModel,
        geminittsvoice: config.tts?.geminiVoice || prev.geminittsvoice,
        tch_snd: config.touch?.sound != null ? (config.touch.sound ? '1' : '0') : prev.tch_snd,
        tch_deb: config.touch?.deb ?? prev.tch_deb,
        face_tween: config.faceTweenMs ?? prev.face_tween,
        act_top_tap: config.touch?.topTap || prev.act_top_tap,
        act_top_dbl: config.touch?.topDbl || prev.act_top_dbl,
        act_top_tpl: config.touch?.topTpl || prev.act_top_tpl,
        act_top_hld: config.touch?.topHld || prev.act_top_hld,
        wthr_city: config.weather?.city || config.weatherCity || prev.wthr_city,
        wthr_lat: config.weather?.lat || config.weatherLat || prev.wthr_lat,
        wthr_lon: config.weather?.lon || config.weatherLon || prev.wthr_lon,
        mail_url: config.email?.url ?? prev.mail_url,
        mail_tok: config.email?.token ?? prev.mail_tok,
        music_url: config.musicUrl ?? prev.music_url,
        mail_alrt: config.email?.alerts != null ? (config.email.alerts ? '1' : '0') : prev.mail_alrt,
        mail_spk: config.email?.speak != null ? (config.email.speak ? '1' : '0') : prev.mail_spk,
        mail_mins: config.email?.mins != null ? String(config.email.mins) : prev.mail_mins,
        personality: config.personality || prev.personality,
        prompt: (() => {
          const loadedPersona = config.personality || prev.personality || 'friendly'
          const rawP = config.customPrompt ?? config.prompt ?? config.systemPrompt ?? prev.prompt
          if (loadedPersona === 'custom' && rawP) {
            return rawP
          }
          return getPersonalityMeta(loadedPersona)?.prompt || rawP
        })(),
        mem_name: config.memory?.name ?? config.ownerName ?? prev.mem_name,
        mem_friends: config.memory?.friends ?? prev.mem_friends
      }

      const next = { ...prev }
      Object.entries(incoming).forEach(([k, v]) => {
        const chosen = pick(k, v)
        if (chosen !== undefined) next[k] = chosen
      })
      return next
    })

    if (!dirtyFactsRef.current && config.memory?.facts && Array.isArray(config.memory.facts)) {
      setFacts(config.memory.facts)
    }
    setPendingFollowUp(config.memory?.followUp || '')
  }, [config])

  const handleChange = (e) => {
    const { name, value, type, checked } = e.target
    const val = type === 'checkbox' ? (checked ? '1' : '0') : value
    dirtyFieldsRef.current.add(name)
    setFormData((prev) => {
      const updated = { ...prev, [name]: val }
      if (name === 'prompt') {
        customPromptDraftRef.current = val
        updated.personality = 'custom'
        dirtyFieldsRef.current.add('personality')
      }
      if (name === 'llmmodel' && (!prev.llmurl || prev.llmurl.includes('generativelanguage.googleapis.com'))) {
        updated.llmurl = `https://generativelanguage.googleapis.com/v1beta/models/${val}:generateContent`
        dirtyFieldsRef.current.add('llmurl')
      }
      if (name === 'geminittsmodel' && (!prev.geminittsurl || prev.geminittsurl.includes('generativelanguage.googleapis.com'))) {
        updated.geminittsurl = `https://generativelanguage.googleapis.com/v1beta/models/${val}:generateContent`
        dirtyFieldsRef.current.add('geminittsurl')
      }
      if (name === 'ww_model') {
        updated.ww_cutoff = val === '1' ? 0.85 : 0.90
        dirtyFieldsRef.current.add('ww_cutoff')
      }
      return updated
    })
  }

  const handleSelectPersonality = async (modeId) => {
    const meta = getPersonalityMeta(modeId)
    if (formData.personality === 'custom' && formData.prompt) {
      customPromptDraftRef.current = formData.prompt
    }
    const nextPrompt = modeId === 'custom'
      ? (customPromptDraftRef.current || meta.prompt || formData.prompt)
      : (meta.prompt || formData.prompt)

    dirtyFieldsRef.current.add('personality')
    if (modeId === 'custom') {
      dirtyFieldsRef.current.add('prompt')
    } else {
      dirtyFieldsRef.current.delete('prompt')
    }
    setFormData((prev) => ({ ...prev, personality: modeId, prompt: nextPrompt }))

    if (onTriggerAction) {
      const res = await onTriggerAction(`/do?personality=${encodeURIComponent(modeId)}`)
      if (res && res.ok !== false) {
        dirtyFieldsRef.current.delete('personality')
        onToast?.(`Personality set to ${meta.label}!`)
        return
      }
    }
    onToast?.(`Selected ${meta.label} — tap Save to apply`)
  }

  const handleScanWifi = async () => {
    if (scanTimerRef.current) {
      clearTimeout(scanTimerRef.current)
      scanTimerRef.current = null
    }
    if (scanAbortRef.current) {
      scanAbortRef.current.abort()
    }
    const ctrl = new AbortController()
    scanAbortRef.current = ctrl
    setScanningWifi(true)

    const waitDelay = (ms) => new Promise((resolve) => {
      if (ctrl.signal.aborted) {
        resolve()
        return
      }
      const onAbort = () => {
        if (scanTimerRef.current) {
          clearTimeout(scanTimerRef.current)
          scanTimerRef.current = null
        }
        resolve()
      }
      ctrl.signal.addEventListener('abort', onAbort, { once: true })
      scanTimerRef.current = setTimeout(() => {
        ctrl.signal.removeEventListener('abort', onAbort)
        scanTimerRef.current = null
        resolve()
      }, ms)
    })

    try {
      let networks = null
      for (let attempt = 0; attempt < 6; attempt++) {
        if (ctrl.signal.aborted) return
        const reqCtrl = new AbortController()
        const onParentAbort = () => reqCtrl.abort()
        ctrl.signal.addEventListener('abort', onParentAbort, { once: true })
        const reqTimer = setTimeout(() => reqCtrl.abort(), 5000)

        let res
        try {
          res = await fetch(`${getBaseUrl()}/scan`, { signal: reqCtrl.signal })
        } finally {
          clearTimeout(reqTimer)
          ctrl.signal.removeEventListener('abort', onParentAbort)
        }

        if (ctrl.signal.aborted) return
        if (res.status === 202) {
          if (attempt < 5) {
            await waitDelay(1200)
            continue
          }
          onToast('Wi-Fi scan timed out — try again')
          return
        }
        if (!res.ok) throw new Error(`HTTP ${res.status}`)
        const data = await res.json()
        if (Array.isArray(data)) {
          networks = data
          break
        }
        onToast('Wi-Fi scan returned unexpected data')
        return
      }
      if (!ctrl.signal.aborted && networks) {
        setWifiNetworks(networks)
        onToast(`Found ${networks.length} Wi-Fi networks!`)
      }
    } catch {
      if (!ctrl.signal.aborted) {
        onToast('Wi-Fi scan failed')
      }
    } finally {
      if (scanAbortRef.current === ctrl) {
        scanAbortRef.current = null
        setScanningWifi(false)
      }
    }
  }

  const familyMembers = String(formData.mem_friends || '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean)

  const formatFamilyMember = (raw) => {
    const m = raw.match(/^(.+?)\s*\(([^)]+)\)\s*$/)
    return m ? { name: m[1].trim(), rel: m[2].trim(), raw } : { name: raw, rel: '', raw }
  }

  const resetFamilyDraft = () => {
    setEditingFamIdx(null)
    setNewFamName('')
    setNewFamRel('')
  }

  const handleEditFamily = (idx) => {
    if (editingFamIdx === idx) {
      resetFamilyDraft()
      return
    }
    const parsed = formatFamilyMember(familyMembers[idx] || '')
    setEditingFamIdx(idx)
    setNewFamName(parsed.name)
    setNewFamRel(parsed.rel)
  }

  const handleAddFamily = async () => {
    const name = newFamName.trim().replace(/,/g, '')
    const rel = newFamRel.trim().replace(/[(),]/g, '')
    if (!name) return
    const entry = rel ? `${name} (${rel})` : name
    const key = name.toLowerCase()
    const nextList = [...familyMembers]
    const existingIdx = (editingFamIdx !== null && editingFamIdx >= 0 && editingFamIdx < nextList.length)
      ? editingFamIdx
      : nextList.findIndex((item) => formatFamilyMember(item).name.toLowerCase() === key)

    if (existingIdx >= 0) nextList[existingIdx] = entry
    else nextList.push(entry)

    const updated = nextList.join(', ')
    if (onTriggerAction) {
      const res = await onTriggerAction('/do', { setfriends: updated })
      if (!res || res.ok === false) {
        onToast('Device offline — could not save family/friend.')
        return
      }
    }
    dirtyFieldsRef.current.add('mem_friends')
    setFormData((prev) => ({ ...prev, mem_friends: updated }))
    resetFamilyDraft()
    onToast(existingIdx >= 0 ? 'Updated family/friend!' : 'Added to family & friends!')
  }

  const handleRemoveFamily = async (idx) => {
    const updated = familyMembers.filter((_, i) => i !== idx).join(', ')
    if (onTriggerAction) {
      const res = await onTriggerAction('/do', { setfriends: updated })
      if (!res || res.ok === false) {
        onToast('Device offline — could not remove member.')
        return
      }
    }
    dirtyFieldsRef.current.add('mem_friends')
    setFormData((prev) => ({ ...prev, mem_friends: updated }))
    if (editingFamIdx !== null) resetFamilyDraft()
    onToast('Removed member!')
  }

  const handleAddFact = async () => {
    const txt = formData.new_mem.trim()
    if (!txt) return
    const strippedNew = txt.replace(/^\[\d{1,2}\s+[A-Za-z]{3}\]\s*/, '').toLowerCase()
    if (facts.some((f) => f.replace(/^\[\d{1,2}\s+[A-Za-z]{3}\]\s*/, '').toLowerCase() === strippedNew)) {
      onToast('Already in memory!')
      return
    }
    if (onTriggerAction) {
      const res = await onTriggerAction('/do', { addmem: txt })
      if (!res || res.ok === false) {
        onToast('Device offline — fact not saved.')
        return
      }
    }
    dirtyFactsRef.current = true
    dirtyFieldsRef.current.add('new_mem')
    setFacts((prev) => [...prev, txt])
    setFormData((prev) => ({ ...prev, new_mem: '' }))
    onToast('Fact saved to Kiwi memory!')
  }

  const handleDeleteFact = async (idx) => {
    if (onTriggerAction) {
      const res = await onTriggerAction('/do?delmem=' + idx)
      if (!res || res.ok === false) {
        onToast('Device offline — could not delete fact.')
        return
      }
    }
    dirtyFactsRef.current = true
    setFacts((prev) => prev.filter((_, i) => i !== idx))
    onToast('Fact removed!')
  }

  const handleClearFollowUp = async () => {
    if (onTriggerAction) {
      const res = await onTriggerAction('/do?clearfollowup=1')
      if (!res || res.ok === false) {
        onToast('Device offline — could not dismiss follow-up.')
        return
      }
    }
    setPendingFollowUp('')
    onToast('Follow-up dismissed!')
  }

  const handleClearAllMemory = async () => {
    if (!confirmClearMem) {
      setConfirmClearMem(true)
      if (clearMemTimerRef.current) clearTimeout(clearMemTimerRef.current)
      clearMemTimerRef.current = setTimeout(() => {
        setConfirmClearMem(false)
        clearMemTimerRef.current = null
      }, 4000)
      return
    }
    if (clearMemTimerRef.current) {
      clearTimeout(clearMemTimerRef.current)
      clearMemTimerRef.current = null
    }
    setConfirmClearMem(false)
    if (onTriggerAction) {
      const res = await onTriggerAction('/do?clearmem=1')
      if (!res || res.ok === false) {
        onToast('Device offline — memory was not cleared.')
        return
      }
    }
    resetFamilyDraft()
    dirtyFieldsRef.current.delete('mem_name')
    dirtyFieldsRef.current.delete('mem_friends')
    dirtyFieldsRef.current.delete('new_mem')
    dirtyFactsRef.current = false
    setFormData((prev) => ({ ...prev, mem_name: '', mem_friends: '', new_mem: '' }))
    setFacts([])
    setPendingFollowUp('')
    onToast('All diary memories cleared!')
  }

  const handleSubmit = async (e) => {
    e.preventDefault()
    if (!config) {
      onToast('Device configuration not loaded yet — check connection and try again.')
      return
    }
    setSaving(true)
    const payload = new URLSearchParams()
    Object.entries(formData).forEach(([k, v]) => {
      if (k === 'mic_mode') return
      payload.append(k, String(v))
    })
    if (formData.mic_mode === 'auto') {
      payload.append('micslot', '-1')
      payload.append('micslot_lock', '0')
    } else {
      payload.append('micslot', String(formData.mic_mode))
      payload.append('micslot_lock', '1')
    }
    payload.append('facts_present', '1')
    facts.forEach((f) => payload.append('facts[]', f))

    const oldSsid = config?.wifi?.ssid || config?.wifiSSID || config?.ssid || ''
    const oldPass = config?.wifi?.password || config?.wifiPassword || config?.pass || ''
    const nextSsid = String(formData.ssid || '').trim()
    const nextPass = String(formData.pass || '').trim()
    if (dirtyFieldsRef.current.has('pass') && nextPass === '') {
      payload.append('pass_clear', '1')
    }
    if (dirtyFieldsRef.current.has('mail_tok') && String(formData.mail_tok || '').trim() === '') {
      payload.append('mail_tok_clear', '1')
    }
    const isClearedWifiPass = Boolean(
      dirtyFieldsRef.current.has('pass') && nextPass === '' && oldPass && oldPass !== ''
    )
    const expectsReboot = Boolean(
      (nextSsid && nextSsid !== oldSsid) ||
      isClearedWifiPass ||
      (nextPass && nextPass !== oldPass && !/^(\*{4}|••••)/.test(nextPass))
    )

    try {
      await onSaveConfig(payload, expectsReboot)
      dirtyFieldsRef.current.clear()
      dirtyFactsRef.current = false
      if (formData.new_mem) {
        setFormData((prev) => ({ ...prev, new_mem: '' }))
      }
      setSaved(true)
      onToast('Configuration saved & applied successfully!')
      if (savedTimerRef.current) clearTimeout(savedTimerRef.current)
      savedTimerRef.current = setTimeout(() => {
        setSaved(false)
        savedTimerRef.current = null
      }, 3000)
    } catch {
      onToast('Failed to save configuration. Check device connection.')
    } finally {
      setSaving(false)
    }
  }

  const showTab = (tabId) => activeSection === 'all' || activeSection === tabId

  return (
    <form onSubmit={handleSubmit} style={{ display: 'flex', flexDirection: 'column', gap: '18px' }}>

      {/* Top Header Bar & Filter Tabs */}
      <div style={{ display: 'flex', flexDirection: 'column', gap: '12px' }}>
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '12px', flexWrap: 'wrap' }}>
          <h1 className="flux-main-title">System Settings</h1>
          <button
            type="submit"
            disabled={saving}
            className="flux-btn"
            style={{
              ...neutralBtnStyle,
              padding: '7px 14px',
              fontSize: '12px',
              fontWeight: 700,
              borderColor: 'var(--border-dark)'
            }}
          >
            {saved ? <CheckCircle2 size={14} /> : (saving ? <RefreshCw size={14} className="spin-fast" /> : <Save size={14} />)}
            <span>{saved ? 'Saved' : (saving ? 'Saving...' : 'Save')}</span>
          </button>
        </div>

        <div className="flux-chip-row">
          {SETTING_TABS.map((tab) => {
            const active = activeSection === tab.id
            return (
              <button
                key={tab.id}
                type="button"
                className="flux-hit-btn"
                onClick={() => setActiveSection(tab.id)}
                style={{
                  padding: '6px 13px',
                  borderRadius: '999px',
                  fontSize: '12px',
                  fontWeight: active ? 700 : 600,
                  fontFamily: 'inherit',
                  whiteSpace: 'nowrap',
                  flexShrink: 0,
                  cursor: 'pointer',
                  background: active ? 'var(--card-muted)' : 'var(--card-white)',
                  color: active ? 'var(--text-dark)' : 'var(--text-muted)',
                  border: active ? '1px solid var(--border-dark)' : '1px solid var(--border-light)',
                  transition: 'all 0.14s ease'
                }}
              >
                {tab.lbl}
              </button>
            )
          })}
        </div>
      </div>

      {/* ================= CARD 1: WI-FI & LOCAL NETWORK SETUP ================= */}
      {showTab('network') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <Wifi size={16} />
              <span>Wi-Fi</span>
            </span>
            <Tooltip title="Scan Networks">
              <button
                type="button"
                onClick={handleScanWifi}
                disabled={scanningWifi}
                className="flux-btn"
                style={{ ...neutralBtnStyle, padding: '6px 13px', fontSize: '11.5px' }}
              >
                <RefreshCw size={12} className={scanningWifi ? 'spin-fast' : ''} />
                <span>{scanningWifi ? 'Scanning...' : 'Scan'}</span>
              </button>
            </Tooltip>
          </div>

          {wifiNetworks.length > 0 && (
            <div style={{ ...subPanelStyle, marginBottom: '14px', display: 'flex', flexDirection: 'column', gap: '8px' }}>
              <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
                <span style={{ fontSize: '10.5px', fontWeight: 700, color: 'var(--text-muted)' }}>
                  DETECTED 2.4GHz NETWORKS
                </span>
                <button
                  type="button"
                  onClick={() => setWifiNetworks([])}
                  style={{
                    background: 'transparent',
                    border: 'none',
                    color: 'var(--text-muted)',
                    cursor: 'pointer',
                    padding: 0,
                    minWidth: '44px',
                    minHeight: '44px',
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'center'
                  }}
                  aria-label="Clear scan results"
                >
                  <X size={13} />
                </button>
              </div>
              <div style={{ display: 'flex', gap: '6px', flexWrap: 'wrap' }}>
                {(() => {
                  const seenWifi = new Map()
                  return wifiNetworks.map((net) => {
                    const keyBase = `${net.ssid || 'hidden'}`
                    const n = (seenWifi.get(keyBase) || 0) + 1
                    seenWifi.set(keyBase, n)
                    return (
                      <button
                        key={`${keyBase}#${n}`}
                        type="button"
                        onClick={() => {
                          dirtyFieldsRef.current.add('ssid')
                          setFormData((prev) => ({ ...prev, ssid: net.ssid }))
                        }}
                        className="flux-btn flux-hit-btn"
                        style={{
                          padding: '5px 11px',
                          fontSize: '11.5px',
                          borderRadius: '999px',
                          background: net.ssid === formData.ssid ? 'var(--card-muted)' : 'var(--card-white)',
                          color: 'var(--text-dark)',
                          border: net.ssid === formData.ssid ? '1px solid var(--border-dark)' : '1px solid var(--border-light)'
                        }}
                      >
                        <span>{net.ssid}</span>
                        <span style={{ fontSize: '10px', color: 'var(--text-muted)' }}>({net.rssi} dBm)</span>
                      </button>
                    )
                  })
                })()}
              </div>
            </div>
          )}

          <div className="flux-grid-2">
            <div>
              <label htmlFor="cfg-ssid" style={fieldLabelStyle}>WI-FI NETWORK (SSID) *</label>
              <input
                id="cfg-ssid"
                type="text"
                name="ssid"
                value={formData.ssid}
                onChange={handleChange}
                autoComplete="off"
                maxLength={32}
                placeholder="Your 2.4GHz Wi-Fi Name"
                className="flux-field-input"
              />
            </div>

            <div>
              <label htmlFor="cfg-pass" style={fieldLabelStyle}>WI-FI PASSWORD</label>
              <div style={{ position: 'relative' }}>
                <input
                  id="cfg-pass"
                  type={showPass ? 'text' : 'password'}
                  name="pass"
                  value={formData.pass}
                  onChange={handleChange}
                  autoComplete="new-password"
                  maxLength={63}
                  placeholder="Enter password"
                  className="flux-field-input"
                  style={{ paddingRight: '44px' }}
                />
                <PasswordEyeBtn
                  visible={showPass}
                  onClick={() => setShowPass(!showPass)}
                  label={showPass ? 'Hide password' : 'Show password'}
                />
              </div>
            </div>
          </div>

          {savedWifis.length > 0 && (
            <div style={{ marginTop: '12px', paddingTop: '10px', borderTop: '1px solid var(--border-light)' }}>
              <div style={{ fontSize: '10.5px', fontWeight: 700, color: 'var(--text-muted)', letterSpacing: '0.04em', marginBottom: '6px' }}>
                SAVED WI-FI NETWORKS (AUTO-SWITCH · UP TO 3)
              </div>
              <div style={{ display: 'flex', flexWrap: 'wrap', gap: '6px' }}>
                {savedWifis.map((s, idx) => (
                  <span
                    key={s + idx}
                    style={{
                      display: 'inline-flex',
                      alignItems: 'center',
                      gap: '6px',
                      padding: '4px 10px',
                      borderRadius: '999px',
                      fontSize: '11.5px',
                      fontWeight: idx === 0 ? 700 : 600,
                      background: idx === 0 ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-muted)',
                      color: idx === 0 ? '#0EA5E9' : 'var(--text-dark)',
                      border: idx === 0 ? '1px solid rgba(14, 165, 233, 0.4)' : '1px solid var(--border-light)'
                    }}
                  >
                    <span>{idx === 0 ? '★ ' : ''}{s}</span>
                    <button
                      type="button"
                      title="Remove saved Wi-Fi"
                      onClick={async () => {
                        try {
                          const base = typeof getBaseUrl === 'function' ? getBaseUrl() : ''
                          let tok = config?.csrfToken || ''
                          if (!tok) {
                            const cr = await fetch(`${base}/csrf`)
                            const cd = await cr.json().catch(() => ({}))
                            tok = cd?.csrf || cd?.csrfToken || ''
                          }
                          const postRemove = async (csrfTok) => {
                            const fd = new URLSearchParams({ idx: String(idx) })
                            const headers = csrfTok ? { 'X-CSRF-Token': csrfTok } : {}
                            return fetch(`${base}/api/wifi/remove`, { method: 'POST', headers, body: fd })
                          }
                          let r = await postRemove(tok)
                          if (r.status === 403) {
                            const cr = await fetch(`${base}/csrf`)
                            const cd = await cr.json().catch(() => ({}))
                            const freshTok = cd?.csrf || cd?.csrfToken || ''
                            if (freshTok) r = await postRemove(freshTok)
                          }
                          const data = await r.json().catch(() => ({}))
                          if (data.ok && Array.isArray(data.saved)) {
                            setSavedWifis(data.saved)
                            onToast?.(`Removed "${s}" from saved Wi-Fi list`)
                          } else {
                            onToast?.(data.error || 'Could not remove saved Wi-Fi', 'error')
                          }
                        } catch {
                          onToast?.('Failed to reach Kiwi', 'error')
                        }
                      }}
                      style={{
                        border: 'none',
                        background: 'transparent',
                        color: 'var(--text-muted)',
                        cursor: 'pointer',
                        padding: 0,
                        fontSize: '13px',
                        lineHeight: 1
                      }}
                    >
                      ×
                    </button>
                  </span>
                ))}
              </div>
            </div>
          )}
        </div>
      )}

      {/* ================= CARD 2: CLOUD API KEYS & CREDENTIALS ================= */}
      {showTab('network') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <Key size={16} />
              <span>API Keys</span>
            </span>
            <label className="flux-toggle flux-toggle-sm">
              <input
                type="checkbox"
                checked={showAllKeys}
                onChange={(e) => setShowAllKeys(e.target.checked)}
              />
              <span className="flux-toggle-slider" />
              <span style={{ fontSize: '11.5px', fontWeight: 600, color: 'var(--text-muted)' }}>
                Show All
              </span>
            </label>
          </div>

          <div className="flux-grid-autofit">
            {API_KEY_FIELDS.map((field) => {
              const isVisible = showAllKeys || Boolean(revealedKeys[field.name])
              return (
                <div key={field.name}>
                  <label htmlFor={`cfg-${field.name}`} style={fieldLabelStyle}>{field.label}</label>
                  <div style={{ position: 'relative' }}>
                    <input
                      id={`cfg-${field.name}`}
                      type={isVisible ? 'text' : 'password'}
                      name={field.name}
                      value={formData[field.name]}
                      onChange={handleChange}
                      maxLength={200}
                      placeholder={field.placeholder}
                      className="flux-field-input"
                      style={{
                        paddingRight: '44px',
                        fontFamily: isVisible ? 'monospace' : 'inherit',
                        fontSize: isVisible ? '12px' : '13px'
                      }}
                    />
                    <PasswordEyeBtn
                      visible={isVisible}
                      onClick={() => setRevealedKeys((prev) => ({ ...prev, [field.name]: !prev[field.name] }))}
                      label={`${isVisible ? 'Hide' : 'Show'} ${field.label}`}
                    />
                  </div>
                </div>
              )
            })}
          </div>
        </div>
      )}

      {/* ================= CARD 3: SPEECH-TO-TEXT (STT) ================= */}
      {showTab('voice') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <Mic size={16} />
              <span>Speech-to-Text (STT)</span>
            </span>
          </div>

          <div className="flux-grid-2" style={{ marginBottom: '14px' }}>
            <div>
              <label htmlFor="cfg-sttprovider" style={fieldLabelStyle}>STT PROVIDER</label>
              <FluxSelect
                id="cfg-sttprovider"
                name="sttprovider"
                value={formData.sttprovider}
                onChange={handleChange}
                options={STT_PROVIDER_OPTIONS}
              />
            </div>

            <div>
              <label htmlFor="cfg-sttlang" style={fieldLabelStyle}>STT LANGUAGE</label>
              <FluxSelect
                id="cfg-sttlang"
                name="sttlang"
                value={formData.sttlang}
                onChange={handleChange}
                options={STT_LANG_OPTIONS}
              />
            </div>
          </div>

          <div style={{ ...subPanelStyle, marginBottom: '12px' }}>
            {formData.sttprovider === 'sarvam' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Sarvam AI Settings</h3>
                <div className="flux-grid-2">
                  <div>
                    <label htmlFor="cfg-stturl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-stturl"
                      type="url"
                      name="stturl"
                      value={formData.stturl}
                      onChange={handleChange}
                      placeholder="https://api.sarvam.ai/speech-to-text"
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                  <div>
                    <label htmlFor="cfg-sttmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-sttmodel" name="sttmodel" value={formData.sttmodel} onChange={handleChange} options={STT_SARVAM_MODELS} />
                  </div>
                </div>
              </div>
            )}

            {formData.sttprovider === 'groq' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Groq Whisper Settings</h3>
                <div className="flux-grid-2">
                  <div>
                    <label htmlFor="cfg-groqstturl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-groqstturl"
                      type="url"
                      name="groqstturl"
                      value={formData.groqstturl}
                      onChange={handleChange}
                      placeholder="https://api.groq.com/openai/v1/audio/transcriptions"
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                  <div>
                    <label htmlFor="cfg-groqsttmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-groqsttmodel" name="groqsttmodel" value={formData.groqsttmodel} onChange={handleChange} options={STT_GROQ_MODELS} />
                  </div>
                </div>
              </div>
            )}
          </div>

          <div style={{ ...subPanelStyle, marginBottom: '12px' }}>
            <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '10px', marginBottom: '12px', flexWrap: 'wrap' }}>
              <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', margin: 0 }}>
                Microphone &amp; Wake-Word Sensitivity
              </h3>
              <label className="flux-toggle flux-toggle-sm" style={{ margin: 0, '--toggle-accent': '#0EA5E9' }}>
                <input
                  type="checkbox"
                  name="ww_en"
                  checked={formData.ww_en === '1'}
                  onChange={handleChange}
                />
                <span className="flux-toggle-slider" />
                <span style={{ fontSize: '11.5px', fontWeight: 700, color: formData.ww_en === '1' ? '#0EA5E9' : 'var(--text-muted)' }}>
                  Wake Word {formData.ww_en === '1' ? 'ON' : 'OFF'}
                </span>
              </label>
            </div>
            <div style={{ marginBottom: '12px' }}>
              <span style={{ ...fieldLabelStyle, display: 'block', marginBottom: '6px', fontWeight: 600 }}>Wake Word Phrase (ww_model)</span>
              <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: '8px' }}>
                {WAKE_WORD_MODEL_OPTIONS.map((opt) => {
                  const active = String(formData.ww_model) === opt.val
                  return (
                    <button
                      key={opt.val}
                      type="button"
                      className="flux-hit-btn"
                      onClick={() => handleChange({ target: { name: 'ww_model', value: opt.val, type: 'button' } })}
                      style={{
                        padding: '8px 10px',
                        borderRadius: '11px',
                        fontSize: '11.5px',
                        fontWeight: 700,
                        fontFamily: 'inherit',
                        cursor: 'pointer',
                        background: active ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-white)',
                        color: active ? '#0EA5E9' : 'var(--text-muted)',
                        border: active ? '1px solid rgba(14, 165, 233, 0.45)' : '1px solid var(--border-light)',
                        transition: 'all 0.14s ease'
                      }}
                    >
                      {opt.val === '1' ? 'Kiwi' : 'Alexa'}
                    </button>
                  )
                })}
              </div>
            </div>
            <div className="flux-grid-2" style={{ gap: '14px', marginBottom: '12px' }}>
              <div>
                <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '11.5px', marginBottom: '6px' }}>
                  <span style={{ fontWeight: 600, color: 'var(--text-muted)' }}>Mic Boost Gain (ww_gain)</span>
                  <strong style={{ color: 'var(--text-dark)', fontVariantNumeric: 'tabular-nums' }}>
                    {Number(formData.ww_gain).toFixed(1)}x
                  </strong>
                </div>
                <WakeSlider
                  value={Number(formData.ww_gain)}
                  min={1}
                  max={16}
                  step={0.5}
                  bars={32}
                  height={44}
                  restHeight={10}
                  gap={3}
                  fillColor="#10B981"
                  trackColor="var(--slider-track)"
                  crestColor="#34D399"
                  onChange={(v) => {
                    dirtyFieldsRef.current.add('ww_gain')
                    setFormData((prev) => ({ ...prev, ww_gain: Math.round(v * 2) / 2 }))
                  }}
                  ariaLabel="Wake Word Gain"
                />
              </div>

              <div>
                <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '11.5px', marginBottom: '6px' }}>
                  <span style={{ fontWeight: 600, color: 'var(--text-muted)' }}>Wake Threshold (ww_cutoff)</span>
                  <strong style={{ color: 'var(--text-dark)', fontVariantNumeric: 'tabular-nums' }}>
                    {Number(formData.ww_cutoff).toFixed(2)}
                  </strong>
                </div>
                <WakeSlider
                  value={Number(formData.ww_cutoff)}
                  min={0.5}
                  max={0.99}
                  step={0.01}
                  bars={32}
                  height={44}
                  restHeight={10}
                  gap={3}
                  fillColor="var(--slider-fill)"
                  trackColor="var(--slider-track)"
                  crestColor="var(--accent-lime)"
                  onChange={(v) => {
                    dirtyFieldsRef.current.add('ww_cutoff')
                    setFormData((prev) => ({ ...prev, ww_cutoff: Number(v.toFixed(2)) }))
                  }}
                  ariaLabel="Wake Word Cutoff"
                />
              </div>
            </div>

            <div className="flux-grid-2" style={{ alignItems: 'center', gap: '12px' }}>
              <div>
                <label htmlFor="cfg-mic_mode" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Microphone Channel (micslot)</label>
                <FluxSelect id="cfg-mic_mode" name="mic_mode" value={formData.mic_mode} onChange={handleChange} options={MIC_MODE_OPTIONS} />
              </div>

              <div style={{ paddingTop: '14px', display: 'flex', flexDirection: 'column', gap: '10px' }}>
                <label className="flux-toggle" style={{ '--toggle-accent': '#0EA5E9' }}>
                  <input
                    type="checkbox"
                    name="fup_q"
                    checked={formData.fup_q === '1'}
                    onChange={handleChange}
                  />
                  <span className="flux-toggle-slider" />
                  <span style={{ fontSize: '12px', fontWeight: 700, color: 'var(--text-dark)' }}>
                    Listen on ? (4s Follow-up)
                  </span>
                </label>

                <label className="flux-toggle" style={{ '--toggle-accent': '#F59E0B' }}>
                  <input
                    type="checkbox"
                    name="ww_spike"
                    checked={formData.ww_spike === '1'}
                    onChange={handleChange}
                  />
                  <span className="flux-toggle-slider" />
                  <span style={{ fontSize: '12px', fontWeight: 700, color: 'var(--text-dark)' }}>
                    Secondary Spike Trigger (ww_spike)
                  </span>
                </label>
              </div>
            </div>
          </div>

          <div style={subPanelStyle}>
            <button
              type="button"
              onClick={() => setShowVad(!showVad)}
              style={{
                width: '100%',
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'space-between',
                gap: '8px',
                background: 'transparent',
                border: 'none',
                padding: 0,
                cursor: 'pointer',
                color: 'var(--text-dark)',
                fontFamily: 'inherit'
              }}
            >
              <span style={{ fontSize: '12.5px', fontWeight: 700 }}>Adaptive Voice Detection (VAD)</span>
              <span style={{ display: 'inline-flex', alignItems: 'center', gap: '6px', fontSize: '11px', color: 'var(--text-muted)', fontWeight: 600 }}>
                <span>{formData.stt_trail_ms} ms</span>
                <ChevronDown
                  size={14}
                  style={{ transform: showVad ? 'rotate(180deg)' : 'rotate(0deg)', transition: 'transform 0.16s ease' }}
                />
              </span>
            </button>

            {showVad && (
              <div className="flux-grid-2" style={{ gap: '14px', marginTop: '12px', paddingTop: '12px', borderTop: '1px solid var(--border-light)' }}>
                {VAD_FIELDS.map((v) => {
                  const numVal = Number(formData[v.name])
                  const dispVal = v.decimals > 0 ? numVal.toFixed(v.decimals) : Math.round(numVal)
                  return (
                    <div key={v.name}>
                      <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '11.5px', marginBottom: '6px', gap: '6px' }}>
                        <span style={{ fontWeight: 600, color: 'var(--text-muted)' }}>{v.label}</span>
                        <strong style={{ color: 'var(--text-dark)', fontVariantNumeric: 'tabular-nums', whiteSpace: 'nowrap' }}>
                          {dispVal}{v.unit ? ` ${v.unit}` : ''}
                        </strong>
                      </div>
                      <WakeSlider
                        value={numVal}
                        min={v.min}
                        max={v.max}
                        step={v.step}
                        bars={32}
                        height={44}
                        restHeight={10}
                        gap={3}
                        fillColor="var(--slider-fill)"
                        trackColor="var(--slider-track)"
                        crestColor="#38BDF8"
                        onChange={(nextVal) => {
                          const normalized = v.decimals > 0 ? Number(nextVal.toFixed(v.decimals)) : Math.round(nextVal)
                          dirtyFieldsRef.current.add(v.name)
                          setFormData((prev) => ({ ...prev, [v.name]: normalized }))
                        }}
                        ariaLabel={v.label}
                      />
                      <span style={{ fontSize: '10px', color: 'var(--text-muted)', display: 'block', marginTop: '4px' }}>{v.hint}</span>
                    </div>
                  )
                })}
              </div>
            )}
          </div>
        </div>
      )}

      {/* ================= CARD 4: AI INTELLIGENCE (LLM) ================= */}
      {showTab('voice') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <Brain size={16} />
              <span>AI Intelligence (LLM)</span>
            </span>
          </div>

          <div className="flux-grid-2" style={{ marginBottom: '14px' }}>
            <div>
              <label htmlFor="cfg-llmprovider" style={fieldLabelStyle}>LLM PROVIDER</label>
              <FluxSelect
                id="cfg-llmprovider"
                name="llmprovider"
                value={formData.llmprovider}
                onChange={handleChange}
                options={LLM_PROVIDER_OPTIONS}
              />
            </div>

            <div>
              <label htmlFor="cfg-replang" style={fieldLabelStyle}>REPLY LANGUAGE (replyLang)</label>
              <FluxSelect
                id="cfg-replang"
                name="replang"
                value={formData.replang}
                onChange={handleChange}
                options={REPLY_LANG_OPTIONS}
              />
            </div>

            <div style={{ gridColumn: '1 / -1' }}>
              <label htmlFor="cfg-chat-hist" style={fieldLabelStyle}>CONVERSATION MEMORY TURNS (2MB PSRAM)</label>
              <FluxSelect
                id="cfg-chat-hist"
                name="chat_hist"
                value={String(formData.chat_hist)}
                onChange={handleChange}
                options={CHAT_HIST_OPTIONS}
              />
            </div>
          </div>

          <div style={subPanelStyle}>
            {formData.llmprovider === 'gemini' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Gemini Model &amp; Settings</h3>
                <div className="flux-grid-2">
                  <div>
                    <label htmlFor="cfg-llmmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-llmmodel" name="llmmodel" value={formData.llmmodel} onChange={handleChange} options={LLM_GEMINI_MODELS} />
                  </div>
                  <div>
                    <label htmlFor="cfg-llmurl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-llmurl"
                      type="url"
                      name="llmurl"
                      value={formData.llmurl}
                      onChange={handleChange}
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                </div>
              </div>
            )}

            {formData.llmprovider === 'groq' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Groq Model &amp; Settings</h3>
                <div className="flux-grid-2">
                  <div>
                    <label htmlFor="cfg-groqmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-groqmodel" name="groqmodel" value={formData.groqmodel} onChange={handleChange} options={LLM_GROQ_MODELS} />
                  </div>
                  <div>
                    <label htmlFor="cfg-groqurl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-groqurl"
                      type="url"
                      name="groqurl"
                      value={formData.groqurl}
                      onChange={handleChange}
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                </div>
              </div>
            )}
          </div>
        </div>
      )}

      {/* ================= CARD 5: TEXT-TO-SPEECH (TTS) ================= */}
      {showTab('voice') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <Volume2 size={16} />
              <span>Text-to-Speech (TTS)</span>
            </span>
          </div>

          <div style={{ marginBottom: '14px' }}>
            <label htmlFor="cfg-ttsprovider" style={fieldLabelStyle}>TTS PROVIDER</label>
            <FluxSelect
              id="cfg-ttsprovider"
              name="ttsprovider"
              value={formData.ttsprovider}
              onChange={handleChange}
              options={TTS_PROVIDER_OPTIONS}
            />
          </div>

          <div style={subPanelStyle}>
            {formData.ttsprovider === 'sarvam' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Sarvam TTS Settings</h3>
                <div className="flux-grid-autofit">
                  <div>
                    <label htmlFor="cfg-ttsurl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-ttsurl"
                      type="url"
                      name="ttsurl"
                      value={formData.ttsurl}
                      onChange={handleChange}
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                  <div>
                    <label htmlFor="cfg-ttsmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-ttsmodel" name="ttsmodel" value={formData.ttsmodel} onChange={handleChange} options={TTS_SARVAM_MODELS} />
                  </div>
                  <div>
                    <label htmlFor="cfg-ttsvoice" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Voice / Speaker</label>
                    <FluxSelect id="cfg-ttsvoice" name="ttsvoice" value={formData.ttsvoice} onChange={handleChange} options={TTS_SARVAM_VOICES} />
                  </div>
                </div>

                {/* Sarvam Voice Speed (Pace: 0.75x - 1.35x) */}
                <div style={{ marginTop: '14px', paddingTop: '12px', borderTop: '1px solid var(--border-light)' }}>
                  <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: '8px', gap: '8px', flexWrap: 'wrap' }}>
                    <span style={{ fontSize: '12px', fontWeight: 600, color: 'var(--text-muted)' }}>
                      Voice Speed (Pace):{' '}
                      <strong style={{ color: 'var(--text-dark)', fontVariantNumeric: 'tabular-nums' }}>
                        {Number(formData.tts_pace ?? 1.0).toFixed(2)}x
                      </strong>
                    </span>
                    <div style={{ display: 'flex', alignItems: 'center', gap: '5px', flexWrap: 'wrap' }}>
                      {[
                        { val: 0.85, lbl: 'Slow 0.85x' },
                        { val: 1.0, lbl: 'Normal 1.0x' },
                        { val: 1.15, lbl: 'Brisk 1.15x' },
                        { val: 1.25, lbl: 'Fast 1.25x' }
                      ].map((preset) => {
                        const active = Math.abs(Number(formData.tts_pace ?? 1.0) - preset.val) < 0.02
                        return (
                          <button
                            key={preset.val}
                            type="button"
                            onClick={async () => {
                              dirtyFieldsRef.current.add('tts_pace')
                              setFormData((prev) => ({ ...prev, tts_pace: preset.val }))
                              if (onTriggerAction) {
                                const res = await onTriggerAction(`/do?tts_pace=${preset.val.toFixed(2)}`)
                                if (res && res.ok !== false) {
                                  dirtyFieldsRef.current.delete('tts_pace')
                                  onToast?.(`Voice speed set to ${preset.val.toFixed(2)}x`)
                                }
                              }
                            }}
                            style={{
                              padding: '2px 8px',
                              borderRadius: '999px',
                              fontSize: '10.5px',
                              fontWeight: active ? 700 : 600,
                              fontFamily: 'inherit',
                              cursor: 'pointer',
                              background: active ? 'rgba(14, 165, 233, 0.14)' : 'var(--card-white)',
                              border: active ? '1px solid #0EA5E9' : '1px solid var(--border-light)',
                              color: active ? '#0284C7' : 'var(--text-muted)'
                            }}
                          >
                            {preset.lbl}
                          </button>
                        )
                      })}
                    </div>
                  </div>
                  <WakeSlider
                    value={Number(formData.tts_pace ?? 1.0)}
                    min={0.75}
                    max={1.35}
                    step={0.05}
                    bars={25}
                    height={42}
                    restHeight={10}
                    gap={4}
                    fillColor="#0EA5E9"
                    trackColor="var(--slider-track)"
                    crestColor="#38BDF8"
                    onChange={(v) => {
                      const snapped = Math.round(Number(v) * 20) / 20
                      dirtyFieldsRef.current.add('tts_pace')
                      setFormData((prev) => ({ ...prev, tts_pace: snapped }))
                    }}
                    onCommit={async (v) => {
                      const snapped = Math.round(Number(v) * 20) / 20
                      if (onTriggerAction) {
                        const res = await onTriggerAction(`/do?tts_pace=${snapped.toFixed(2)}`)
                        if (res && res.ok !== false) {
                          dirtyFieldsRef.current.delete('tts_pace')
                          onToast?.(`Voice speed set to ${snapped.toFixed(2)}x`)
                        }
                      }
                    }}
                    ariaLabel="Sarvam Voice Speed Pace"
                  />
                </div>
              </div>
            )}

            {formData.ttsprovider === 'fish' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Fish Audio Settings</h3>
                <div className="flux-grid-autofit">
                  <div>
                    <label htmlFor="cfg-fishurl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-fishurl"
                      type="url"
                      name="fishurl"
                      value={formData.fishurl}
                      onChange={handleChange}
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                  <div>
                    <label htmlFor="cfg-fishmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-fishmodel" name="fishmodel" value={formData.fishmodel} onChange={handleChange} options={TTS_FISH_MODELS} />
                  </div>
                  <div>
                    <label htmlFor="cfg-fishvoice-sel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Voice / Reference ID</label>
                    <FluxSelect
                      id="cfg-fishvoice-sel"
                      name="fishvoice_select"
                      value={
                        customFishVoice
                          ? '__custom__'
                          : (TTS_FISH_VOICES.some((v) => v.val === formData.fishvoice && v.val !== '__custom__' && v.val !== '')
                            ? formData.fishvoice
                            : (formData.fishvoice === 'default' || !formData.fishvoice ? '' : '__custom__'))
                      }
                      onChange={(e) => {
                        const sel = e.target.value
                        if (sel === '__custom__' || sel === 'custom') {
                          setCustomFishVoice(true)
                        } else {
                          setCustomFishVoice(false)
                          handleChange({ target: { name: 'fishvoice', value: sel } })
                        }
                      }}
                      options={TTS_FISH_VOICES}
                    />

                    {TTS_FISH_VOICES.some((v) => v.val === formData.fishvoice && v.val !== '' && v.val !== '__custom__') && !customFishVoice && (
                      <div style={{
                        marginTop: '6px',
                        fontSize: '10px',
                        fontFamily: 'monospace',
                        color: 'var(--text-muted)',
                        display: 'flex',
                        alignItems: 'center',
                        gap: '4px',
                        wordBreak: 'break-all'
                      }}>
                        <span style={{ fontWeight: 700 }}>ID:</span>
                        <span style={{
                          color: 'var(--text-dark)',
                          background: 'var(--card-muted)',
                          padding: '1px 6px',
                          borderRadius: '4px',
                          border: '1px solid var(--border-light)'
                        }}>
                          {formData.fishvoice}
                        </span>
                      </div>
                    )}

                    {(customFishVoice || (!TTS_FISH_VOICES.some((v) => v.val === formData.fishvoice) && formData.fishvoice && formData.fishvoice !== 'default')) && (
                      <div style={{ marginTop: '8px' }}>
                        <input
                          type="text"
                          name="fishvoice"
                          value={formData.fishvoice === 'default' ? '' : formData.fishvoice}
                          onChange={handleChange}
                          placeholder="Paste 32-character reference ID hex..."
                          className="flux-field-input flux-field-input-card"
                          style={{ fontFamily: 'monospace', fontSize: '11.5px' }}
                        />
                      </div>
                    )}
                  </div>
                </div>
              </div>
            )}

            {formData.ttsprovider === 'gemini' && (
              <div>
                <h3 style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)', marginBottom: '10px' }}>Google Gemini TTS Settings</h3>
                <div className="flux-grid-autofit">
                  <div>
                    <label htmlFor="cfg-geminittsurl" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Endpoint</label>
                    <input
                      id="cfg-geminittsurl"
                      type="url"
                      name="geminittsurl"
                      value={formData.geminittsurl}
                      onChange={handleChange}
                      className="flux-field-input flux-field-input-card"
                    />
                  </div>
                  <div>
                    <label htmlFor="cfg-geminittsmodel" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Model</label>
                    <FluxSelect id="cfg-geminittsmodel" name="geminittsmodel" value={formData.geminittsmodel} onChange={handleChange} options={TTS_GEMINI_MODELS} />
                  </div>
                  <div>
                    <label htmlFor="cfg-geminittsvoice" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Voice</label>
                    <FluxSelect id="cfg-geminittsvoice" name="geminittsvoice" value={formData.geminittsvoice} onChange={handleChange} options={TTS_GEMINI_VOICES} />
                  </div>
                </div>
                <p style={{ fontSize: '11px', color: 'var(--text-muted)', marginTop: '8px' }}>
                  Uses your Google Gemini API key automatically unless Gemini TTS API is set above.
                </p>
              </div>
            )}
          </div>
        </div>
      )}

      {/* ================= CARD 6: CAPACITIVE TOUCH MAPPING & GESTURES ================= */}
      {showTab('touch') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <Hand size={16} />
              <span>Touch &amp; Gestures</span>
            </span>
            <label className="flux-toggle flux-toggle-sm">
              <input
                type="checkbox"
                name="tch_snd"
                checked={formData.tch_snd === '1'}
                onChange={handleChange}
              />
              <span className="flux-toggle-slider" />
              <span style={{ fontSize: '11.5px', fontWeight: 700, color: 'var(--text-dark)', whiteSpace: 'nowrap' }}>
                Touch Sound
              </span>
            </label>
          </div>

          <div className="flux-grid-2" style={{ marginBottom: '16px', gap: '14px' }}>
            <div>
              <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '12px', marginBottom: '8px' }}>
                <span style={{ fontWeight: 600, color: 'var(--text-muted)' }}>
                  Debounce Sensitivity: <strong style={{ color: 'var(--text-dark)' }}>{formData.tch_deb} ms</strong>
                </span>
              </div>
              <WakeSlider
                value={Number(formData.tch_deb || 50)}
                min={10}
                max={150}
                step={5}
                bars={34}
                height={46}
                restHeight={10}
                gap={4}
                fillColor="var(--slider-fill)"
                trackColor="var(--slider-track)"
                crestColor="var(--accent-lime)"
                onChange={(v) => {
                  dirtyFieldsRef.current.add('tch_deb')
                  setFormData((prev) => ({ ...prev, tch_deb: v }))
                }}
                ariaLabel="Touch Debounce Filter"
              />
            </div>

            <div>
              <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '12px', marginBottom: '8px' }}>
                <span style={{ fontWeight: 600, color: 'var(--text-muted)' }}>
                  Eye Tween Speed (faceTweenMs):{' '}
                  <strong style={{ color: 'var(--text-dark)' }}>
                    {Number(formData.face_tween) === 0 ? '0 ms (Instant)' : `${formData.face_tween} ms`}
                  </strong>
                </span>
              </div>
              <WakeSlider
                value={Number(formData.face_tween ?? 220)}
                min={0}
                max={800}
                step={20}
                bars={34}
                height={46}
                restHeight={10}
                gap={4}
                fillColor="#0EA5E9"
                trackColor="var(--slider-track)"
                crestColor="#38BDF8"
                onChange={(v) => {
                  dirtyFieldsRef.current.add('face_tween')
                  setFormData((prev) => ({ ...prev, face_tween: Math.round(v) }))
                }}
                ariaLabel="OLED Eye Tween Duration"
              />
            </div>
          </div>

          <div style={{ ...subPanelStyle, display: 'flex', flexDirection: 'column', gap: '12px' }}>
            <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: '8px', flexWrap: 'wrap' }}>
              <span style={{ fontSize: '12.5px', fontWeight: 700, color: 'var(--text-dark)' }}>Top Head Sensor (GPIO 12)</span>
              <span style={{
                fontSize: '10px',
                fontWeight: 700,
                padding: '2px 8px',
                borderRadius: '999px',
                background: 'rgba(14, 165, 233, 0.12)',
                color: '#0284C7',
                border: '1px solid rgba(14, 165, 233, 0.25)'
              }}>
                1-Sensor Mode
              </span>
            </div>
            <div className="flux-grid-2" style={{ gap: '12px' }}>
              {TOP_TOUCH_FIELDS.map((f) => (
                <div key={f.name}>
                  <label htmlFor={`cfg-${f.name}`} style={{ ...fieldLabelStyle, marginBottom: '4px', fontSize: '11px', fontWeight: 600 }}>{f.label}</label>
                  <FluxSelect compact id={`cfg-${f.name}`} name={f.name} value={formData[f.name]} onChange={handleChange} options={TOUCH_ACTION_OPTIONS} />
                </div>
              ))}
            </div>
            <div style={{
              borderTop: '1px solid var(--border-light)',
              paddingTop: '10px',
              display: 'flex',
              flexWrap: 'wrap',
              gap: '6px'
            }}>
              {[
                '1× Busy: Stop / Dismiss',
                '4× Tap: Tickle Laugh',
                'Hold 1.2s: Feed / Forgive',
                'Hold 4s: Sleep / Wake'
              ].map((tip) => (
                <span
                  key={tip}
                  style={{
                    fontSize: '10.5px',
                    fontWeight: 600,
                    color: 'var(--text-muted)',
                    background: 'var(--card-white)',
                    border: '1px solid var(--border-light)',
                    borderRadius: '999px',
                    padding: '3px 9px'
                  }}
                >
                  {tip}
                </span>
              ))}
            </div>
          </div>
        </div>
      )}

      {/* ================= CARD 7: WEATHER ================= */}
      {showTab('weather') && (
        <div className="flux-white-card">
          <div className="flux-card-header">
            <span className="flux-card-title">
              <CloudSun size={16} />
              <span>Weather</span>
            </span>
          </div>

          <div style={{ marginBottom: '12px' }}>
            <label htmlFor="cfg-wthr-city" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>City Name</label>
            <input
              id="cfg-wthr-city"
              type="text"
              name="wthr_city"
              value={formData.wthr_city}
              onChange={handleChange}
              placeholder="e.g. Mumbai, New Delhi"
              className="flux-field-input"
            />
          </div>

          <div className="flux-grid-2">
            <div>
              <label htmlFor="cfg-wthr-lat" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Latitude (-90 to 90)</label>
              <input
                id="cfg-wthr-lat"
                type="number"
                step="any"
                min="-90"
                max="90"
                name="wthr_lat"
                value={formData.wthr_lat}
                onChange={handleChange}
                placeholder="e.g. 19.0760"
                className="flux-field-input"
              />
            </div>

            <div>
              <label htmlFor="cfg-wthr-lon" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Longitude (-180 to 180)</label>
              <input
                id="cfg-wthr-lon"
                type="number"
                step="any"
                min="-180"
                max="180"
                name="wthr_lon"
                value={formData.wthr_lon}
                onChange={handleChange}
                placeholder="e.g. 72.8777"
                className="flux-field-input"
              />
            </div>
          </div>

          <small style={{ display: 'block', marginTop: '8px', color: 'var(--text-muted)', fontSize: '12px' }}>
            Used for Kiwi&apos;s OLED weather screen and local weather updates.
          </small>
        </div>
      )}

      {/* ================= CARD 7B: GMAIL BRIDGE ================= */}
      {showTab('gmail') && (
        <div className="flux-white-card">
          <div className="flux-card-header" style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
            <span className="flux-card-title">
              <Mail size={16} />
              <span>Gmail Bridge</span>
            </span>
            {config?.email?.unread > 0 && (
              <span style={{ fontSize: '11px', fontWeight: 700, padding: '2px 9px', borderRadius: '999px', background: 'rgba(14,165,233,0.14)', color: 'var(--accent-sky)' }}>
                {config.email.unread} unread
              </span>
            )}
          </div>

          <div style={{ marginBottom: '12px' }}>
            <label htmlFor="cfg-mail-url" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Apps Script Web App URL (or Deployment ID)</label>
            <input
              id="cfg-mail-url"
              type="text"
              name="mail_url"
              value={formData.mail_url}
              onChange={handleChange}
              placeholder="https://script.google.com/macros/s/.../exec"
              className="flux-field-input"
            />
          </div>

          <div className="flux-grid-2" style={{ marginBottom: '12px' }}>
            <div>
              <label htmlFor="cfg-mail-tok" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Secret Token</label>
              <div style={{ position: 'relative' }}>
                <input
                  id="cfg-mail-tok"
                  type={showMailTok ? 'text' : 'password'}
                  name="mail_tok"
                  value={formData.mail_tok}
                  onChange={handleChange}
                  autoComplete="off"
                  placeholder="kiwi_secret_9876"
                  className="flux-field-input"
                  style={{ paddingRight: '44px' }}
                />
                <PasswordEyeBtn
                  visible={showMailTok}
                  onClick={() => setShowMailTok(!showMailTok)}
                  label={showMailTok ? 'Hide token' : 'Show token'}
                />
              </div>
            </div>

            <div>
              <label htmlFor="cfg-mail-mins" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Check Interval (Min)</label>
              <FluxSelect
                id="cfg-mail-mins"
                name="mail_mins"
                value={String(formData.mail_mins)}
                onChange={(e) => {
                  const val = (e && typeof e === 'object' && e.target) ? e.target.value : e
                  dirtyFieldsRef.current.add('mail_mins')
                  setFormData((prev) => ({ ...prev, mail_mins: String(val) }))
                }}
                options={[
                  { val: '1', lbl: 'Every 1 min' },
                  { val: '2', lbl: 'Every 2 min (Default)' },
                  { val: '3', lbl: 'Every 3 min' },
                  { val: '5', lbl: 'Every 5 min' },
                  { val: '10', lbl: 'Every 10 min' },
                  { val: '15', lbl: 'Every 15 min' }
                ]}
              />
            </div>
          </div>

          <div style={{ display: 'flex', flexWrap: 'wrap', alignItems: 'center', justifyContent: 'space-between', gap: '10px' }}>
            <div style={{ display: 'flex', flexWrap: 'wrap', gap: '14px' }}>
              <label style={{ display: 'inline-flex', alignItems: 'center', gap: '7px', fontSize: '12.5px', fontWeight: 600, cursor: 'pointer', color: 'var(--text-dark)' }}>
                <input
                  type="checkbox"
                  name="mail_alrt"
                  checked={formData.mail_alrt === '1'}
                  onChange={handleChange}
                />
                Auto New-Mail Alerts
              </label>
              <label style={{ display: 'inline-flex', alignItems: 'center', gap: '7px', fontSize: '12.5px', fontWeight: 600, cursor: 'pointer', color: 'var(--text-dark)' }}>
                <input
                  type="checkbox"
                  name="mail_spk"
                  checked={formData.mail_spk === '1'}
                  onChange={handleChange}
                />
                Speak Aloud
              </label>
            </div>

            <button
              type="button"
              disabled={checkingMail}
              onClick={async () => {
                if (dirtyFieldsRef.current.has('mail_url') || dirtyFieldsRef.current.has('mail_tok')) {
                  onToast?.('Save Settings first so Kiwi tests your updated URL/token.')
                  return
                }
                if (!onTriggerAction) return
                setCheckingMail(true)
                setMailTestInfo(null)
                try {
                  const res = await onTriggerAction('/do?check_email=1')
                  if (res && res.ok) {
                    setMailTestInfo({ ok: true, unread: res.unread ?? 0, from: res.from || '', subject: res.subject || '' })
                    onToast?.(`Gmail connected (${res.unread ?? 0} unread)`)
                  } else {
                    const errTxt = (res && res.error) ? res.error : 'Check failed'
                    setMailTestInfo({ ok: false, error: errTxt })
                    onToast?.(errTxt)
                  }
                } finally {
                  setCheckingMail(false)
                }
              }}
              className="flux-btn"
              style={{ ...neutralBtnStyle, padding: '6px 13px', fontSize: '12px' }}
            >
              {checkingMail ? <RefreshCw size={13} className="spin-fast" /> : <Mail size={13} />}
              <span>{checkingMail ? 'Checking...' : 'Check Mail Now'}</span>
            </button>
          </div>

          {mailTestInfo && (
            <div style={{
              marginTop: '10px',
              padding: '8px 11px',
              borderRadius: '10px',
              fontSize: '12px',
              background: mailTestInfo.ok ? 'rgba(16,185,129,0.1)' : 'rgba(244,63,94,0.1)',
              color: mailTestInfo.ok ? 'var(--text-dark)' : '#F43F5E'
            }}>
              {mailTestInfo.ok
                ? (mailTestInfo.from
                    ? `Unread: ${mailTestInfo.unread} · Latest: ${mailTestInfo.from} — ${mailTestInfo.subject}`
                    : `Connected! Unread: ${mailTestInfo.unread} (Inbox empty)`)
                : `Error: ${mailTestInfo.error}`}
            </div>
          )}

          <small style={{ display: 'block', marginTop: '8px', color: 'var(--text-muted)', fontSize: '12px' }}>
            Ask Kiwi &ldquo;latest mail padh ke batao&rdquo; or &ldquo;koi naya email aaya kya?&rdquo; (OTP codes stay masked).
          </small>

          <div style={{ borderTop: '1px solid var(--border-light)', marginTop: '14px', paddingTop: '12px' }}>
            <label className="flux-label" style={{ display: 'block', marginBottom: '6px' }}>
              Laptop Music Relay URL (Stream Songs on Kiwi Speaker)
            </label>
            <input
              type="text"
              className="flux-input"
              placeholder="http://192.168.1.42:8765"
              value={formData.music_url}
              onChange={(e) => setFormData({ ...formData, music_url: e.target.value })}
            />
            <small style={{ display: 'block', marginTop: '6px', color: 'var(--text-muted)', fontSize: '12px' }}>
              Run <code>tools/music_bridge/start_music_bridge.bat</code> on your laptop, paste its URL here, then say &ldquo;Kiwi Kesariya chalao&rdquo;.
            </small>
          </div>
        </div>
      )}

      {/* ================= CARD 8: PERSONALITY ================= */}
      {showTab('persona') && (() => {
        const activePersonaMeta = getPersonalityMeta(formData.personality)
        return (
          <div className="flux-white-card">
            <div className="flux-card-header" style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
              <span className="flux-card-title">
                <Sparkles size={16} />
                <span>Personality</span>
              </span>
              <span style={{
                fontSize: '10.5px',
                fontWeight: 800,
                padding: '3px 9px',
                borderRadius: '999px',
                background: activePersonaMeta.bgTint,
                color: activePersonaMeta.accent
              }}>
                {activePersonaMeta.label} · {activePersonaMeta.badge}
              </span>
            </div>

            <div style={{ marginBottom: '14px' }}>
              <div style={{ ...fieldLabelStyle, marginBottom: '8px', fontWeight: 600 }}>Preset Mode</div>
              <div style={{ display: 'grid', gridTemplateColumns: 'repeat(auto-fit, minmax(128px, 1fr))', gap: '8px' }}>
                {PERSONALITY_PRESETS.map((p) => {
                  const active = formData.personality === p.id
                  return (
                    <button
                      key={p.id}
                      type="button"
                      onClick={() => handleSelectPersonality(p.id)}
                      style={{
                        textAlign: 'left',
                        padding: '9px 11px',
                        borderRadius: '12px',
                        background: active ? p.bgTint : 'var(--card-subtle)',
                        border: active ? `1.5px solid ${p.accent}` : '1px solid var(--border-light)',
                        cursor: 'pointer',
                        fontFamily: 'inherit',
                        display: 'flex',
                        flexDirection: 'column',
                        gap: '2px',
                        transition: 'all 0.14s ease'
                      }}
                    >
                      <span style={{ fontSize: '12.5px', fontWeight: 800, color: active ? p.accent : 'var(--text-dark)' }}>
                        {p.label}
                      </span>
                      <span style={{ fontSize: '10.5px', fontWeight: 600, color: 'var(--text-muted)' }}>
                        {p.badge}
                      </span>
                    </button>
                  )
                })}
              </div>
            </div>

            <div>
              <label htmlFor="cfg-prompt" style={{ ...fieldLabelStyle, marginBottom: '6px', fontWeight: 600 }}>
                {formData.personality === 'custom' ? 'Custom System Prompt' : `System Prompt (${activePersonaMeta.label} Template)`}
              </label>
              <textarea
                id="cfg-prompt"
                name="prompt"
                rows={5}
                maxLength={1500}
                value={formData.prompt}
                onChange={handleChange}
                placeholder="You are Kiwi, an autonomous companion robot..."
                className="flux-field-input"
                style={{ borderRadius: '14px', resize: 'vertical', lineHeight: 1.5, minHeight: '116px' }}
              />
              <small style={{ display: 'block', marginTop: '6px', color: 'var(--text-muted)', fontSize: '12px' }}>
                Switch live above or by voice (&quot;Kiwi savage mode on&quot;, &quot;serious mode me aao&quot;). Editing text switches to Custom.
              </small>
            </div>
          </div>
        )
      })()}

      {/* ================= CARD 9: PERSONAL LIFE DIARY & LONG-TERM MEMORY ================= */}
      {showTab('diary') && (
        <div className="flux-white-card">
          <div className="flux-card-header" style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '8px', flexWrap: 'wrap' }}>
            <span className="flux-card-title">
              <User size={16} />
              <span>Personal Life Diary &amp; Memory</span>
            </span>
            <button
              type="button"
              onClick={handleClearAllMemory}
              style={{
                display: 'inline-flex',
                alignItems: 'center',
                gap: '5px',
                padding: '5px 11px',
                borderRadius: '999px',
                fontSize: '11px',
                fontWeight: 700,
                cursor: 'pointer',
                background: confirmClearMem ? 'rgba(244, 63, 94, 0.14)' : 'var(--card-muted)',
                border: confirmClearMem ? '1px solid #F43F5E' : '1px solid var(--border-light)',
                color: confirmClearMem ? '#F43F5E' : 'var(--text-muted)'
              }}
            >
              <Trash2 size={12} />
              <span>{confirmClearMem ? 'Confirm Clear?' : 'Clear Memory'}</span>
            </button>
          </div>

          {pendingFollowUp && (
            <div style={{
              marginBottom: '14px',
              padding: '10px 14px',
              borderRadius: '12px',
              background: 'var(--card-subtle)',
              border: '1px solid var(--border-light)',
              display: 'flex',
              justifyContent: 'space-between',
              alignItems: 'center',
              gap: '10px'
            }}>
              <div style={{ fontSize: '12px', color: 'var(--text-dark)' }}>
                <span style={{ fontWeight: 700, color: 'var(--text-muted)', marginRight: '6px' }}>Next Check-In:</span>
                <span>{pendingFollowUp}</span>
              </div>
              <button
                type="button"
                className="flux-hit-btn"
                onClick={handleClearFollowUp}
                aria-label="Dismiss follow-up"
                title="Dismiss follow-up"
                style={{ background: 'transparent', border: 'none', color: '#F43F5E', cursor: 'pointer', padding: '2px 4px', flexShrink: 0, display: 'flex' }}
              >
                <X size={14} />
              </button>
            </div>
          )}

          <div style={{ marginBottom: '14px' }}>
            <label htmlFor="cfg-mem-name" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Your Name (Owner)</label>
            <input
              id="cfg-mem-name"
              type="text"
              name="mem_name"
              maxLength={40}
              value={formData.mem_name}
              onChange={handleChange}
              placeholder="Enter your name (e.g. Rohil)"
              className="flux-field-input"
            />
          </div>

          <div style={{ marginBottom: '14px' }}>
            <label htmlFor="cfg-mem-friends" style={{ ...fieldLabelStyle, fontWeight: 600 }}>
              Friends &amp; Family Members ({familyMembers.length})
            </label>

            {familyMembers.length > 0 ? (
              <div style={{ display: 'flex', flexWrap: 'wrap', gap: '6px', marginBottom: '10px' }}>
                {(() => {
                  const seenFam = new Map()
                  return familyMembers.map((member, idx) => {
                    const count = (seenFam.get(member) || 0) + 1
                    seenFam.set(member, count)
                    const { name, rel } = formatFamilyMember(member)
                    const relParts = rel ? rel.split(/\s*(?:\|| - )\s*/).filter(Boolean) : []
                    const baseRel = relParts[0] || ''
                    const linkNote = relParts.slice(1).join(' · ')
                    const isEditing = editingFamIdx === idx
                    return (
                      <span
                        key={`${member}#${count}`}
                        style={{
                          display: 'inline-flex',
                          alignItems: 'center',
                          gap: '4px',
                          padding: '4px 8px 4px 12px',
                          borderRadius: '999px',
                          fontSize: '12px',
                          background: isEditing ? 'var(--card-muted)' : 'var(--card-subtle)',
                          border: isEditing ? '1px solid var(--border-dark)' : '1px solid var(--border-light)',
                          color: 'var(--text-dark)'
                        }}
                      >
                        <button
                          type="button"
                          onClick={() => handleEditFamily(idx)}
                          aria-label={`Edit ${name}`}
                          title="Tap to edit"
                          style={{
                            display: 'inline-flex',
                            alignItems: 'center',
                            gap: '5px',
                            flexWrap: 'wrap',
                            background: 'transparent',
                            border: 'none',
                            padding: 0,
                            cursor: 'pointer',
                            color: 'inherit',
                            fontSize: 'inherit',
                            textAlign: 'left'
                          }}
                        >
                          <span style={{ fontWeight: 600 }}>{name}</span>
                          {baseRel && <span style={{ color: 'var(--text-muted)', fontSize: '11px' }}>({baseRel})</span>}
                          {linkNote && <span style={{ color: 'var(--text-muted)', fontSize: '10px', fontWeight: 600 }}>· {linkNote}</span>}
                        </button>
                        <button
                          type="button"
                          className="flux-hit-btn"
                          onClick={() => handleRemoveFamily(idx)}
                          aria-label={`Remove ${name}`}
                          title="Remove member"
                          style={{
                            background: 'transparent',
                            border: 'none',
                            color: '#F43F5E',
                            cursor: 'pointer',
                            padding: '2px',
                            display: 'flex',
                            alignItems: 'center',
                            justifyContent: 'center'
                          }}
                        >
                          <X size={13} />
                        </button>
                      </span>
                    )
                  })
                })()}
              </div>
            ) : (
              <div style={{ color: 'var(--text-muted)', fontSize: '12px', marginBottom: '8px' }}>
                No family/friends added yet — add below or tell Kiwi in voice!
              </div>
            )}

            <div style={{ display: 'flex', gap: '8px', flexWrap: 'wrap', marginBottom: '8px' }}>
              <input
                type="text"
                aria-label="Family member name"
                maxLength={40}
                value={newFamName}
                onChange={(e) => setNewFamName(e.target.value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') { e.preventDefault(); handleAddFamily() }
                  if (e.key === 'Escape' && editingFamIdx !== null) { e.preventDefault(); resetFamilyDraft() }
                }}
                placeholder="Name (e.g. Yunay)"
                className="flux-field-input"
                style={{ flex: '1 1 120px', borderRadius: '999px', padding: '9px 14px', fontSize: '12px' }}
              />
              <input
                type="text"
                aria-label="Family member relation"
                maxLength={40}
                value={newFamRel}
                onChange={(e) => setNewFamRel(e.target.value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') { e.preventDefault(); handleAddFamily() }
                  if (e.key === 'Escape' && editingFamIdx !== null) { e.preventDefault(); resetFamilyDraft() }
                }}
                placeholder="Relation (e.g. Bhatija - Yash's son)"
                className="flux-field-input"
                style={{ flex: '1 1 170px', borderRadius: '999px', padding: '9px 14px', fontSize: '12px' }}
              />
              <button
                type="button"
                onClick={handleAddFamily}
                className="flux-btn"
                style={{ ...neutralBtnStyle, padding: '0 16px', minHeight: '44px' }}
              >
                <Plus size={14} />
                <span>{editingFamIdx !== null ? 'Update' : 'Add'}</span>
              </button>
              {editingFamIdx !== null && (
                <button
                  type="button"
                  onClick={resetFamilyDraft}
                  style={{
                    padding: '0 12px',
                    borderRadius: '999px',
                    minHeight: '44px',
                    fontSize: '12px',
                    fontWeight: 600,
                    cursor: 'pointer',
                    background: 'var(--card-muted)',
                    border: '1px solid var(--border-light)',
                    color: 'var(--text-muted)'
                  }}
                >
                  Cancel
                </button>
              )}
            </div>

            <input
              id="cfg-mem-friends"
              type="text"
              name="mem_friends"
              maxLength={300}
              value={formData.mem_friends}
              onChange={(e) => {
                if (editingFamIdx !== null) setEditingFamIdx(null)
                handleChange(e)
              }}
              placeholder="Comma-separated: Rohan (best friend), Priya (sister), Papa"
              className="flux-field-input"
              style={{ fontSize: '12px', color: 'var(--text-muted)' }}
            />
          </div>

          <div style={{ marginBottom: '14px' }}>
            <div style={{ ...fieldLabelStyle, fontWeight: 600 }}>
              Facts Kiwi Remembers About You ({facts.length}/16)
            </div>
            <div style={{
              ...subPanelStyle,
              padding: '10px 14px',
              maxHeight: '190px',
              overflowY: 'auto',
              display: 'flex',
              flexDirection: 'column',
              gap: '4px'
            }}>
              {facts.length === 0 ? (
                <div style={{ color: 'var(--text-muted)', fontSize: '12px', padding: '6px 0' }}>
                  No memory facts stored yet.
                </div>
              ) : (
                (() => {
                  const seenFacts = new Map()
                  return facts.map((fact, idx) => {
                    const count = (seenFacts.get(fact) || 0) + 1
                    seenFacts.set(fact, count)
                    const dm = String(fact).match(/^(\[\d{1,2}\s+[A-Za-z]{3}\])\s*(.+)$/)
                    return (
                      <div key={`${fact}#${count}`} style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '8px', fontSize: '12px', color: 'var(--text-dark)' }}>
                        <span>
                          {dm ? (
                            <>
                              <span style={{ fontSize: '10px', fontWeight: 700, color: 'var(--text-muted)', marginRight: '6px' }}>{dm[1]}</span>
                              <span>{dm[2]}</span>
                            </>
                          ) : (
                            <>• {fact}</>
                          )}
                        </span>
                        <button
                          type="button"
                          aria-label={`Delete memory fact: ${fact}`}
                          onClick={() => handleDeleteFact(idx)}
                          style={{
                            background: 'transparent',
                            border: 'none',
                            color: '#F43F5E',
                            cursor: 'pointer',
                            minWidth: '44px',
                            minHeight: '44px',
                            padding: 0,
                            flexShrink: 0,
                            display: 'flex',
                            alignItems: 'center',
                            justifyContent: 'center'
                          }}
                        >
                          <X size={14} />
                        </button>
                      </div>
                    )
                  })
                })()
              )}
            </div>
          </div>

          <div>
            <label htmlFor="cfg-new-mem" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Add New Memory Fact / Event</label>
            <div style={{ display: 'flex', gap: '8px' }}>
              <input
                id="cfg-new-mem"
                type="text"
                name="new_mem"
                maxLength={120}
                value={formData.new_mem}
                onChange={handleChange}
                onKeyDown={(e) => { if (e.key === 'Enter') { e.preventDefault(); handleAddFact() } }}
                placeholder="e.g. Coding test tomorrow / Loves chai"
                className="flux-field-input"
                style={{ flex: 1, borderRadius: '999px' }}
              />
              <button
                type="button"
                onClick={handleAddFact}
                className="flux-btn"
                style={{ ...neutralBtnStyle, padding: '0 16px', minHeight: '44px' }}
              >
                <Plus size={14} />
                <span>Add Fact</span>
              </button>
            </div>
            <small style={{ display: 'block', marginTop: '6px', color: 'var(--text-muted)', fontSize: '12px' }}>
              Kiwi auto-stamps dates and uses follow-up check-ins during natural conversations!
            </small>
          </div>
        </div>
      )}

      {/* Bottom Save Button */}
      <div style={{ textAlign: 'center', padding: '6px 0 30px' }}>
        <Tooltip title={saved ? 'Settings Saved!' : (saving ? 'Saving...' : 'Save Configuration & Apply')} placement="top">
          <button
            type="submit"
            disabled={saving}
            className={`flux-save-btn ${saved ? 'is-success' : ''}`}
            style={{ padding: '14px 42px', fontSize: '15px' }}
          >
            {saved ? (
              <>
                <CheckCircle2 size={18} />
                <span>Configuration Saved &amp; Applied!</span>
              </>
            ) : saving ? (
              <>
                <RefreshCw size={18} className="spin-fast" />
                <span>Saving Configuration...</span>
              </>
            ) : (
              <>
                <Save size={18} />
                <span>Save Configuration &amp; Apply</span>
              </>
            )}
          </button>
        </Tooltip>
      </div>
    </form>
  )
}
