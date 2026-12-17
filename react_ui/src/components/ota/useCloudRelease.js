import { useState, useCallback, useEffect } from 'react'
import {
  compareVersions,
  formatReleaseNotes,
  getCachedCloudRelease,
  setCachedCloudRelease,
  pickFirmwareAsset
} from './otaUtils'

export function useCloudRelease(currentVer) {
  const [cloudRelease, setCloudRelease] = useState(() => getCachedCloudRelease())
  const [checkingCloud, setCheckingCloud] = useState(false)
  const [cloudError, setCloudError] = useState(null)

  const fetchLatestReleaseData = useCallback(async () => {
    const res = await fetch('https://api.github.com/repos/krishh-9085/kiwi/releases/latest', {
      headers: { Accept: 'application/vnd.github.v3+json' },
      signal: AbortSignal.timeout(8000)
    })
    if (res.status === 403) {
      throw new Error('GitHub API rate limit reached — try again in a few minutes.')
    }
    if (!res.ok) {
      throw new Error(`GitHub API returned status ${res.status}`)
    }
    const data = await res.json()
    const rawTag = data.tag_name || data.name || ''
    const cleanVer = rawTag.replace(/^[vV]/, '')
    const binAsset = pickFirmwareAsset(data.assets)
    const isNewer = compareVersions(cleanVer, currentVer) > 0

    const parsedRelease = {
      tag: rawTag,
      version: cleanVer,
      name: data.name || rawTag,
      downloadUrl: binAsset?.browser_download_url || '',
      binName: binAsset?.name || '',
      binSize: binAsset?.size || 0,
      noteLines: formatReleaseNotes(data.body),
      updateAvailable: isNewer,
      hasBin: Boolean(binAsset)
    }
    setCachedCloudRelease(parsedRelease)
    return parsedRelease
  }, [currentVer])

  const checkGithubReleases = useCallback(async (forceOrEvent = false) => {
    const force = forceOrEvent === true || (typeof forceOrEvent === 'object' && forceOrEvent !== null)
    const cached = getCachedCloudRelease()
    if (!force && cached) {
      setCloudRelease(cached)
      return
    }
    setCheckingCloud(true)
    setCloudError(null)
    try {
      const parsedRelease = await fetchLatestReleaseData()
      setCloudRelease(parsedRelease)
    } catch (err) {
      console.warn('Failed to check GitHub releases:', err)
      setCloudError(err?.message?.includes('rate limit') ? err.message : 'Unable to check GitHub repository directly.')
    } finally {
      setCheckingCloud(false)
    }
  }, [fetchLatestReleaseData])

  useEffect(() => {
    let cancelled = false
    if (!getCachedCloudRelease()) {
      fetchLatestReleaseData()
        .then((parsed) => {
          if (!cancelled) {
            setCloudRelease(parsed)
            setCloudError(null)
          }
        })
        .catch((err) => {
          if (!cancelled) {
            console.warn('Failed to check GitHub releases:', err)
            setCloudError(err?.message?.includes('rate limit') ? err.message : 'Unable to check GitHub repository directly.')
          }
        })
    }
    return () => { cancelled = true }
  }, [fetchLatestReleaseData])

  return { cloudRelease, checkingCloud, cloudError, checkGithubReleases }
}
