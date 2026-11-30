import React, { useState, useEffect, useRef, useCallback } from 'react'
import {
  DownloadCloud, UploadCloud, RefreshCw, FileCode, CheckCircle2, X, RotateCcw
} from 'lucide-react'
import { Tooltip } from './Tooltip'

const APP_PARTITION_LIMIT_BYTES = 2031616 // ~1.94 MB (esp32s3 default OTA app partition)
let cachedCloudRelease = null

function compareVersions(v1, v2) {
  const parse = (v) => String(v || '').replace(/^[vV]/, '').split('.').map((n) => parseInt(n, 10) || 0)
  const p1 = parse(v1)
  const p2 = parse(v2)
  for (let i = 0; i < Math.max(p1.length, p2.length); i++) {
    const n1 = p1[i] || 0
    const n2 = p2[i] || 0
    if (n1 > n2) return 1
    if (n1 < n2) return -1
  }
  return 0
}

function formatReleaseNotes(raw) {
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

export default function OtaUpdateView({
  status,
  getBaseUrl,
  ensureCsrfToken,
  onToast,
  onUploadActiveChange,
  onRebootTriggered
}) {
  const [file, setFile] = useState(null)
  const [dragOver, setDragOver] = useState(false)
  const [uploading, setUploading] = useState(false)
  const [uploadFailed, setUploadFailed] = useState(false)
  const [progress, setProgress] = useState(0)
  const [uploadStatusText, setUploadStatusText] = useState('')
  const [cloudRelease, setCloudRelease] = useState(() => cachedCloudRelease)
  const [checkingCloud, setCheckingCloud] = useState(false)
  const [cloudError, setCloudError] = useState(null)
  const [confirmInstall, setConfirmInstall] = useState(false)
  const [confirmManual, setConfirmManual] = useState(false)
  const [confirmRollback, setConfirmRollback] = useState(false)
  const [rollingBack, setRollingBack] = useState(false)
  const [installingGithub, setInstallingGithub] = useState(false)
  const [otaProgress, setOtaProgress] = useState(null)
  const [otaProgressText, setOtaProgressText] = useState('')
  const fileInputRef = useRef(null)
  const xhrRef = useRef(null)
  const csrfAbortRef = useRef(null)
  const uploadCancelledRef = useRef(false)
  const pollTimerRef = useRef(null)
  const reloadTimerRef = useRef(null)
  const manualConfirmTimerRef = useRef(null)
  const rollbackConfirmTimerRef = useRef(null)
  const installConfirmTimerRef = useRef(null)
  const unmountedRef = useRef(false)
  const onUploadActiveChangeRef = useRef(onUploadActiveChange)

  useEffect(() => {
    onUploadActiveChangeRef.current = onUploadActiveChange
  }, [onUploadActiveChange])

  const currentVer = (status?.version || '2.0').replace(/^[vV]/, '')
  const displayVersion = `v${currentVer}`

  const resolveCsrf = useCallback(async (forceRefresh = false, externalSignal = null) => {
    if (ensureCsrfToken) return ensureCsrfToken(forceRefresh, externalSignal)
    if (externalSignal?.aborted) return ''
    const controller = new AbortController()
    const timeoutId = setTimeout(() => controller.abort(), 2500)
    const onExternalAbort = () => controller.abort()
    if (externalSignal) {
      externalSignal.addEventListener('abort', onExternalAbort, { once: true })
    }
    try {
      const res = await fetch(`${getBaseUrl()}/csrf`, { signal: controller.signal })
      const data = res.ok ? await res.json().catch(() => null) : null
      return data?.csrf || data?.csrfToken || ''
    } catch {
      return ''
    } finally {
      clearTimeout(timeoutId)
      if (externalSignal) {
        externalSignal.removeEventListener('abort', onExternalAbort)
      }
    }
  }, [ensureCsrfToken, getBaseUrl])

  const fetchLatestReleaseData = useCallback(async () => {
    const res = await fetch('https://api.github.com/repos/krishh-9085/kiwi/releases/latest', {
      headers: { Accept: 'application/vnd.github.v3+json' },
      signal: AbortSignal.timeout(8000)
    })
    if (!res.ok) {
      throw new Error(`GitHub API returned status ${res.status}`)
    }
    const data = await res.json()
    const rawTag = data.tag_name || data.name || ''
    const cleanVer = rawTag.replace(/^[vV]/, '')
    const binAsset = data.assets?.find((a) => a.name?.toLowerCase().endsWith('.bin'))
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
    cachedCloudRelease = parsedRelease
    return parsedRelease
  }, [currentVer])

  const checkGithubReleases = useCallback(async (forceOrEvent = false) => {
    const force = forceOrEvent === true || (typeof forceOrEvent === 'object' && forceOrEvent !== null)
    if (!force && cachedCloudRelease) {
      setCloudRelease(cachedCloudRelease)
      return
    }
    setCheckingCloud(true)
    setCloudError(null)
    try {
      const parsedRelease = await fetchLatestReleaseData()
      setCloudRelease(parsedRelease)
    } catch (err) {
      console.warn('Failed to check GitHub releases:', err)
      setCloudError('Unable to check GitHub repository directly.')
    } finally {
      setCheckingCloud(false)
    }
  }, [fetchLatestReleaseData])

  const startOtaPoll = useCallback((initialSeen = false) => {
    if (pollTimerRef.current) clearInterval(pollTimerRef.current)
    if (reloadTimerRef.current) clearTimeout(reloadTimerRef.current)
    let sawActive = initialSeen
    let disconnectCount = 0
    let idleAfterStartCount = 0
    let inFlight = false
    const MAX_DISCONNECT_POLLS = 45

    pollTimerRef.current = setInterval(async () => {
      if (document.hidden || inFlight) return
      inFlight = true
      try {
        const sRes = await fetch(`${getBaseUrl()}/ota/status`, {
          signal: AbortSignal.timeout(2500)
        })
        if (sRes.ok) {
          disconnectCount = 0
          const sData = await sRes.json()
          setOtaProgress(sData)
          if (sData.state === 'starting') {
            sawActive = true
            setOtaProgressText('Preparing GitHub OTA download...')
          } else if (sData.state === 'downloading') {
            sawActive = true
            const readKb = ((sData.bytes_read || 0) / 1024).toFixed(0)
            const totalText = sData.bytes_total > 0
              ? ` (${readKb} KB / ${(sData.bytes_total / 1024).toFixed(0)} KB)`
              : ` (${readKb} KB)`
            setOtaProgressText(`Downloading... ${sData.progress || 0}%${totalText}`)
          } else if (sData.state === 'flashing') {
            sawActive = true
            setOtaProgressText(`Flashing OTA partition... ${sData.progress || 0}%`)
          } else if (sData.state === 'success') {
            clearInterval(pollTimerRef.current)
            pollTimerRef.current = null
            setOtaProgressText('Update installed! Kiwi is rebooting...')
            onToast('OTA Update successful! Rebooting...')
            if (onRebootTriggered) {
              onRebootTriggered('Wireless OTA installed! Kiwi is rebooting...')
            } else {
              reloadTimerRef.current = setTimeout(() => window.location.reload(), 5000)
            }
          } else if (sData.state === 'error') {
            clearInterval(pollTimerRef.current)
            pollTimerRef.current = null
            setOtaProgressText(`OTA Error: ${sData.error || 'Download failed'}`)
            setInstallingGithub(false)
            onToast(`OTA Error: ${sData.error || 'Failed'}`)
          } else if (sData.state === 'idle') {
            if (sawActive || disconnectCount >= 2) {
              clearInterval(pollTimerRef.current)
              pollTimerRef.current = null
              setInstallingGithub(false)
              setOtaProgressText('Kiwi rebooted with updated firmware!')
              onToast('OTA update complete! Reconnecting console...')
              if (onRebootTriggered) {
                onRebootTriggered('OTA complete! Reconnecting to Kiwi...')
              } else {
                reloadTimerRef.current = setTimeout(() => window.location.reload(), 1200)
              }
            } else {
              idleAfterStartCount += 1
              if (idleAfterStartCount >= 5) {
                clearInterval(pollTimerRef.current)
                pollTimerRef.current = null
                setOtaProgressText('')
                setInstallingGithub(false)
                onToast('OTA session returned idle — check connection and retry.')
              }
            }
          }
        }
      } catch {
        disconnectCount += 1
        if (disconnectCount > MAX_DISCONNECT_POLLS) {
          clearInterval(pollTimerRef.current)
          pollTimerRef.current = null
          setInstallingGithub(false)
          if (sawActive) {
            setOtaProgressText('Reboot taking longer than expected — waiting on reconnect...')
            if (onRebootTriggered) {
              onRebootTriggered('Kiwi rebooting after OTA... Checking status...')
            } else {
              onToast('Connection lost while updating — please refresh once Kiwi reconnects.')
            }
          } else {
            setOtaProgressText('Lost connection to Kiwi during OTA check.')
            onToast('Lost connection to Kiwi while polling OTA status.')
          }
        } else if (sawActive) {
          setOtaProgressText('Kiwi is rebooting... Waiting for reconnect...')
        }
      } finally {
        inFlight = false
      }
    }, 800)
  }, [getBaseUrl, onToast, onRebootTriggered])

  useEffect(() => {
    unmountedRef.current = false
    uploadCancelledRef.current = false
    const pollTimer = pollTimerRef
    const reloadTimer = reloadTimerRef
    const manualTimer = manualConfirmTimerRef
    const rollbackTimer = rollbackConfirmTimerRef
    const installTimer = installConfirmTimerRef
    return () => {
      unmountedRef.current = true
      uploadCancelledRef.current = true
      if (csrfAbortRef.current) {
        try { csrfAbortRef.current.abort() } catch { }
        csrfAbortRef.current = null
      }
      if (pollTimer.current) clearInterval(pollTimer.current)
      if (reloadTimer.current) clearTimeout(reloadTimer.current)
      if (manualTimer.current) clearTimeout(manualTimer.current)
      if (rollbackTimer.current) clearTimeout(rollbackTimer.current)
      if (installTimer.current) clearTimeout(installTimer.current)
      if (xhrRef.current) {
        try { xhrRef.current.abort() } catch { }
        xhrRef.current = null
      }
      if (onUploadActiveChangeRef.current) onUploadActiveChangeRef.current(false)
    }
  }, [])

  useEffect(() => {
    let cancelled = false
    if (!cachedCloudRelease) {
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
            setCloudError('Unable to check GitHub repository directly.')
          }
        })
    }
    fetch(`${getBaseUrl()}/ota/status`, { signal: AbortSignal.timeout(2000) })
      .then((res) => (res.ok ? res.json() : null))
      .then((sData) => {
        if (!cancelled && sData?.running) {
          setInstallingGithub(true)
          setOtaProgress(sData)
          setOtaProgressText(`Resuming OTA status (${sData.progress || 0}%)...`)
          startOtaPoll(true)
        }
      })
      .catch(() => {})
    return () => {
      cancelled = true
    }
  }, [fetchLatestReleaseData, getBaseUrl, startOtaPoll])

  const selectFirmwareFile = async (selected) => {
    if (!selected) return
    if (!selected.name.toLowerCase().endsWith('.bin')) {
      onToast('Please select a compiled firmware .bin file!')
      if (fileInputRef.current) fileInputRef.current.value = ''
      return
    }
    if (selected.size < 4096) {
      onToast('Invalid firmware: .bin file is smaller than 4 KB!')
      if (fileInputRef.current) fileInputRef.current.value = ''
      return
    }
    try {
      const header = new Uint8Array(await selected.slice(0, 1).arrayBuffer())
      if (header[0] !== 0xE9) {
        onToast('Invalid ESP32 firmware binary (missing 0xE9 magic header)')
        if (fileInputRef.current) fileInputRef.current.value = ''
        return
      }
    } catch {
      onToast('Unable to inspect selected firmware file')
      return
    }
    setConfirmManual(false)
    setUploadFailed(false)
    setUploadStatusText('')
    setProgress(0)
    setFile(selected)
    onToast(`Selected: ${selected.name} (${(selected.size / 1024 / 1024).toFixed(2)} MB)`)
  }

  const handleFileChange = (e) => {
    if (e.target.files && e.target.files[0]) {
      selectFirmwareFile(e.target.files[0])
    }
  }

  const handleDrop = (e) => {
    e.preventDefault()
    setDragOver(false)
    if (e.dataTransfer?.files?.[0]) {
      selectFirmwareFile(e.dataTransfer.files[0])
    }
  }

  const handleClearFile = (e) => {
    e.stopPropagation()
    setConfirmManual(false)
    setUploadFailed(false)
    setUploadStatusText('')
    setProgress(0)
    setFile(null)
    if (fileInputRef.current) fileInputRef.current.value = ''
  }

  const handleAbortUpload = () => {
    uploadCancelledRef.current = true
    if (csrfAbortRef.current) {
      try { csrfAbortRef.current.abort() } catch { }
      csrfAbortRef.current = null
    }
    if (xhrRef.current) {
      const activeXhr = xhrRef.current
      xhrRef.current = null
      try { activeXhr.abort() } catch { }
    }
    if (onUploadActiveChange) onUploadActiveChange(false)
    setUploadFailed(false)
    setUploadStatusText('Upload cancelled.')
    setProgress(0)
    setUploading(false)
    onToast('Manual firmware upload cancelled')
  }

  const partitionLimitBytes = (status?.flash?.total > 0) ? status.flash.total : APP_PARTITION_LIMIT_BYTES
  const partitionLimitMb = (partitionLimitBytes / 1024 / 1024).toFixed(2)

  const handleUploadFirmware = async (e) => {
    e.preventDefault()
    if (!file || uploading) return

    if (file.size > partitionLimitBytes) {
      const msg = `Firmware (${(file.size / 1024 / 1024).toFixed(2)} MB) exceeds ${partitionLimitMb} MB OTA partition limit!`
      setUploadFailed(true)
      setUploadStatusText(msg)
      onToast(`Error: ${msg}`)
      return
    }

    if (status?.busy || installingGithub || otaProgress?.running) {
      const msg = 'Kiwi is busy right now — wait or cancel active operation first.'
      setUploadFailed(true)
      setUploadStatusText(msg)
      onToast(msg)
      return
    }

    if (!confirmManual) {
      setConfirmManual(true)
      if (manualConfirmTimerRef.current) clearTimeout(manualConfirmTimerRef.current)
      manualConfirmTimerRef.current = setTimeout(() => setConfirmManual(false), 5000)
      return
    }

    if (manualConfirmTimerRef.current) clearTimeout(manualConfirmTimerRef.current)
    setConfirmManual(false)
    uploadCancelledRef.current = false
    setUploadFailed(false)
    setUploading(true)
    setProgress(0)
    setUploadStatusText('Preparing OTA upload...')
    if (onUploadActiveChange) onUploadActiveChange(true)

    const url = `${getBaseUrl()}/update`
    try {
      const targetUrl = new URL(url, window.location.href)
      if (targetUrl.origin !== window.location.origin) {
        const msg = `Cross-origin upload blocked (${window.location.origin} -> ${targetUrl.origin}). Open Kiwi's IP/kiwi.local directly to upload.`
        setUploadFailed(true)
        setUploadStatusText(msg)
        setUploading(false)
        if (onUploadActiveChange) onUploadActiveChange(false)
        onToast('Open Kiwi web dashboard directly for manual .bin flash')
        return
      }
    } catch { }

    const finishStopped = (failed, text, toastMsg) => {
      if (onUploadActiveChange) onUploadActiveChange(false)
      setUploadFailed(failed)
      setUploadStatusText(text)
      setUploading(false)
      if (toastMsg) onToast(toastMsg)
    }

    const fetchUploadCsrf = async (forceRefresh) => {
      const ctrl = new AbortController()
      csrfAbortRef.current = ctrl
      try {
        return await resolveCsrf(forceRefresh, ctrl.signal)
      } catch {
        return ''
      } finally {
        if (csrfAbortRef.current === ctrl) {
          csrfAbortRef.current = null
        }
      }
    }

    const startXhrUpload = (tok, attempt) => {
      if (uploadCancelledRef.current || unmountedRef.current) return
      const xhr = new XMLHttpRequest()
      xhrRef.current = xhr
      xhr.timeout = 120000
      let lastUploadedPct = 0

      setUploadStatusText('Uploading firmware binary to Kiwi...')

      xhr.upload.addEventListener('progress', (event) => {
        if (uploadCancelledRef.current || unmountedRef.current) return
        if (event.lengthComputable) {
          const pct = Math.round((event.loaded / event.total) * 100)
          lastUploadedPct = pct
          setProgress(pct)
          setUploadStatusText(`Flashing OTA partition... ${pct}% (${(event.loaded / 1024).toFixed(0)} KB / ${(event.total / 1024).toFixed(0)} KB)`)
        }
      })

      xhr.addEventListener('load', async () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (uploadCancelledRef.current || unmountedRef.current) return
        if (xhr.status === 403 && attempt === 0) {
          setUploadStatusText('Refreshing security token and retrying upload...')
          const refreshed = await fetchUploadCsrf(true)
          if (uploadCancelledRef.current || unmountedRef.current) return
          if (refreshed && refreshed !== tok) {
            startXhrUpload(refreshed, 1)
            return
          }
        }
        if (xhr.status === 200) {
          if (onUploadActiveChange) onUploadActiveChange(false)
          setUploadFailed(false)
          setProgress(100)
          setUploadStatusText('Firmware flash successful! Kiwi is restarting...')
          onToast('Firmware update complete! Rebooting...')
          if (onRebootTriggered) {
            onRebootTriggered('Firmware flashed! Kiwi is restarting...')
          } else {
            if (reloadTimerRef.current) clearTimeout(reloadTimerRef.current)
            reloadTimerRef.current = setTimeout(() => {
              window.location.reload()
            }, 5000)
          }
        } else {
          const detail = (xhr.responseText || '').trim() || `HTTP ${xhr.status}`
          finishStopped(true, `Flash failed: ${detail}`, `Flash failed: ${detail}`)
        }
      })

      xhr.addEventListener('timeout', () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (uploadCancelledRef.current || unmountedRef.current) return
        finishStopped(
          true,
          'Upload timed out after 120s — check Wi-Fi connection and retry.',
          'Firmware upload timed out'
        )
      })

      xhr.addEventListener('error', async () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (uploadCancelledRef.current || unmountedRef.current) return
        if (lastUploadedPct >= 98) {
          try {
            const probe = await fetch(`${getBaseUrl()}/status`, { signal: AbortSignal.timeout(1500) })
            if (probe.ok) {
              finishStopped(
                true,
                'Device dropped connection before acknowledging flash.',
                'Upload failed before flash completed'
              )
              return
            }
          } catch {
            // Probe failed/timed out right after 100% upload -> device is rebooting
          }
          if (onUploadActiveChange) onUploadActiveChange(false)
          setUploadFailed(false)
          setProgress(100)
          setUploadStatusText('Firmware sent! Kiwi is restarting...')
          onToast('Firmware uploaded! Waiting for Kiwi to reboot...')
          if (onRebootTriggered) {
            onRebootTriggered('Firmware uploaded! Kiwi is restarting...')
          } else {
            if (reloadTimerRef.current) clearTimeout(reloadTimerRef.current)
            reloadTimerRef.current = setTimeout(() => {
              window.location.reload()
            }, 5000)
          }
          return
        }
        finishStopped(
          true,
          'Network error during firmware flash — check connection to Kiwi.',
          'Upload network error'
        )
      })

      xhr.addEventListener('abort', () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (unmountedRef.current) return
        setUploadFailed(false)
        setUploadStatusText('Upload cancelled.')
        setProgress(0)
        setUploading(false)
        if (onUploadActiveChange) onUploadActiveChange(false)
      })

      const formData = new FormData()
      if (tok) formData.append('_csrf', tok)
      formData.append('update', file)
      xhr.open('POST', url)
      if (tok) xhr.setRequestHeader('X-CSRF-Token', tok)
      xhr.send(formData)
    }

    try {
      const csrfToken = await fetchUploadCsrf(false)
      if (uploadCancelledRef.current || unmountedRef.current) return
      startXhrUpload(csrfToken, 0)
    } catch {
      if (!uploadCancelledRef.current && !unmountedRef.current) {
        finishStopped(true, 'Failed to prepare OTA upload.', 'Upload initialization failed')
      }
    }
  }

  const handleRollback = async () => {
    if (rollingBack || uploading || installingGithub) return
    if (!status?.flash?.canRollback) {
      onToast('No valid fallback partition slot available.')
      return
    }
    if (!confirmRollback) {
      setConfirmRollback(true)
      if (rollbackConfirmTimerRef.current) clearTimeout(rollbackConfirmTimerRef.current)
      rollbackConfirmTimerRef.current = setTimeout(() => setConfirmRollback(false), 5000)
      return
    }
    if (rollbackConfirmTimerRef.current) clearTimeout(rollbackConfirmTimerRef.current)
    setConfirmRollback(false)
    setRollingBack(true)
    try {
      const postRollback = async (tok) => fetch(`${getBaseUrl()}/ota/rollback`, {
        method: 'POST',
        headers: tok ? { 'X-CSRF-Token': tok } : {},
        signal: AbortSignal.timeout(4000)
      })
      let tok = await resolveCsrf()
      let res = await postRollback(tok)
      if (res.status === 403) {
        const refreshed = await resolveCsrf(true)
        if (refreshed && refreshed !== tok) res = await postRollback(refreshed)
      }
      const data = await res.json().catch(() => ({}))
      if (!res.ok || data.ok === false) {
        onToast(data.error || 'Rollback failed')
        setRollingBack(false)
        return
      }
      onToast('Rolling back to previous firmware slot...')
      if (onRebootTriggered) {
        onRebootTriggered('Rolling back firmware... Kiwi is rebooting...')
      }
    } catch (err) {
      onToast(`Rollback error: ${err.message}`)
      setRollingBack(false)
    }
  }

  const handleGithubInstall = async () => {
    const targetUrl = cloudRelease?.downloadUrl
    if (!targetUrl) {
      onToast('No compiled .bin asset found in this release.')
      return
    }

    if (!confirmInstall) {
      setConfirmInstall(true)
      if (installConfirmTimerRef.current) clearTimeout(installConfirmTimerRef.current)
      installConfirmTimerRef.current = setTimeout(() => setConfirmInstall(false), 5000)
      return
    }

    if (installConfirmTimerRef.current) clearTimeout(installConfirmTimerRef.current)
    setConfirmInstall(false)
    const targetTag = cloudRelease?.tag || 'Latest Release'
    setInstallingGithub(true)
    setOtaProgressText('Initiating OTA task on Kiwi...')
    onToast(`Starting wireless update to ${targetTag}...`)

    try {
      const formData = new URLSearchParams()
      formData.append('url', targetUrl)

      const postInstall = async (tok) => {
        const headers = { 'Content-Type': 'application/x-www-form-urlencoded' }
        if (tok) headers['X-CSRF-Token'] = tok
        return fetch(`${getBaseUrl()}/ota/install`, {
          method: 'POST',
          headers,
          body: formData.toString(),
          signal: AbortSignal.timeout(8000)
        })
      }

      let tok = await resolveCsrf()
      let res = await postInstall(tok)
      if (res.status === 403) {
        const refreshed = await resolveCsrf(true)
        if (refreshed && refreshed !== tok) res = await postInstall(refreshed)
      }
      const data = await res.json().catch(() => ({}))
      if (!res.ok || !data.ok) {
        onToast(`Install error: ${data.error || `HTTP ${res.status}`}`)
        setInstallingGithub(false)
        setOtaProgressText(`Install error: ${data.error || 'Failed'}`)
        return
      }

      onToast('OTA started! Streaming firmware from GitHub...')
      startOtaPoll(false)
    } catch (e) {
      onToast(`OTA install error: ${e.message}`)
      setInstallingGithub(false)
    }
  }

  const releaseLabel = cloudRelease
    ? (cloudRelease.name && cloudRelease.name.trim().toLowerCase() !== cloudRelease.tag.trim().toLowerCase()
        ? `${cloudRelease.tag} — ${cloudRelease.name}`
        : cloudRelease.tag)
    : (cloudError || 'Unavailable')

  const fileSizeMb = file ? (file.size / 1024 / 1024).toFixed(2) : null
  const fileOverLimit = file ? file.size > partitionLimitBytes : false
  const partitionPct = file ? Math.min(100, Math.round((file.size / partitionLimitBytes) * 100)) : 0

  const activeSlot = status?.flash?.slot || null
  const summaryStats = [
    { label: 'INSTALLED', value: activeSlot ? `${displayVersion} · ${activeSlot}` : displayVersion, color: 'var(--text-dark)' },
    {
      label: 'CLOUD LATEST',
      value: checkingCloud ? '...' : (cloudRelease?.tag || '—'),
      color: cloudRelease?.updateAvailable ? '#38BDF8' : 'var(--text-dark)'
    },
    { label: 'OTA LIMIT', value: `${partitionLimitMb} MB`, color: 'var(--text-dark)' }
  ]

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: '18px' }}>
      {/* Header Row */}
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '10px', flexWrap: 'nowrap' }}>
        <h1
          className="flux-main-title"
          style={{
            flex: 1,
            minWidth: 0,
            fontSize: 'clamp(19px, 5.2vw, 28px)',
            overflow: 'hidden',
            textOverflow: 'ellipsis',
            whiteSpace: 'nowrap'
          }}
        >
          OTA Firmware Flasher
        </h1>
        <Tooltip title="Refresh GitHub releases">
          <button
            type="button"
            onClick={checkGithubReleases}
            disabled={checkingCloud}
            className="flux-btn"
            style={{
              background: 'var(--card-muted)',
              color: 'var(--text-dark)',
              border: '1px solid var(--border-light)',
              boxShadow: 'none',
              padding: '6px 12px',
              borderRadius: '999px',
              fontSize: '11.5px',
              flexShrink: 0
            }}
          >
            <RefreshCw size={12} className={checkingCloud ? 'spin-fast' : ''} />
            <span>{checkingCloud ? 'Checking...' : 'Check Updates'}</span>
          </button>
        </Tooltip>
      </div>

      {/* Compact Centered Firmware Info Strip */}
      <div
        className="flux-white-card"
        style={{
          padding: '12px 8px',
          display: 'grid',
          gridTemplateColumns: 'repeat(3, minmax(0, 1fr))',
          alignItems: 'center'
        }}
      >
        {summaryStats.map((stat, idx) => (
          <div
            key={stat.label}
            style={{
              display: 'flex',
              flexDirection: 'column',
              alignItems: 'center',
              justifyContent: 'center',
              textAlign: 'center',
              padding: '0 6px',
              minWidth: 0,
              borderRight: idx < summaryStats.length - 1 ? '1px solid var(--border-light)' : 'none'
            }}
          >
            <div style={{ fontSize: '9.5px', fontWeight: 700, color: 'var(--text-muted)', letterSpacing: '0.04em' }}>
              {stat.label}
            </div>
            <div style={{
              fontSize: '14px',
              fontWeight: 800,
              color: stat.color,
              marginTop: '2px',
              maxWidth: '100%',
              overflow: 'hidden',
              textOverflow: 'ellipsis',
              whiteSpace: 'nowrap'
            }}>
              {stat.value}
            </div>
          </div>
        ))}
      </div>

      {/* Slot & Boot Safety Bar */}
      {(status?.flash?.canRollback || status?.system?.resetReason || status?.system?.coredump) && (
        <div
          className="flux-white-card"
          style={{
            padding: '10px 14px',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            gap: '10px',
            flexWrap: 'wrap'
          }}
        >
          <div style={{ display: 'flex', alignItems: 'center', gap: '10px', flexWrap: 'wrap', fontSize: '11.5px', color: 'var(--text-muted)' }}>
            {activeSlot && (
              <span>
                Active slot: <strong style={{ color: 'var(--text-dark)' }}>{activeSlot}</strong>
              </span>
            )}
            {status?.system?.resetReason && (
              <span>
                Last boot: <strong style={{ color: 'var(--text-dark)' }}>{status.system.resetReason}</strong>
              </span>
            )}
            {status?.system?.coredump && (
              <span
                style={{
                  display: 'inline-flex',
                  alignItems: 'center',
                  gap: '6px',
                  padding: '2px 8px',
                  borderRadius: '999px',
                  background: 'rgba(245, 158, 11, 0.14)',
                  border: '1px solid rgba(245, 158, 11, 0.35)',
                  color: '#F59E0B',
                  fontSize: '10.5px',
                  fontWeight: 700
                }}
                title={status.system.coredumpReason || 'Crash dump recorded in flash'}
              >
                <span>
                  Crash dump{status.system.coredumpTask ? ` (${status.system.coredumpTask})` : ''}
                </span>
                <button
                  type="button"
                  onClick={async () => {
                    try {
                      let tok = await resolveCsrf()
                      let res = await fetch(`${getBaseUrl()}/do?clearcoredump=1`, {
                        method: 'POST',
                        headers: tok ? { 'X-CSRF-Token': tok } : {},
                        signal: AbortSignal.timeout(5000)
                      })
                      if (res.status === 403) {
                        const refreshed = await resolveCsrf(true)
                        if (refreshed && refreshed !== tok) {
                          res = await fetch(`${getBaseUrl()}/do?clearcoredump=1`, {
                            method: 'POST',
                            headers: { 'X-CSRF-Token': refreshed },
                            signal: AbortSignal.timeout(5000)
                          })
                        }
                      }
                      if (res.ok) onToast('Crash dump cleared from flash')
                      else onToast('Failed to clear crash dump')
                    } catch {
                      onToast('Failed to clear crash dump')
                    }
                  }}
                  style={{
                    background: 'transparent',
                    border: 'none',
                    color: 'inherit',
                    fontWeight: 800,
                    fontSize: '10px',
                    cursor: 'pointer',
                    padding: 0,
                    textDecoration: 'underline'
                  }}
                >
                  Clear
                </button>
              </span>
            )}
          </div>
          {status?.flash?.canRollback && (
            <button
              type="button"
              onClick={handleRollback}
              disabled={rollingBack || uploading || installingGithub}
              className="flux-btn"
              style={{
                padding: '6px 12px',
                fontSize: '11.5px',
                borderRadius: '999px',
                background: confirmRollback ? '#D97706' : 'var(--card-muted)',
                color: confirmRollback ? '#FFFFFF' : 'var(--text-dark)',
                border: confirmRollback ? '1px solid #F59E0B' : '1px solid var(--border-light)',
                boxShadow: 'none'
              }}
            >
              <RotateCcw size={12} />
              <span>
                {rollingBack
                  ? 'Rolling Back...'
                  : (confirmRollback ? 'Tap Again to Rollback' : 'Rollback Previous Slot')}
              </span>
            </button>
          )}
        </div>
      )}

      <div className="flux-grid-2">
        {/* Manual .bin Upload Card */}
        <div className="flux-white-card" style={{ display: 'flex', flexDirection: 'column', gap: '14px' }}>
          <div className="flux-card-header" style={{ marginBottom: 0 }}>
            <span className="flux-card-title">
              <UploadCloud size={16} />
              <span>Manual Upload (.bin)</span>
            </span>
          </div>

          <p style={{ fontSize: '12.5px', color: 'var(--text-muted)', margin: 0, lineHeight: 1.45 }}>
            Select or drop a compiled binary from <code style={{ color: 'var(--text-dark)' }}>.pio/build/esp32s3/firmware.bin</code>.
          </p>

          {/* Drag & Drop Selector */}
          <div
            role="button"
            tabIndex={0}
            aria-label="Select or drop compiled firmware binary"
            onClick={() => fileInputRef.current && fileInputRef.current.click()}
            onKeyDown={(e) => {
              if (e.key === 'Enter' || e.key === ' ') {
                e.preventDefault()
                fileInputRef.current?.click()
              }
            }}
            onDragOver={(e) => { e.preventDefault(); setDragOver(true) }}
            onDragLeave={() => setDragOver(false)}
            onDrop={handleDrop}
            style={{
              border: dragOver
                ? '2px dashed #38BDF8'
                : (fileOverLimit ? '2px dashed #F43F5E' : '1.5px dashed var(--border-dark)'),
              borderRadius: '16px',
              padding: '20px 16px',
              textAlign: 'center',
              cursor: 'pointer',
              background: dragOver ? 'rgba(56, 189, 248, 0.08)' : 'var(--card-subtle)',
              display: 'flex',
              flexDirection: 'column',
              alignItems: 'center',
              gap: '10px',
              position: 'relative',
              transition: 'border-color 0.15s ease, background 0.15s ease'
            }}
          >
            <input
              ref={fileInputRef}
              type="file"
              accept=".bin"
              onChange={handleFileChange}
              style={{ display: 'none' }}
            />

            {file && !uploading && (
              <button
                type="button"
                className="flux-hit-btn"
                onClick={handleClearFile}
                aria-label="Clear selected binary"
                style={{
                  position: 'absolute',
                  top: '10px',
                  right: '10px',
                  background: 'var(--card-muted)',
                  border: '1px solid var(--border-light)',
                  color: 'var(--text-muted)',
                  borderRadius: '50%',
                  width: '24px',
                  height: '24px',
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'center',
                  cursor: 'pointer',
                  padding: 0
                }}
              >
                <X size={13} />
              </button>
            )}

            <div style={{
              width: '42px',
              height: '42px',
              borderRadius: '50%',
              background: file ? 'rgba(56, 189, 248, 0.14)' : 'var(--card-muted)',
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'center'
            }}>
              <FileCode size={20} color={fileOverLimit ? '#F43F5E' : (file ? '#38BDF8' : 'var(--text-muted)')} />
            </div>

            <div style={{ maxWidth: '100%' }}>
              <p style={{
                fontSize: '13px',
                fontWeight: 700,
                color: 'var(--text-dark)',
                margin: 0,
                overflow: 'hidden',
                textOverflow: 'ellipsis',
                whiteSpace: 'nowrap'
              }}>
                {file ? file.name : 'Click or drop firmware .bin file'}
              </p>
              <p style={{ fontSize: '11.5px', color: fileOverLimit ? '#F43F5E' : 'var(--text-muted)', margin: '4px 0 0' }}>
                {file
                  ? `${fileSizeMb} MB (${partitionPct}% of ${partitionLimitMb} MB partition)${fileOverLimit ? ' — too large' : ''}`
                  : `ESP32-S3 OTA partition max: ${partitionLimitMb} MB`}
              </p>
            </div>
          </div>

          {(uploading || uploadStatusText) && (
            <div>
              <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '11.5px', marginBottom: '6px', gap: '8px' }}>
                <span style={{ fontWeight: 600, color: uploadFailed ? '#F43F5E' : 'var(--text-dark)' }}>{uploadStatusText}</span>
                {uploading && <strong>{progress}%</strong>}
              </div>
              {uploading && (
                <div style={{ height: '7px', background: 'var(--slider-track)', borderRadius: '999px', overflow: 'hidden' }}>
                  <div style={{
                    height: '100%',
                    width: `${progress}%`,
                    background: '#0EA5E9',
                    transition: 'width 0.15s ease'
                  }} />
                </div>
              )}
            </div>
          )}

          <div style={{ display: 'flex', gap: '8px', flexWrap: 'wrap' }}>
            <button
              type="button"
              onClick={handleUploadFirmware}
              disabled={!file || uploading || fileOverLimit}
              className="flux-btn"
              style={{
                flex: 1,
                padding: '11px 16px',
                justifyContent: 'center',
                background: confirmManual ? '#D97706' : undefined,
                color: confirmManual ? '#FFFFFF' : undefined,
                boxShadow: (!file || uploading || fileOverLimit) ? 'none' : undefined
              }}
            >
              <UploadCloud size={15} />
              <span>
                {uploading
                  ? `Flashing ${progress}%...`
                  : (confirmManual ? 'Tap Again to Flash .bin' : 'Flash Firmware to Kiwi')}
              </span>
            </button>
            {uploading && (
              <button
                type="button"
                onClick={handleAbortUpload}
                className="flux-btn"
                style={{
                  padding: '11px 14px',
                  background: 'rgba(239, 68, 68, 0.12)',
                  color: '#EF4444',
                  border: '1px solid rgba(239, 68, 68, 0.3)',
                  boxShadow: 'none'
                }}
              >
                <X size={14} />
                <span>Cancel</span>
              </button>
            )}
          </div>
        </div>

        {/* GitHub Wireless Update Card */}
        <div className="flux-white-card" style={{ display: 'flex', flexDirection: 'column', justifyContent: 'space-between', gap: '14px' }}>
          <div style={{ display: 'flex', flexDirection: 'column', gap: '12px' }}>
            <div className="flux-card-header" style={{ marginBottom: 0, gap: '10px' }}>
              <span className="flux-card-title">
                <DownloadCloud size={16} />
                <span>GitHub Cloud Releases</span>
              </span>
              <span style={{
                background: (cloudRelease && !cloudRelease.updateAvailable) ? 'rgba(16, 185, 129, 0.12)' : 'var(--card-muted)',
                border: (cloudRelease && !cloudRelease.updateAvailable) ? '1px solid rgba(16, 185, 129, 0.28)' : '1px solid var(--border-light)',
                padding: '3px 9px',
                borderRadius: '999px',
                fontSize: '10.5px',
                fontWeight: 700,
                color: (cloudRelease && !cloudRelease.updateAvailable) ? '#10B981' : 'var(--text-muted)',
                whiteSpace: 'nowrap',
                flexShrink: 0
              }}>
                {(cloudRelease && !cloudRelease.updateAvailable) ? `${displayVersion} · Latest` : `${displayVersion} Installed`}
              </span>
            </div>

            <div style={{
              background: 'var(--card-subtle)',
              border: '1px solid var(--border-light)',
              padding: '14px',
              borderRadius: '14px',
              display: 'flex',
              flexDirection: 'column',
              gap: '8px'
            }}>
              <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: '8px', fontSize: '12.5px' }}>
                <span style={{ color: 'var(--text-muted)', fontWeight: 600 }}>Latest Release</span>
                <strong style={{ color: cloudRelease?.updateAvailable ? '#38BDF8' : 'var(--text-dark)', textAlign: 'right' }}>
                  {checkingCloud ? 'Checking GitHub...' : releaseLabel}
                </strong>
              </div>

              {cloudRelease?.binName && (
                <div style={{ fontSize: '11.5px', color: 'var(--text-muted)', display: 'flex', justifyContent: 'space-between' }}>
                  <span>Binary Asset</span>
                  <strong style={{ color: 'var(--text-dark)' }}>
                    {cloudRelease.binName} ({(cloudRelease.binSize / 1024 / 1024).toFixed(2)} MB)
                  </strong>
                </div>
              )}

              {cloudRelease?.noteLines?.length > 0 && (
                <div style={{
                  marginTop: '4px',
                  paddingTop: '8px',
                  borderTop: '1px solid var(--border-light)',
                  maxHeight: '115px',
                  overflowY: 'auto',
                  display: 'flex',
                  flexDirection: 'column',
                  gap: '4px'
                }}>
                  {cloudRelease.noteLines.map((ln, idx) => (
                    <div
                      key={idx}
                      style={{
                        fontSize: ln.isHeading ? '12px' : '11.5px',
                        fontWeight: ln.isHeading ? 700 : 400,
                        color: ln.isHeading ? 'var(--text-dark)' : 'var(--text-muted)',
                        lineHeight: 1.4,
                        paddingLeft: ln.isBullet ? '8px' : 0
                      }}
                    >
                      {ln.isBullet ? `• ${ln.text}` : ln.text}
                    </div>
                  ))}
                </div>
              )}
            </div>

            {installingGithub && (
              <div>
                <div style={{ display: 'flex', justifyContent: 'space-between', fontSize: '11.5px', marginBottom: '6px', color: 'var(--text-dark)' }}>
                  <span>{otaProgressText || 'Downloading firmware from GitHub...'}</span>
                  <strong>{otaProgress?.progress || 0}%</strong>
                </div>
                <div style={{ height: '7px', background: 'var(--card-muted)', borderRadius: '999px', overflow: 'hidden' }}>
                  <div style={{
                    height: '100%',
                    width: `${otaProgress?.progress || 0}%`,
                    background: '#0EA5E9',
                    transition: 'width 0.15s ease'
                  }} />
                </div>
              </div>
            )}
          </div>

          <div style={{ display: 'flex', flexDirection: 'column', gap: '8px' }}>
            <button
              type="button"
              onClick={cloudError && !cloudRelease ? checkGithubReleases : handleGithubInstall}
              disabled={
                installingGithub ||
                checkingCloud ||
                (!cloudRelease && !cloudError) ||
                (!cloudRelease?.updateAvailable && Boolean(cloudRelease) && !confirmInstall) ||
                (cloudRelease?.updateAvailable && !cloudRelease?.hasBin)
              }
              className="flux-btn"
              style={{
                padding: '11px 16px',
                justifyContent: 'center',
                background: installingGithub
                  ? 'var(--card-muted)'
                  : (confirmInstall
                    ? '#D97706'
                    : (cloudRelease?.updateAvailable
                      ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)'
                      : (cloudRelease ? 'rgba(16, 185, 129, 0.12)' : 'var(--card-muted)'))),
                color: installingGithub
                  ? 'var(--text-muted)'
                  : (confirmInstall || cloudRelease?.updateAvailable
                    ? '#FFFFFF'
                    : (cloudRelease ? '#10B981' : 'var(--text-muted)')),
                border: (!cloudRelease?.updateAvailable && cloudRelease && !confirmInstall)
                  ? '1px solid rgba(16, 185, 129, 0.28)'
                  : '1px solid var(--border-light)',
                boxShadow: (cloudRelease?.updateAvailable && !confirmInstall) ? '0 3px 12px rgba(14, 165, 233, 0.28)' : 'none',
                cursor: (!cloudRelease?.updateAvailable && cloudRelease && !confirmInstall) ? 'default' : 'pointer'
              }}
            >
              {cloudRelease && !cloudRelease.updateAvailable && !confirmInstall ? (
                <CheckCircle2 size={15} color="#10B981" />
              ) : (
                <DownloadCloud size={15} />
              )}
              <span>
                {installingGithub
                  ? 'Installing Over Wi-Fi...'
                  : (checkingCloud
                    ? 'Checking GitHub Releases...'
                    : (confirmInstall
                      ? `Tap Again to Flash ${cloudRelease?.tag}`
                      : (cloudRelease?.updateAvailable
                        ? `Install ${cloudRelease.tag} Wirelessly`
                        : (cloudRelease
                          ? `Up to Date (${cloudRelease.tag})`
                          : (cloudError ? 'Retry Checking GitHub' : 'Firmware is Up to Date')))))}
              </span>
            </button>

            {cloudRelease && !cloudRelease.updateAvailable && cloudRelease.hasBin && !installingGithub && (
              <div style={{ textAlign: 'center' }}>
                <button
                  type="button"
                  onClick={handleGithubInstall}
                  style={{
                    background: 'transparent',
                    border: 'none',
                    color: 'var(--text-muted)',
                    fontSize: '11px',
                    textDecoration: 'underline',
                    cursor: 'pointer'
                  }}
                >
                  {confirmInstall ? `Confirm reinstall ${cloudRelease.tag}` : `Reinstall ${cloudRelease.tag} anyway`}
                </button>
              </div>
            )}
          </div>
        </div>
      </div>
    </div>
  )
}
