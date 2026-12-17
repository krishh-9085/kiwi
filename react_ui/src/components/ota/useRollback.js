import { useState, useRef, useEffect } from 'react'

export function useRollback({ status, getBaseUrl, resolveCsrf, isOtherBusy, onToast, onRebootTriggered }) {
  const [confirmRollback, setConfirmRollback] = useState(false)
  const [rollingBack, setRollingBack] = useState(false)
  const timerRef = useRef(null)
  const resetTimerRef = useRef(null)

  useEffect(() => () => {
    if (timerRef.current) clearTimeout(timerRef.current)
    if (resetTimerRef.current) clearTimeout(resetTimerRef.current)
  }, [])

  const handleRollback = async () => {
    if (rollingBack || isOtherBusy) return
    if (!status?.flash?.canRollback) {
      onToast('No valid fallback partition slot available.')
      return
    }
    if (!confirmRollback) {
      setConfirmRollback(true)
      if (timerRef.current) clearTimeout(timerRef.current)
      timerRef.current = setTimeout(() => setConfirmRollback(false), 5000)
      return
    }
    if (timerRef.current) clearTimeout(timerRef.current)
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
      if (resetTimerRef.current) clearTimeout(resetTimerRef.current)
      resetTimerRef.current = setTimeout(() => setRollingBack(false), 12000)
    } catch (err) {
      onToast(`Rollback error: ${err.message}`)
      setRollingBack(false)
    }
  }

  return { confirmRollback, rollingBack, handleRollback }
}
