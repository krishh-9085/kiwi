export const PROVIDERS = {
  llm: {
    gemini: {
      label: 'Google Gemini',
      keyField: 'llmkey',
      modelField: 'llmmodel',
      urlField: 'llmurl',
      models: [
        { val: 'gemini-3.5-flash-lite', lbl: 'gemini-3.5-flash-lite (Fastest)' },
        { val: 'gemini-3.8-flash', lbl: 'gemini-3.8-flash' },
        { val: 'gemini-3.1-flash-lite', lbl: 'gemini-3.1-flash-lite' },
        { val: 'gemini-4-hydrogen', lbl: 'gemini-4-hydrogen' }
      ],
      endpointFor: (m) =>
        `https://generativelanguage.googleapis.com/v1beta/models/${m}:generateContent`
    },
    groq: {
      label: 'Groq Cloud',
      keyField: 'groqkey',
      modelField: 'groqmodel',
      urlField: 'groqurl',
      models: [
        { val: 'openai/gpt-oss-120b', lbl: 'openai/gpt-oss-120b' },
        { val: 'openai/gpt-oss-20b', lbl: 'openai/gpt-oss-20b' }
      ],
      endpointFor: () => 'https://api.groq.com/openai/v1/chat/completions'
    },
    openrouter: {
      label: 'OpenRouter',
      keyField: 'orkey',
      modelField: 'ormodel',
      urlField: 'orurl',
      models: [
        { val: 'nvidia/nemotron-3.5-lightning:free', lbl: 'nvidia/nemotron-3.5-lightning:free (Fastest Free)' },
        { val: 'nvidia/nemotron-3-ultra-550b-a55b:free', lbl: 'nvidia/nemotron-3-ultra-550b-a55b:free' },
        { val: 'nvidia/nemotron-3.5-super-vl:free', lbl: 'nvidia/nemotron-3.5-super-vl:free' },
        { val: 'openrouter/free', lbl: 'openrouter/free' },
        { val: 'meta/muse-ember-1.1', lbl: 'meta/muse-ember-1.1 (Paid)' },
        { val: '__custom__', lbl: 'Custom Model ID...' }
      ],
      endpointFor: () => 'https://openrouter.ai/api/v1/chat/completions'
    },
    gnani: {
      label: 'Gnani Evon',
      keyField: 'gnaniApiKey',
      modelField: 'gnanillmmodel',
      urlField: 'gnanillmurl',
      models: [
        { val: 'evon-v3.5', lbl: 'evon-v3.5' }
      ],
      endpointFor: () => 'https://api.vachana.ai/v1/chat/completions'
    }
  },
  stt: {
    sarvam: {
      label: 'Sarvam AI',
      keyField: 'ttskey',
      optKeyField: 'sttkey',
      modelField: 'sttmodel',
      urlField: 'stturl',
      models: [
        { val: 'saaras:v4', lbl: 'saaras:v4' }
      ],
      endpointFor: () => 'https://api.sarvam.ai/speech-to-text'
    },
    groq: {
      label: 'Groq Whisper',
      keyField: 'groqkey',
      optKeyField: 'groqsttkey',
      modelField: 'groqsttmodel',
      urlField: 'groqstturl',
      models: [
        { val: 'whisper-large-v3-turbo', lbl: 'whisper-large-v3-turbo (fast)' },
        { val: 'whisper-large-v3', lbl: 'whisper-large-v3 (accurate)' }
      ],
      endpointFor: () => 'https://api.groq.com/openai/v1/audio/transcriptions'
    },
    gnani: {
      label: 'Gnani Prisma',
      keyField: 'gnaniApiKey',
      modelField: 'gnanisttmodel',
      urlField: 'gnanistturl',
      models: [
        { val: 'prisma-v3.0', lbl: 'prisma-v3.0 (Hinglish)' }
      ],
      endpointFor: () => 'https://api.vachana.ai/stt/v3'
    }
  },
  tts: {
    sarvam: {
      label: 'Sarvam AI',
      keyField: 'ttskey',
      modelField: 'ttsmodel',
      voiceField: 'ttsvoice',
      urlField: 'ttsurl',
      models: [
        { val: 'bulbul:v3', lbl: 'bulbul:v3' },
        { val: 'bulbul:v4-flash', lbl: 'bulbul:v4-flash' }
      ],
      voices: [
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
      ],
      voicesByModel: {
        'bulbul:v4-flash': [
          { val: 'shubh_enhi_ads', lbl: 'Shubh (Hinglish · Default)' },
          { val: 'simran_en_customer', lbl: 'Simran (English)' },
          { val: 'ishita_hi_devotional', lbl: 'Ishita (Hindi)' },
          { val: 'ritu_en_edtech', lbl: 'Ritu (English)' }
        ]
      },
      endpointFor: () => 'https://api.sarvam.ai/text-to-speech'
    },
    gemini: {
      label: 'Google Gemini TTS',
      keyField: 'llmkey',
      optKeyField: 'geminittskey',
      modelField: 'geminittsmodel',
      voiceField: 'geminittsvoice',
      urlField: 'geminittsurl',
      models: [
        { val: 'gemini-3.8-flash-lite-tts', lbl: 'gemini-3.8-flash-lite-tts (Fast · Default)' },
        { val: 'gemini-3.8-flash-tts', lbl: 'gemini-3.8-flash-tts (High Fidelity)' }
      ],
      voices: [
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
      ],
      endpointFor: (m) =>
        `https://generativelanguage.googleapis.com/v1beta/models/${m}:generateContent`
    },
    azure: {
      label: 'Azure (Microsoft)',
      keyField: 'azureApiKey',
      modelField: 'azureregion',
      voiceField: 'azurevoice',
      urlField: 'azureurl',
      models: [
        { val: 'centralindia', lbl: 'centralindia (Default)' },
        { val: 'eastasia', lbl: 'eastasia' },
        { val: 'southeastasia', lbl: 'southeastasia' },
        { val: 'eastus', lbl: 'eastus' }
      ],
      voices: [
        { val: 'hi-IN-SwaraNeural', lbl: 'Swara (hi-IN, F, Default)' },
        { val: 'hi-IN-MadhurNeural', lbl: 'Madhur (hi-IN, M)' },
        { val: 'hi-IN-AaravNeural', lbl: 'Aarav (hi-IN, M)' },
        { val: 'hi-IN-AnanyaNeural', lbl: 'Ananya (hi-IN, F)' },
        { val: 'hi-IN-AartiNeural', lbl: 'Aarti (hi-IN, F)' },
        { val: 'hi-IN-ArjunNeural', lbl: 'Arjun (hi-IN, M)' },
        { val: 'hi-IN-KavyaNeural', lbl: 'Kavya (hi-IN, F)' },
        { val: 'hi-IN-KunalNeural', lbl: 'Kunal (hi-IN, M)' },
        { val: 'hi-IN-RehaanNeural', lbl: 'Rehaan (hi-IN, M)' },
        { val: 'en-IN-NeerjaNeural', lbl: 'Neerja (en-IN, F)' }
      ],
      endpointFor: (r) => `https://${r || 'centralindia'}.tts.speech.microsoft.com/cognitiveservices/v1`
    },
    gnani: {
      label: 'Gnani',
      keyField: 'gnaniApiKey',
      modelField: 'gnanimodel',
      voiceField: 'gnanivoice',
      urlField: 'gnaniurl',
      models: [
        { val: 'timbre-v3.0', lbl: 'timbre-v3.0 (Emotion tags)' }
      ],
      // Must match kGnaniVoices in src/config/ConfigManager.cpp (Gnani Timbre v3.0, 34 voices)
      voices: [
        { val: 'Anitasingh', lbl: 'Anitasingh' },
        { val: 'Arko', lbl: 'Arko' },
        { val: 'Avinash', lbl: 'Avinash' },
        { val: 'Chetana', lbl: 'Chetana' },
        { val: 'Devansh', lbl: 'Devansh' },
        { val: 'Harshad', lbl: 'Harshad' },
        { val: 'Kalpana', lbl: 'Kalpana' },
        { val: 'Lakshmi', lbl: 'Lakshmi' },
        { val: 'Lakshmidevi', lbl: 'Lakshmidevi' },
        { val: 'Mahendra', lbl: 'Mahendra' },
        { val: 'Manjunath', lbl: 'Manjunath' },
        { val: 'Neelam', lbl: 'Neelam' },
        { val: 'Nitin', lbl: 'Nitin' },
        { val: 'Prakash', lbl: 'Prakash' },
        { val: 'Priyasharm', lbl: 'Priyasharm' },
        { val: 'Rahulmehta', lbl: 'Rahulmehta' },
        { val: 'Rajeev', lbl: 'Rajeev' },
        { val: 'Rajni', lbl: 'Rajni' },
        { val: 'Rakesh', lbl: 'Rakesh' },
        { val: 'Rekha', lbl: 'Rekha' },
        { val: 'Riyaa', lbl: 'Riyaa' },
        { val: 'Santosh', lbl: 'Santosh' },
        { val: 'Shivani', lbl: 'Shivani (Default)' },
        { val: 'Shruthi', lbl: 'Shruthi' },
        { val: 'Shubham', lbl: 'Shubham' },
        { val: 'Sneha', lbl: 'Sneha' },
        { val: 'Sohini', lbl: 'Sohini' },
        { val: 'Sunaina', lbl: 'Sunaina' },
        { val: 'Swathi', lbl: 'Swathi' },
        { val: 'Tarika', lbl: 'Tarika' },
        { val: 'Vasudha', lbl: 'Vasudha' },
        { val: 'Vikramdasu', lbl: 'Vikramdasu' },
        { val: 'Vinod', lbl: 'Vinod' },
        { val: 'Yashraj', lbl: 'Yashraj' }
      ],
      endpointFor: () => 'https://api.vachana.ai/api/v1/tts/inference'
    },
    gnani_realtime: {
      label: 'Gnani Realtime (WebSocket)',
      keyField: 'gnaniApiKey',
      modelField: 'gnanimodel',
      voiceField: 'gnanivoice',
      urlField: 'gnaniurl',
      models: [
        { val: 'timbre-v3.0', lbl: 'timbre-v3.0 (Emotion tags)' }
      ],
      // Shares the exact same 34 Gnani Timbre v3.0 voices as old Gnani
      voices: [
        { val: 'Anitasingh', lbl: 'Anitasingh' },
        { val: 'Arko', lbl: 'Arko' },
        { val: 'Avinash', lbl: 'Avinash' },
        { val: 'Chetana', lbl: 'Chetana' },
        { val: 'Devansh', lbl: 'Devansh' },
        { val: 'Harshad', lbl: 'Harshad' },
        { val: 'Kalpana', lbl: 'Kalpana' },
        { val: 'Lakshmi', lbl: 'Lakshmi' },
        { val: 'Lakshmidevi', lbl: 'Lakshmidevi' },
        { val: 'Mahendra', lbl: 'Mahendra' },
        { val: 'Manjunath', lbl: 'Manjunath' },
        { val: 'Neelam', lbl: 'Neelam' },
        { val: 'Nitin', lbl: 'Nitin' },
        { val: 'Prakash', lbl: 'Prakash' },
        { val: 'Priyasharm', lbl: 'Priyasharm' },
        { val: 'Rahulmehta', lbl: 'Rahulmehta' },
        { val: 'Rajeev', lbl: 'Rajeev' },
        { val: 'Rajni', lbl: 'Rajni' },
        { val: 'Rakesh', lbl: 'Rakesh' },
        { val: 'Rekha', lbl: 'Rekha' },
        { val: 'Riyaa', lbl: 'Riyaa' },
        { val: 'Santosh', lbl: 'Santosh' },
        { val: 'Shivani', lbl: 'Shivani (Default)' },
        { val: 'Shruthi', lbl: 'Shruthi' },
        { val: 'Shubham', lbl: 'Shubham' },
        { val: 'Sneha', lbl: 'Sneha' },
        { val: 'Sohini', lbl: 'Sohini' },
        { val: 'Sunaina', lbl: 'Sunaina' },
        { val: 'Swathi', lbl: 'Swathi' },
        { val: 'Tarika', lbl: 'Tarika' },
        { val: 'Vasudha', lbl: 'Vasudha' },
        { val: 'Vikramdasu', lbl: 'Vikramdasu' },
        { val: 'Vinod', lbl: 'Vinod' },
        { val: 'Yashraj', lbl: 'Yashraj' }
      ],
      endpointFor: () => 'wss://api.vachana.ai/api/v1/tts'
    },
    fish: {
      label: 'Fish Audio',
      keyField: 'fishkey',
      modelField: 'fishmodel',
      voiceField: 'fishvoice',
      urlField: 'fishurl',
      models: [
        { val: 's3-pro-free', lbl: 's3-pro-free (Default · Free)' },
        { val: 's3-pro', lbl: 's3-pro' }
      ],
      voices: [
        { val: '', lbl: 'Default Voice (Fish Audio)' },
        { val: '11a2a8934f7b4f799c6579cc9dce0c8a', lbl: 'Shinchan' },
        { val: '817eba7f1aea469f9802326568d427b9', lbl: 'Jarvis (Hindi)' },
        { val: '2b9e2a84cb664489a7ab9ca71af5dff5', lbl: 'Indian Girl' },
        { val: 'a32f14ad4d66457193d68abb997ed6c1', lbl: 'Doraemon' },
        { val: 'fb05f07c94d941c8be1b1ebb84422ef0', lbl: 'Alexa' },
        { val: '__custom__', lbl: 'Custom Reference ID...' }
      ],
      endpointFor: () => 'https://api.fish.audio/v1/tts'
    },
    openrouter: {
      label: 'OpenRouter (HeyGen free)',
      keyField: 'orkey',
      modelField: 'orttsmod',
      voiceField: 'orttsvox',
      urlField: 'orttsurl',
      models: [
        { val: 'heygen/heygen-voice-1-turbo:free', lbl: 'heygen/heygen-voice-1-turbo:free' },
        { val: 'fish-audio/s3-pro:free', lbl: 'fish-audio/s3-pro:free' }
      ],
      voices: [
        { val: 'nadine', lbl: 'Nadine (Default)' },
        { val: 'tabitha', lbl: 'Tabitha' },
        { val: 'bram', lbl: 'Bram' },
        { val: 'gareth', lbl: 'Gareth' },
        { val: 'noelle', lbl: 'Noelle' },
        { val: 'meredith', lbl: 'Meredith' },
        { val: 'sabrina', lbl: 'Sabrina' },
        { val: 'lucian', lbl: 'Lucian' },
        { val: 'weston', lbl: 'Weston' },
        { val: 'vincent', lbl: 'Vincent' }
      ],
      endpointFor: () => 'https://openrouter.ai/api/v1/audio/speech'
    }
  }
}

export const API_KEY_FIELDS = [
  { name: 'llmkey', label: 'GOOGLE GEMINI API', placeholder: 'AIzaSy...' },
  { name: 'ttskey', label: 'SARVAM AI API', placeholder: 'sk_...' },
  { name: 'sttkey', label: 'SARVAM STT API (OPTIONAL)', placeholder: 'Shares Sarvam AI key if blank' },
  { name: 'groqkey', label: 'GROQ CLOUD API', placeholder: 'gsk_...' },
  { name: 'orkey', label: 'OPENROUTER API', placeholder: 'sk-or-v1-...' },
  { name: 'groqsttkey', label: 'GROQ STT API (OPTIONAL)', placeholder: 'Shares Groq Cloud key if blank' },
  { name: 'fishkey', label: 'FISH AUDIO API', placeholder: 'fa_...' },
  { name: 'gnaniApiKey', label: 'Gnani API Key', placeholder: 'Gnani Vachana API key...' },
  { name: 'azureApiKey', label: 'Azure Speech API Key', placeholder: 'Azure Ocp-Apim-Subscription-Key...' },
  { name: 'geminittskey', label: 'GEMINI TTS API (OPTIONAL)', placeholder: 'Shares Google Gemini key if blank' }
]

export const VAD_FIELDS = [
  { name: 'stt_trail_ms', label: 'Trailing Silence Cutoff', min: 100, max: 4000, step: 50, unit: 'ms', decimals: 0, hint: 'Default 800 ms wait after speech finishes.' },
  { name: 'stt_noise_k', label: 'Noise Floor Multiplier (K_noise)', min: 1.1, max: 10.0, step: 0.1, unit: 'x', decimals: 1, hint: 'Default 2.2x. Speech gate = noiseFloor * K.' },
  { name: 'stt_rel_k', label: 'Relative Peak Multiplier (K_rel)', min: 0.05, max: 1.0, step: 0.05, unit: '', decimals: 2, hint: 'Default 0.30 silence threshold (fraction of peak above noise).' },
  { name: 'stt_max_sil', label: 'Max Silence Hard-Cap', min: 300, max: 6000, step: 100, unit: 'ms', decimals: 0, hint: 'Default 1800 ms hard cutoff.' }
]

export const MIC_MODE_OPTIONS = [
  { val: 'auto', lbl: 'Auto Detect' },
  { val: '0', lbl: 'Left Mic (Ch 0)' },
  { val: '1', lbl: 'Right Mic (Ch 1)' }
]

export const WAKE_WORD_MODEL_OPTIONS = [
  { val: '2', lbl: 'Kiwi (Custom · 0.86)' },
  { val: '4', lbl: 'Hey Kiwi 6.0 (0.95)' },
  { val: '0', lbl: 'Alexa (0.90)' }
]

export const REPLY_LANG_OPTIONS = [
  { val: '', lbl: 'Auto (Match User Language)' },
  { val: 'hi', lbl: 'Hindi / Hinglish' },
  { val: 'en', lbl: 'English Only' }
]

export const CHAT_HIST_OPTIONS = [
  { val: '4', lbl: '4 Turns (Compact)' },
  { val: '8', lbl: '8 Turns' },
  { val: '12', lbl: '12 Turns' },
  { val: '16', lbl: '16 Turns (PSRAM Default)' },
  { val: '20', lbl: '20 Turns (Long)' },
  { val: '24', lbl: '24 Turns (Max PSRAM)' }
]

export const TOUCH_ACTION_OPTIONS = [
  { val: 'listen', lbl: 'Voice Prompt / Mic Record' },
  { val: 'clock', lbl: 'Show Clock Screen' },
  { val: 'weather', lbl: 'Show Weather Screen' },
  { val: 'skin', lbl: 'Cycle OLED Eye Skin' },
  { val: 'cameo', lbl: 'Play Fun Gesture (Chai/Cookie/Sneeze...)' },
  { val: 'games', lbl: 'Games Menu (5-Tap)' },
  { val: 'pet', lbl: 'Pet Reaction / Cuddle' },
  { val: 'tickle', lbl: 'Tickle Laugh Mode' },
  { val: 'vol_up', lbl: 'Volume Up (+10%)' },
  { val: 'vol_dn', lbl: 'Volume Down (-10%)' },
  { val: 'look_left', lbl: 'Look Left (Eyes Left)' },
  { val: 'look_right', lbl: 'Look Right (Eyes Right)' },
  { val: 'dismiss', lbl: 'Look Around / Dismiss' },
  { val: 'none', lbl: 'Disabled' }
]

export const TOP_TOUCH_FIELDS = [
  { name: 'act_top_tap', label: 'Single Tap (1×)' },
  { name: 'act_top_dbl', label: 'Double Tap (2×)' },
  { name: 'act_top_tpl', label: 'Triple Tap (3×)' },
  { name: 'act_top_hld', label: 'Hold 1.5s' }
]

export const LEFT_TOUCH_FIELDS = [
  { name: 'act_left_tap', label: 'Single Tap (1×)' },
  { name: 'act_left_dbl', label: 'Double Tap (2×)' },
  { name: 'act_left_tpl', label: 'Triple Tap (3×)' },
  { name: 'act_left_hld', label: 'Hold (Vol Ramp)' }
]

export const RIGHT_TOUCH_FIELDS = [
  { name: 'act_right_tap', label: 'Single Tap (1×)' },
  { name: 'act_right_dbl', label: 'Double Tap (2×)' },
  { name: 'act_right_tpl', label: 'Triple Tap (3×)' },
  { name: 'act_right_hld', label: 'Hold (Vol Ramp)' }
]

export const STT_LANG_OPTIONS = [
  { val: 'auto', lbl: 'Auto (Hindi + English)' },
  { val: 'hi', lbl: 'Force Hindi' },
  { val: 'en', lbl: 'Force English' }
]

export const providerOptions = (kind) =>
  Object.entries(PROVIDERS[kind]).map(([val, cfg]) => ({ val, lbl: cfg.label }))
