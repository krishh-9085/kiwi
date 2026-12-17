import React, { useState, useEffect, useRef, useCallback } from 'react'
import { RefreshCw } from '../Icons'
import { Tooltip } from '../Tooltip'
import { APP_PARTITION_LIMIT_BYTES } from './otaUtils'
import { useCloudRelease } from './useCloudRelease'
import { useOtaPoll } from './useOtaPoll'
import { useRollback } from './useRollback'
import { useManualUpload } from './useManualUpload'
import SummaryCard from './SummaryCard'
import ManualUploadCard from './ManualUploadCard'
import CloudUpdateCard from './CloudUpdateCard'

export default function OtaUpdateView({
  status,
  onToast,
  onRefresh,
  getBaseUrl,
  onUploadActiveChange,
}) {
  const rawVersion = String(status?.version || '2.0').trim()
  const currentVer = rawVersion.replace(/^[vV]/, '')
  const displayVersion = `v${currentVer}`

  const partitionLimitBytes = status?.flash?.appPartitionBytes || APP_PARTITION_LIMIT_BYTES
  const partitionLimitMb = (partitionLimitBytes / 1024 / 1024).toFixed(2)
  const hasOtaSlot = status?.flash?.hasOtaSlot !== false
  const activeSlot = status?.flash?.activeSlot || ''
  const otaRunning = Boolean(status?.ota?.running)

  const [confirmInstall, setConfirmInstall] = useState(false)
  const confirmTimerRef = useRef(null)
  const mountedRef = useRef(true)

  useEffect(() => {
    mountedRef.current = true
    return () => {
      mountedRef.current = false
      if (confirmTimerRef.current) clearTimeout(confirmTimerRef.current)
    }
  }, [])

  const resolveCsrf = useCallback(async () => {
    if (status?.csrfToken) return status.csrfToken
    try {
      const res = await fetch(`${getBaseUrl()}/api/status`)
      if (!res.ok) return ''
      const data = await res.json()
      return data?.csrfToken || ''
    } catch {
      return ''
    }
  }, [status?.csrfToken, getBaseUrl])

  const handleRebootTriggered = useCallback(() => {
    setTimeout(() => {
      if (mountedRef.current && onRefresh) onRefresh()
    }, 2500)
  }, [onRefresh])

  const { cloudRelease, checkingCloud, cloudError, checkGithubReleases } =
    useCloudRelease(currentVer)

  const {
    installingGithub,
    setInstallingGithub,
    otaProgress,
    otaProgressText,
    setOtaProgressText,
    startOtaPoll,
  } = useOtaPoll({
    getBaseUrl,
    onToast,
    onRebootTriggered: handleRebootTriggered,
  })

  const {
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
    handleUploadFirmware,
  } = useManualUpload({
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
    onRebootTriggered: handleRebootTriggered,
  })

  const { confirmRollback, rollingBack, handleRollback } = useRollback({
    status,
    getBaseUrl,
    resolveCsrf,
    isOtherBusy: uploading || installingGithub || otaRunning,
    onToast,
    onRebootTriggered: handleRebootTriggered,
  })

  useEffect(() => {
    if (status?.ota?.running) {
      setInstallingGithub(true)
      startOtaPoll()
    }
  }, [status?.ota?.running, setInstallingGithub, startOtaPoll])

  const handleGithubInstall = async () => {
    if (!hasOtaSlot) {
      onToast?.('Web OTA is disabled on single-app 4MB partition.', 'error')
      return
    }
    if (uploading || installingGithub || otaRunning) return
    if (!cloudRelease?.downloadUrl) {
      onToast?.('No compatible .bin asset found in this release.', 'error')
      return
    }
    if (!confirmInstall) {
      setConfirmInstall(true)
      if (confirmTimerRef.current) clearTimeout(confirmTimerRef.current)
      confirmTimerRef.current = setTimeout(() => {
        if (mountedRef.current) setConfirmInstall(false)
      }, 6000)
      return
    }

    setConfirmInstall(false)
    if (confirmTimerRef.current) clearTimeout(confirmTimerRef.current)
    setInstallingGithub(true)
    setOtaProgressText('Downloading firmware from GitHub...')

    try {
      const csrf = await resolveCsrf()
      const headers = { 'Content-Type': 'application/json' }
      if (csrf) headers['X-CSRF-Token'] = csrf

      const res = await fetch(`${getBaseUrl()}/api/ota/url`, {
        method: 'POST',
        headers,
        body: JSON.stringify({ url: cloudRelease.downloadUrl }),
      })

      if (!res.ok) {
        const text = await res.text().catch(() => '')
        throw new Error(text || `HTTP ${res.status}`)
      }

      startOtaPoll()
    } catch (err) {
      if (mountedRef.current) {
        setInstallingGithub(false)
        setOtaProgressText('')
        onToast?.(`Cloud OTA failed to start: ${err.message}`, 'error')
      }
    }
  }

  return (
    <div className="u0 u15 u89">
      <div className="u0 u5 u1 u45" style={{ flexWrap: 'nowrap' }}>
        <h1
          className="flux-main-title u31 u21 u39 u49 u22"
          style={{ fontSize: 'clamp(19px, 5.2vw, 28px)' }}
        >
          OTA Firmware Flasher
        </h1>
        <Tooltip title="Refresh GitHub releases">
          <button
            type="button"
            onClick={() => checkGithubReleases(true)}
            disabled={checkingCloud}
            className="flux-btn u78 u10 u23 u16"
            style={{
              background: 'var(--card-muted)',
              color: 'var(--text-dark)',
              border: '1px solid var(--border-light)',
              boxShadow: 'none',
            }}
          >
            <RefreshCw size={12} className={checkingCloud ? 'spin-fast' : ''} />
            <span>{checkingCloud ? 'Checking...' : 'Check Updates'}</span>
          </button>
        </Tooltip>
      </div>

      <SummaryCard
        status={status}
        displayVersion={displayVersion}
        activeSlot={activeSlot}
        cloudRelease={cloudRelease}
        checkingCloud={checkingCloud}
        cloudError={cloudError}
        partitionLimitMb={partitionLimitMb}
        hasOtaSlot={hasOtaSlot}
        confirmRollback={confirmRollback}
        rollingBack={rollingBack}
        isOtherBusy={uploading || installingGithub || otaRunning}
        onRollback={handleRollback}
      />

      <div className="flux-grid-2">
        <ManualUploadCard
          hasOtaSlot={hasOtaSlot}
          partitionLimitBytes={partitionLimitBytes}
          partitionLimitMb={partitionLimitMb}
          file={file}
          dragOver={dragOver}
          setDragOver={setDragOver}
          uploading={uploading}
          uploadFailed={uploadFailed}
          progress={progress}
          uploadStatusText={uploadStatusText}
          confirmManual={confirmManual}
          fileInputRef={fileInputRef}
          onFileChange={handleFileChange}
          onDrop={handleDrop}
          onClearFile={handleClearFile}
          onAbortUpload={handleAbortUpload}
          onUploadFirmware={handleUploadFirmware}
        />

        <CloudUpdateCard
          hasOtaSlot={hasOtaSlot}
          displayVersion={displayVersion}
          cloudRelease={cloudRelease}
          checkingCloud={checkingCloud}
          cloudError={cloudError}
          installingGithub={installingGithub}
          otaProgress={otaProgress}
          otaProgressText={otaProgressText}
          confirmInstall={confirmInstall}
          onCheckReleases={checkGithubReleases}
          onGithubInstall={handleGithubInstall}
        />
      </div>
    </div>
  )
}
