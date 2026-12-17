import React from 'react'
import { UploadCloud, FileCode, X } from '../Icons'

export default function ManualUploadCard({
  hasOtaSlot,
  partitionLimitBytes,
  partitionLimitMb,
  file,
  dragOver,
  setDragOver,
  uploading,
  uploadFailed,
  progress,
  uploadStatusText,
  confirmManual,
  fileInputRef,
  onFileChange,
  onDrop,
  onClearFile,
  onAbortUpload,
  onUploadFirmware,
}) {
  const fileOverLimit = Boolean(file && file.size > partitionLimitBytes)
  const fileSizeMb = file ? (file.size / 1024 / 1024).toFixed(2) : null
  const partitionPct = file ? Math.min(999, Math.round((file.size / partitionLimitBytes) * 100)) : 0
  const dropDisabled = !hasOtaSlot || uploading

  return (
    <div className="flux-white-card u0 u15 u53">
      <div className="flux-card-header u57">
        <span className="flux-card-title">
          <UploadCloud size={16} />
          <span>Manual Upload (.bin)</span>
        </span>
      </div>

      <p className="u27 u2 u58" style={{ lineHeight: 1.45 }}>
        Select or drop a compiled binary from <code className="u4">.pio/build/esp32s3/firmware.bin</code>.
      </p>

      <div
        role="button"
        tabIndex={dropDisabled ? -1 : 0}
        aria-label="Select or drop compiled firmware binary"
        onClick={() => !dropDisabled && fileInputRef.current && fileInputRef.current.click()}
        onKeyDown={(e) => {
          if (!dropDisabled && (e.key === 'Enter' || e.key === ' ')) {
            e.preventDefault()
            fileInputRef.current?.click()
          }
        }}
        onDragOver={(e) => {
          e.preventDefault()
          if (!dropDisabled) setDragOver(true)
        }}
        onDragLeave={() => setDragOver(false)}
        onDrop={(e) => {
          if (dropDisabled) {
            e.preventDefault()
            return
          }
          onDrop(e)
        }}
        style={{
          border: dragOver
            ? '2px dashed #38BDF8'
            : (fileOverLimit ? '2px dashed #F43F5E' : '1.5px dashed var(--border-dark)'),
          borderRadius: '16px',
          padding: '20px 16px',
          textAlign: 'center',
          cursor: dropDisabled ? 'not-allowed' : 'pointer',
          opacity: hasOtaSlot ? 1 : 0.55,
          background: dragOver ? 'rgba(56, 189, 248, 0.08)' : 'var(--card-subtle)',
          display: 'flex',
          flexDirection: 'column',
          alignItems: 'center',
          gap: '10px',
          position: 'relative',
          transition: 'border-color 0.15s ease, background 0.15s ease',
        }}
      >
        <input
          ref={fileInputRef}
          type="file"
          accept=".bin"
          disabled={dropDisabled}
          onChange={onFileChange}
          style={{ display: 'none' }}
        />

        {file && !uploading && (
          <button
            type="button"
            className="flux-hit-btn u75 u92 u0 u1 u33 u9 u44"
            onClick={onClearFile}
            aria-label="Clear selected binary"
            style={{
              top: '10px',
              right: '10px',
              background: 'var(--card-muted)',
              border: '1px solid var(--border-light)',
              color: 'var(--text-muted)',
              width: '24px',
              height: '24px',
            }}
          >
            <X size={13} />
          </button>
        )}

        <div
          style={{
            width: '42px',
            height: '42px',
            borderRadius: '50%',
            background: file ? 'rgba(56, 189, 248, 0.14)' : 'var(--card-muted)',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'center',
          }}
        >
          <FileCode size={20} color={fileOverLimit ? '#F43F5E' : (file ? '#38BDF8' : 'var(--text-muted)')} />
        </div>

        <div style={{ maxWidth: '100%' }}>
          <p className="u52 u3 u4 u58 u39 u49 u22">
            {file ? file.name : 'Click or drop firmware .bin file'}
          </p>
          <p style={{ fontSize: '11.5px', color: fileOverLimit ? '#F43F5E' : 'var(--text-muted)', margin: '4px 0 0' }}>
            {!hasOtaSlot
              ? 'Disabled on single-app USB 4MB partition (use partitions_ota_4mb.csv)'
              : file
              ? `${fileSizeMb} MB (${partitionPct}% of ${partitionLimitMb} MB partition)${fileOverLimit ? ' — too large' : ''}`
              : `ESP32-S3 OTA partition max: ${partitionLimitMb} MB`}
          </p>
        </div>
      </div>

      {(uploading || uploadStatusText) && (
        <div>
          <div className="u0 u5 u23 u40 u7">
            <span style={{ fontWeight: 600, color: uploadFailed ? '#F43F5E' : 'var(--text-dark)' }}>
              {uploadStatusText}
            </span>
            {uploading && <strong>{progress}%</strong>}
          </div>
          {uploading && (
            <div className="u124 u10 u39" style={{ background: 'var(--slider-track)' }}>
              <div
                style={{
                  height: '100%',
                  width: `${progress}%`,
                  background: '#0EA5E9',
                  transition: 'width 0.15s ease',
                }}
              />
            </div>
          )}
        </div>
      )}

      <div className="u0 u7 u12">
        <button
          type="button"
          onClick={onUploadFirmware}
          disabled={!hasOtaSlot || !file || uploading || fileOverLimit}
          className="flux-btn"
          style={{
            flex: 1,
            padding: '11px 16px',
            justifyContent: 'center',
            background: confirmManual ? '#D97706' : undefined,
            color: confirmManual ? '#FFFFFF' : undefined,
            boxShadow: (!hasOtaSlot || !file || uploading || fileOverLimit) ? 'none' : undefined,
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
            onClick={onAbortUpload}
            className="flux-btn"
            style={{
              padding: '11px 14px',
              background: 'rgba(239, 68, 68, 0.12)',
              color: '#EF4444',
              border: '1px solid rgba(239, 68, 68, 0.3)',
              boxShadow: 'none',
            }}
          >
            <X size={14} />
            <span>Cancel</span>
          </button>
        )}
      </div>
    </div>
  )
}
