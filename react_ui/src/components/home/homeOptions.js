import { formatTime24To12 } from './homeUtils'

export const BOREDOM_INTERVAL_OPTIONS = [
  { val: '1', lbl: 'Every 1m (Lively)' },
  { val: '2', lbl: 'Every 2m (Default)' },
  { val: '3', lbl: 'Every 3m' },
  { val: '5', lbl: 'Every 5m' },
  { val: '10', lbl: 'Every 10m' },
  { val: '15', lbl: 'Every 15m' },
  { val: '30', lbl: 'Every 30m' }
]

export const MOBILE_BOREDOM_OPTIONS = [
  { val: '1', lbl: '1m' },
  { val: '2', lbl: '2m' },
  { val: '3', lbl: '3m' },
  { val: '5', lbl: '5m' },
  { val: '10', lbl: '10m' },
  { val: '15', lbl: '15m' },
  { val: '30', lbl: '30m' }
]

export const HALF_HOUR_OPTIONS = Array.from({ length: 48 }).map((_, i) => {
  const h = Math.floor(i / 2)
  const m = (i % 2) * 30
  const val = `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}`
  return { val, lbl: formatTime24To12(val) }
})

export const TZ_OPTIONS = [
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

export const SOUNDBOARD_FX = [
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
]

export const QUICK_PROMPTS = [
  { label: 'Tell a joke', prompt: 'Tell me a short funny joke' },
  { label: 'Fun fact', prompt: 'Tell me one surprising fun fact' },
  { label: 'How are you?', prompt: 'How are you feeling today?' }
]
