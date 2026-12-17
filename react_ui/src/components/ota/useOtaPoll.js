import { useState, useRef, useCallback, useEffect } from 'react'

export function useOtaPoll({ getBaseUrl, onToast, onRebootTriggered }) {
  const [installingGithub, setInstallingGithub] = useState(false)
  const [otaProgress, setOtaProgress] = useState(null)
  const [otaProgressText, setOtaProgressText] = useState('')
  const pollTimerRef = useRef(null)
  const reloadTimerRef = useRef(null)

  const stopPoll = useCallback(() => {
    if (pollTimerRef.current) {
      clearInterval(pollTimerRef.current)
      pollTimerRef.current = null
    }
  }, [])

  const startOtaPoll = useCallback((initialSeen = false) => {
    stopPoll()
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
            stopPoll()
            setOtaProgressText('Update installed! Kiwi is rebooting...')
            onToast('OTA Update successful! Rebooting...')
            if (onRebootTriggered) {
              onRebootTriggered('Wireless OTA installed! Kiwi is rebooting...')
            } else {
              reloadTimerRef.current = setTimeout(() => window.location.reload(), 5000)
            }
          } else if (sData.state === 'error') {
            stopPoll()
            setOtaProgressText(`OTA Error: ${sData.error || 'Download failed'}`)
            setInstallingGithub(false)
            onToast(`OTA Error: ${sData.error || 'Failed'}`)
          } else if (sData.state === 'idle') {
            if (sawActive || disconnectCount >= 2) {
              stopPoll()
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
                stopPoll()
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
          stopPoll()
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
  }, [getBaseUrl, onToast, onRebootTriggered, stopPoll])

  useEffect(() => {
    let cancelled = false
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
      stopPoll()
      if (reloadTimerRef.current) clearTimeout(reloadTimerRef.current)
    }
  }, [getBaseUrl, startOtaPoll, stopPoll])

  return {
    installingGithub,
    setInstallingGithub,
    otaProgress,
    otaProgressText,
    setOtaProgressText,
    startOtaPoll
  }
}
