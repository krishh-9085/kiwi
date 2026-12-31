import { getPersonalityMeta } from '../../data/personalities'
import { PROVIDERS } from './providers'

export const INITIAL_FORM = {
  ssid: '',
  pass: '',
  llmkey: '',
  ttskey: '',
  sttkey: '',
  groqkey: '',
  orkey: '',
  groqsttkey: '',
  fishkey: '',
  gnaniApiKey: '',
  azureApiKey: '',
  geminittskey: '',
  sttprovider: 'sarvam',
  sttlang: 'auto',
  stturl: 'https://api.sarvam.ai/speech-to-text',
  sttmodel: 'saaras:v4',
  groqstturl: 'https://api.groq.com/openai/v1/audio/transcriptions',
  groqsttmodel: 'whisper-large-v3-turbo',
  gnanistturl: 'https://api.vachana.ai/stt/v3',
  gnanisttmodel: 'prisma-v3.0',
  stt_trail_ms: 800,
  stt_noise_k: 2.2,
  stt_rel_k: 0.30,
  stt_max_sil: 1800,
  ww_en: '1',
  ww_model: '2',
  ww_cutoff: null,
  ww_gain: 8.0,
  ww_spike: '0',
  fup_q: '1',
  ser_logs: '1',
  mic_mode: 'auto',
  llmprovider: 'gemini',
  replang: '',
  chat_hist: '16',
  llmmodel: 'gemini-3.5-flash-lite',
  llmurl: PROVIDERS.llm.gemini.endpointFor('gemini-3.5-flash-lite'),
  groqmodel: 'openai/gpt-oss-120b',
  groqurl: PROVIDERS.llm.groq.endpointFor(),
  ormodel: 'nvidia/nemotron-3.5-lightning:free',
  orurl: PROVIDERS.llm.openrouter.endpointFor(),
  gnanillmmodel: 'evon-v3.5',
  gnanillmurl: PROVIDERS.llm.gnani.endpointFor(),
  gnanithinking: '0',
  ttsprovider: 'gnani',
  ttsurl: 'https://api.sarvam.ai/text-to-speech',
  ttsmodel: 'bulbul:v3',
  ttsvoice: 'priya',
  tts_pace: 1.0,
  fishurl: 'https://api.fish.audio/v1/tts',
  fishmodel: 's3-pro-free',
  fishvoice: '',
  gnanimodel: 'timbre-v3.0',
  gnanivoice: 'Shivani',
  azureregion: 'centralindia',
  azurevoice: 'hi-IN-SwaraNeural',
  azureurl: PROVIDERS.tts.azure.endpointFor('centralindia'),
  geminittsurl: PROVIDERS.tts.gemini.endpointFor('gemini-3.8-flash-lite-tts'),
  geminittsmodel: 'gemini-3.8-flash-lite-tts',
  geminittsvoice: 'Puck',
  orttsurl: PROVIDERS.tts.openrouter.endpointFor(),
  orttsmod: 'heygen/heygen-voice-1-turbo:free',
  orttsvox: 'nadine',
  tch_snd: '1',
  tch_deb: 65,
  tch_deb_l: 65,
  tch_deb_r: 50,
  tch_en_l: '1',
  tch_en_c: '1',
  tch_en_r: '1',
  face_tween: 220,
  act_top_tap: 'pet',
  act_top_dbl: 'clock',
  act_top_tpl: 'skin',
  act_top_hld: 'listen',
  act_left_tap: 'vol_dn',
  act_left_dbl: 'none',
  act_left_tpl: 'none',
  act_left_hld: 'vol_dn',
  act_right_tap: 'vol_up',
  act_right_dbl: 'none',
  act_right_tpl: 'none',
  act_right_hld: 'vol_up',
  wthr_city: '',
  wthr_lat: '',
  wthr_lon: '',
  aqi_en: '1',
  music_url: '',
  personality: 'friendly',
  prompt: '',
  mem_name: '',
  mem_friends: '',
  new_mem: ''
}

export function normalizeFishVoice(v) {
  return (!v || v === 'default') ? '' : String(v)
}

export function mapConfigToForm(config, prev, dirty) {
  const loadedLlmModel = config.llm?.model || config.llmModel || prev.llmmodel
  let loadedLlmUrl = config.llm?.url || config.llmEndpoint || prev.llmurl
  if (loadedLlmUrl && loadedLlmUrl.includes('generativelanguage.googleapis.com') && loadedLlmModel) {
    loadedLlmUrl = PROVIDERS.llm.gemini.endpointFor(loadedLlmModel)
  }
  const loadedGemTtsModel = config.tts?.geminiModel || prev.geminittsmodel
  let loadedGemTtsUrl = config.tts?.geminiUrl || prev.geminittsurl
  if (loadedGemTtsUrl && loadedGemTtsUrl.includes('generativelanguage.googleapis.com') && loadedGemTtsModel) {
    loadedGemTtsUrl = PROVIDERS.tts.gemini.endpointFor(loadedGemTtsModel)
  }

  // Contract: wakeWord.cutoff is the active model's mirror;
  // wakeWord.cutoffs[0..4] holds per-model cutoffs [Alexa, Hey Kiwi, Kiwi, Hey Kiwi 4.0, Hey Kiwi 6.0].
  const loadedWwModel = config.wakeWord?.model != null ? String(config.wakeWord.model) : prev.ww_model
  const wwCutoffs = Array.isArray(config.wakeWord?.cutoffs) ? config.wakeWord.cutoffs : null
  const loadedWwCutoff = (wwCutoffs && wwCutoffs[Number(loadedWwModel)] != null)
    ? Number(wwCutoffs[Number(loadedWwModel)])
    : (config.wakeWord?.cutoff != null ? Number(config.wakeWord.cutoff) : null)

  const incoming = {
    ssid: config.wifi?.ssid || config.wifiSSID || config.ssid || prev.ssid,
    pass: config.wifi?.password || config.wifiPassword || config.pass || prev.pass,
    llmkey: config.llm?.key || config.llmKey || prev.llmkey,
    ttskey: config.tts?.key || config.ttsKey || prev.ttskey,
    sttkey: config.stt?.key || config.sttKey || prev.sttkey,
    groqkey: config.llm?.groqKey || config.groqKey || prev.groqkey,
    orkey: config.llm?.openrouterKey || config.openrouterKey || prev.orkey,
    groqsttkey: config.stt?.groqKey || config.groqSttKey || prev.groqsttkey,
    fishkey: config.tts?.fishKey || config.fishKey || prev.fishkey,
    gnaniApiKey: config.tts?.gnaniApiKey || config.gnaniApiKey || prev.gnaniApiKey,
    azureApiKey: config.tts?.azureApiKey || config.azureApiKey || prev.azureApiKey,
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
    ww_model: loadedWwModel,
    ww_cutoff: loadedWwCutoff,
    ww_gain: config.wakeWord?.gain ?? prev.ww_gain,
    ww_spike: config.wakeWord?.spike != null ? (config.wakeWord.spike ? '1' : '0') : prev.ww_spike,
    fup_q: config.wakeWord?.listenOnQ != null ? (config.wakeWord.listenOnQ ? '1' : '0') : prev.fup_q,
    ser_logs: config.ser_logs != null ? (config.ser_logs ? '1' : '0') : prev.ser_logs,
    mic_mode: config.mic ? (config.mic.locked ? String(config.mic.slot ?? 0) : 'auto') : prev.mic_mode,
    llmprovider: config.llm?.provider || config.llmProvider || prev.llmprovider,
    replang: config.replyLang ?? prev.replang,
    chat_hist: config.maxChatHistory != null ? String(config.maxChatHistory) : prev.chat_hist,
    llmmodel: loadedLlmModel,
    llmurl: loadedLlmUrl,
    groqmodel: config.llm?.groqModel || config.groqModel || prev.groqmodel,
    groqurl: config.llm?.groqUrl || config.groqEndpoint || prev.groqurl,
    ormodel: config.llm?.openrouterModel || config.openrouterModel || prev.ormodel,
    orurl: config.llm?.openrouterUrl || config.openrouterEndpoint || prev.orurl,
    gnanithinking: config.llm?.gnaniThinking != null ? (config.llm.gnaniThinking ? '1' : '0') : prev.gnanithinking,
    ttsprovider: config.tts?.provider || config.ttsProvider || prev.ttsprovider,
    ttsurl: config.tts?.url || config.ttsEndpoint || prev.ttsurl,
    ttsmodel: config.tts?.model || config.ttsModel || prev.ttsmodel,
    ttsvoice: config.tts?.voice || config.ttsVoice || prev.ttsvoice,
    tts_pace: config.tts?.pace ?? prev.tts_pace,
    fishurl: config.tts?.fishUrl || config.fishEndpoint || prev.fishurl,
    fishmodel: config.tts?.fishModel || config.fishModel || prev.fishmodel,
    fishvoice: normalizeFishVoice(config.tts?.fishVoice ?? config.fishVoice ?? prev.fishvoice),
    gnanivoice: config.tts?.gnaniVoice || config.gnaniVoice || prev.gnanivoice,
    azureregion: config.tts?.azureRegion || config.azureRegion || prev.azureregion,
    azurevoice: config.tts?.azureVoice || config.azureVoice || prev.azurevoice,
    azureurl: PROVIDERS.tts.azure.endpointFor(config.tts?.azureRegion || config.azureRegion || prev.azureregion),
    geminittsurl: loadedGemTtsUrl,
    geminittsmodel: loadedGemTtsModel,
    geminittsvoice: config.tts?.geminiVoice || prev.geminittsvoice,
    orttsurl: config.tts?.openrouterUrl || prev.orttsurl,
    orttsmod: config.tts?.openrouterModel || prev.orttsmod,
    orttsvox: config.tts?.openrouterVoice || prev.orttsvox,
    tch_snd: config.touch?.sound != null ? (config.touch.sound ? '1' : '0') : prev.tch_snd,
    tch_deb: config.touch?.deb ?? prev.tch_deb,
    tch_deb_l: config.touch?.debL ?? prev.tch_deb_l,
    tch_deb_r: config.touch?.debR ?? prev.tch_deb_r,
    tch_en_l: config.touch?.enL != null ? (config.touch.enL ? '1' : '0') : prev.tch_en_l,
    tch_en_c: '1',
    tch_en_r: config.touch?.enR != null ? (config.touch.enR ? '1' : '0') : prev.tch_en_r,
    face_tween: config.faceTweenMs ?? prev.face_tween,
    act_top_tap: config.touch?.topTap || prev.act_top_tap,
    act_top_dbl: config.touch?.topDbl || prev.act_top_dbl,
    act_top_tpl: config.touch?.topTpl || prev.act_top_tpl,
    act_top_hld: config.touch?.topHld || prev.act_top_hld,
    act_left_tap: config.touch?.leftTap || prev.act_left_tap,
    act_left_dbl: config.touch?.leftDbl || prev.act_left_dbl,
    act_left_tpl: config.touch?.leftTpl || prev.act_left_tpl,
    act_left_hld: config.touch?.leftHld || prev.act_left_hld,
    act_right_tap: config.touch?.rightTap || prev.act_right_tap,
    act_right_dbl: config.touch?.rightDbl || prev.act_right_dbl,
    act_right_tpl: config.touch?.rightTpl || prev.act_right_tpl,
    act_right_hld: config.touch?.rightHld || prev.act_right_hld,
    wthr_city: config.weather?.city || config.weatherCity || prev.wthr_city,
    wthr_lat: config.weather?.lat || config.weatherLat || prev.wthr_lat,
    wthr_lon: config.weather?.lon || config.weatherLon || prev.wthr_lon,
    aqi_en: config.weather?.aqiEn != null ? (config.weather.aqiEn ? '1' : '0') : prev.aqi_en,
    music_url: config.musicUrl ?? prev.music_url,
    personality: config.personality || prev.personality,
    prompt: (() => {
      const loadedPersona = config.personality || prev.personality || 'friendly'
      const rawP = config.customPrompt ?? config.prompt ?? config.systemPrompt ?? prev.prompt
      if (loadedPersona === 'custom' && rawP) return rawP
      return getPersonalityMeta(loadedPersona)?.prompt || rawP
    })(),
    mem_name: config.memory?.name ?? config.ownerName ?? prev.mem_name,
    mem_friends: config.memory?.friends ?? prev.mem_friends
  }

  const next = { ...prev }
  Object.entries(incoming).forEach(([k, v]) => {
    if (!dirty.has(k)) next[k] = v
  })
  return next
}

export function buildSavePayload({ form, dirtyFields, facts, dirtyFacts, config }) {
  const payload = new URLSearchParams()
  const keysToSend = dirtyFields.size > 0 ? Array.from(dirtyFields) : Object.keys(form)
  const wwModelChanged = dirtyFields.has('ww_model') &&
    String(form.ww_model) !== String(config?.wakeWord?.model ?? '')
  const wwCutoffExplicit = wwModelChanged && dirtyFields.has('ww_cutoff')

  keysToSend.forEach((k) => {
    if (k === 'ww_cutoff' && (form.ww_cutoff == null || form.ww_cutoff === '')) {
      return
    }
    if (k === 'ww_cutoff' && wwModelChanged && !wwCutoffExplicit) {
      return
    }
    if (k === 'mic_mode') {
      if (form.mic_mode === 'auto') {
        payload.append('micslot', '-1')
        payload.append('micslot_lock', '0')
      } else {
        payload.append('micslot', String(form.mic_mode))
        payload.append('micslot_lock', '1')
      }
      return
    }
    if (k in form) {
      payload.append(k, String(form[k]))
    }
  })
  if (wwCutoffExplicit && form.ww_cutoff != null && form.ww_cutoff !== '') {
    payload.append('ww_cutoff_explicit', '1')
  }

  if (dirtyFacts) {
    payload.append('facts_present', '1')
    facts.forEach((f) => payload.append('facts[]', f))
  }

  const oldSsid = config?.wifi?.ssid || config?.wifiSSID || config?.ssid || ''
  const oldPass = config?.wifi?.password || config?.wifiPassword || config?.pass || ''
  const nextSsid = String(form.ssid || '')
  const nextPass = String(form.pass || '')

  if (dirtyFields.has('pass') && nextPass === '') {
    payload.append('pass_clear', '1')
  }
  const apiKeyFields = ['sttkey', 'groqsttkey', 'llmkey', 'groqkey', 'orkey', 'ttskey', 'fishkey', 'gnaniApiKey', 'azureApiKey', 'geminittskey']
  for (const kf of apiKeyFields) {
    if (dirtyFields.has(kf) && String(form[kf] || '').trim() === '') {
      payload.append(`${kf}_clear`, '1')
    }
  }
  const isClearedWifiPass = Boolean(
    dirtyFields.has('pass') && nextPass === '' && oldPass && oldPass !== ''
  )
  const expectsReboot = Boolean(
    (nextSsid && nextSsid !== oldSsid) ||
    isClearedWifiPass ||
    (nextPass && nextPass !== oldPass && !/^(\*{4}|••••)/.test(nextPass))
  )

  return { payload, expectsReboot }
}
