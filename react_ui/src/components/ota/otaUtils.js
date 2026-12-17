export const APP_PARTITION_LIMIT_BYTES = 2031616 // ~1.94 MB (esp32s3 dual OTA app partition)
const CLOUD_CACHE_TTL_MS = 10 * 60 * 1000

let cachedCloudRelease = null
let cachedAt = 0

export function getCachedCloudRelease() {
  if (!cachedCloudRelease) return null
  if (Date.now() - cachedAt > CLOUD_CACHE_TTL_MS) {
    cachedCloudRelease = null
    return null
  }
  return cachedCloudRelease
}

export function setCachedCloudRelease(release) {
  cachedCloudRelease = release
  cachedAt = release ? Date.now() : 0
}

export function compareVersions(v1, v2) {
  const splitPre = (v) => {
    const clean = String(v || '').replace(/^[vV]/, '')
    const [core, pre = ''] = clean.split('-', 2)
    return {
      nums: core.split('.').map((n) => parseInt(n, 10) || 0),
      pre: pre.toLowerCase()
    }
  }
  const a = splitPre(v1)
  const b = splitPre(v2)
  for (let i = 0; i < Math.max(a.nums.length, b.nums.length); i++) {
    const n1 = a.nums[i] || 0
    const n2 = b.nums[i] || 0
    if (n1 > n2) return 1
    if (n1 < n2) return -1
  }
  if (a.pre === b.pre) return 0
  if (!a.pre && b.pre) return 1
  if (a.pre && !b.pre) return -1
  return a.pre > b.pre ? 1 : -1
}

export function formatReleaseNotes(raw) {
  if (!raw) return []
  return String(raw)
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter(Boolean)
    .map((line) => ({
      isHeading: /^#{1,3}\s+/.test(line),
      isBullet: /^[-*•]\s+/.test(line),
      text: line
        .replace(/^#{1,6}\s+/, '')
        .replace(/^[-*•]\s+/, '')
        .replace(/\*\*([^*]+)\*\*/g, '$1')
        .replace(/`([^`]+)`/g, '$1')
    }))
    .slice(0, 8)
}

export function pickFirmwareAsset(assets) {
  if (!Array.isArray(assets)) return null
  const bins = assets.filter((a) => a.name?.toLowerCase().endsWith('.bin'))
  if (bins.length === 0) return null
  return bins.find((a) => /kiwi|esp32s3/i.test(a.name)) || bins[0]
}
