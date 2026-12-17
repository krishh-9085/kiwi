import { useState, useRef, useEffect } from 'react'

export function useManualUpload({
  status,
  partitionLimitBytes,
  partitionLimitMb,
  hasOtaSlot,
  installingGithub,
  otaRunning,
  getBaseUrl,
  resolveCsrf,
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
  const [confirmManual, setConfirmManual] = useState(false)

  const fileInputRef = useRef(null)
  const xhrRef = useRef(null)
  const csrfAbortRef = useRef(null)
  const uploadCancelledRef = useRef(false)
  const reloadTimerRef = useRef(null)
  const manualConfirmTimerRef = useRef(null)
  const unmountedRef = useRef(false)
  const onUploadActiveChangeRef = useRef(onUploadActiveChange)

  useEffect(() => {
    onUploadActiveChangeRef.current = onUploadActiveChange
  }, [onUploadActiveChange])

  useEffect(() => {
    unmountedRef.current = false
    uploadCancelledRef.current = false
    return () => {
      unmountedRef.current = true
      uploadCancelledRef.current = true
      if (csrfAbortRef.current) {
        try { csrfAbortRef.current.abort() } catch { /* ignore */ }
        csrfAbortRef.current = null
      }
      if (reloadTimerRef.current) clearTimeout(reloadTimerRef.current)
      if (manualConfirmTimerRef.current) clearTimeout(manualConfirmTimerRef.current)
      if (xhrRef.current) {
        try { xhrRef.current.abort() } catch { /* ignore */ }
        xhrRef.current = null
      }
      onUploadActiveChangeRef.current?.(false)
    }
  }, [])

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
    if (e.target.files?.[0]) selectFirmwareFile(e.target.files[0])
  }

  const handleDrop = (e) => {
    e.preventDefault()
    setDragOver(false)
    if (e.dataTransfer?.files?.[0]) selectFirmwareFile(e.dataTransfer.files[0])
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
      try { csrfAbortRef.current.abort() } catch { /* ignore */ }
      csrfAbortRef.current = null
    }
    if (xhrRef.current) {
      const activeXhr = xhrRef.current
      xhrRef.current = null
      try { activeXhr.abort() } catch { /* ignore */ }
    }
    onUploadActiveChange?.(false)
    setUploadFailed(false)
    setUploadStatusText('Upload cancelled.')
    setProgress(0)
    setUploading(false)
    onToast('Manual firmware upload cancelled')
  }

  const handleUploadFirmware = async (e) => {
    e.preventDefault()
    if (!file || uploading) return
    if (!hasOtaSlot) {
      onToast('Web OTA is unavailable on single-app partition layout (partitions_usb_4mb.csv).')
      return
    }
    if (file.size > partitionLimitBytes) {
      const msg = `Firmware (${(file.size / 1024 / 1024).toFixed(2)} MB) exceeds ${partitionLimitMb} MB OTA partition limit!`
      setUploadFailed(true)
      setUploadStatusText(msg)
      onToast(`Error: ${msg}`)
      return
    }
    if (status?.busy || installingGithub || otaRunning) {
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
    onUploadActiveChange?.(true)

    const url = `${getBaseUrl()}/update`
    try {
      const targetUrl = new URL(url, window.location.href)
      if (targetUrl.origin !== window.location.origin) {
        const msg = `Cross-origin upload blocked (${window.location.origin} -> ${targetUrl.origin}). Open Kiwi's IP/kiwi.local directly to upload.`
        setUploadFailed(true)
        setUploadStatusText(msg)
        setUploading(false)
        onUploadActiveChange?.(false)
        onToast('Open Kiwi web dashboard directly for manual .bin flash')
        return
      }
    } catch { /* ignore */ }

    const finishStopped = (failed, text, toastMsg) => {
      onUploadActiveChange?.(false)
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
        if (csrfAbortRef.current === ctrl) csrfAbortRef.current = null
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
          const phase = pct < 100 ? 'Uploading firmware to Kiwi...' : 'Verifying & flashing OTA partition...'
          setUploadStatusText(`${phase} ${pct}% (${(event.loaded / 1024).toFixed(0)} KB / ${(event.total / 1024).toFixed(0)} KB)`)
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
          onUploadActiveChange?.(false)
          setUploadFailed(false)
          setProgress(100)
          setUploadStatusText('Firmware flash successful! Kiwi is restarting...')
          onToast('Firmware update complete! Rebooting...')
          if (onRebootTriggered) onRebootTriggered('Firmware flashed! Kiwi is restarting...')
          else reloadTimerRef.current = setTimeout(() => window.location.reload(), 5000)
        } else {
          const detail = (xhr.responseText || '').trim() || `HTTP ${xhr.status}`
          finishStopped(true, `Flash failed: ${detail}`, `Flash failed: ${detail}`)
        }
      })

      xhr.addEventListener('timeout', () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (uploadCancelledRef.current || unmountedRef.current) return
        finishStopped(true, 'Upload timed out after 120s — check Wi-Fi connection and retry.', 'Firmware upload timed out')
      })

      xhr.addEventListener('error', async () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (uploadCancelledRef.current || unmountedRef.current) return
        if (lastUploadedPct >= 98) {
          try {
            const probe = await fetch(`${getBaseUrl()}/status`, { signal: AbortSignal.timeout(1500) })
            if (probe.ok) {
              finishStopped(true, 'Device dropped connection before acknowledging flash.', 'Upload failed before flash completed')
              return
            }
          } catch { /* probe failed -> device rebooting */ }
          onUploadActiveChange?.(false)
          setUploadFailed(false)
          setProgress(100)
          setUploadStatusText('Firmware sent! Kiwi is restarting...')
          onToast('Firmware uploaded! Waiting for Kiwi to reboot...')
          if (onRebootTriggered) onRebootTriggered('Firmware uploaded! Kiwi is restarting...')
          else reloadTimerRef.current = setTimeout(() => window.location.reload(), 5000)
          return
        }
        finishStopped(true, 'Network error during firmware flash — check connection to Kiwi.', 'Upload network error')
      })

      xhr.addEventListener('abort', () => {
        if (xhrRef.current === xhr) xhrRef.current = null
        if (unmountedRef.current) return
        setUploadFailed(false)
        setUploadStatusText('Upload cancelled.')
        setProgress(0)
        setUploading(false)
        onUploadActiveChange?.(false)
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

  return {
    file,
    dragOver,
    setDragOver,
    uploading,
    uploadFailed,
    progress,
    uploadStatusText,
    confirmManual,
    fileInputRef,
    handleFileChange,
    handleDrop,
    handleClearFile,
    handleAbortUpload,
    handleUploadFirmware
  }
}
