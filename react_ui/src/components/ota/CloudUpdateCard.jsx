import React from 'react'
import { DownloadCloud, CheckCircle2 } from '../Icons'

export default function CloudUpdateCard({
  hasOtaSlot,
  displayVersion,
  cloudRelease,
  checkingCloud,
  cloudError,
  installingGithub,
  otaProgress,
  otaProgressText,
  confirmInstall,
  onCheckReleases,
  onGithubInstall,
}) {
  const releaseLabel = cloudRelease?.tag || (cloudError ? 'Check failed' : 'Not checked')

  return (
    <div className="flux-white-card u0 u15 u5 u53">
      <div className="u0 u15 u36">
        <div className="flux-card-header u57 u45">
          <span className="flux-card-title">
            <DownloadCloud size={16} />
            <span>GitHub Cloud Releases</span>
          </span>
          <span
            style={{
              background: (cloudRelease && !cloudRelease.updateAvailable) ? 'rgba(16, 185, 129, 0.12)' : 'var(--card-muted)',
              border: (cloudRelease && !cloudRelease.updateAvailable) ? '1px solid rgba(16, 185, 129, 0.28)' : '1px solid var(--border-light)',
              padding: '3px 9px',
              borderRadius: '999px',
              fontSize: '10.5px',
              fontWeight: 700,
              color: (cloudRelease && !cloudRelease.updateAvailable) ? '#10B981' : 'var(--text-muted)',
              whiteSpace: 'nowrap',
              flexShrink: 0,
            }}
          >
            {(cloudRelease && !cloudRelease.updateAvailable)
              ? `${displayVersion} · Latest`
              : `${displayVersion} Installed`}
          </span>
        </div>

        <div className="u34 u6 u125 u83 u0 u15 u7">
          <div className="u0 u5 u1 u7 u27">
            <span className="u2 u13">Latest Release</span>
            <strong style={{ color: cloudRelease?.updateAvailable ? '#38BDF8' : 'var(--text-dark)', textAlign: 'right' }}>
              {checkingCloud ? 'Checking GitHub...' : releaseLabel}
            </strong>
          </div>

          {cloudRelease?.binName && (
            <div className="u23 u2 u0 u5">
              <span>Binary Asset</span>
              <strong className="u4">
                {cloudRelease.binName} ({(cloudRelease.binSize / 1024 / 1024).toFixed(2)} MB)
              </strong>
            </div>
          )}

          {cloudError && !cloudRelease && (
            <div style={{ fontSize: '11.5px', color: '#F43F5E', lineHeight: 1.4 }}>
              {cloudError}
            </div>
          )}

          {cloudRelease?.noteLines?.length > 0 && (
            <div className="u117 u67 u41 u0 u15 u32" style={{ maxHeight: '115px', overflowY: 'auto' }}>
              {cloudRelease.noteLines.map((ln, idx) => (
                <div
                  key={idx}
                  style={{
                    fontSize: ln.isHeading ? '12px' : '11.5px',
                    fontWeight: ln.isHeading ? 700 : 400,
                    color: ln.isHeading ? 'var(--text-dark)' : 'var(--text-muted)',
                    lineHeight: 1.4,
                    paddingLeft: ln.isBullet ? '8px' : 0,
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
            <div className="u0 u5 u23 u40 u4">
              <span>{otaProgressText || 'Downloading firmware from GitHub...'}</span>
              <strong>{otaProgress?.progress || 0}%</strong>
            </div>
            <div className="u124 u20 u10 u39">
              <div
                style={{
                  height: '100%',
                  width: `${otaProgress?.progress || 0}%`,
                  background: '#0EA5E9',
                  transition: 'width 0.15s ease',
                }}
              />
            </div>
          </div>
        )}
      </div>

      <div className="u0 u15 u7">
        <button
          type="button"
          onClick={cloudError && !cloudRelease ? () => onCheckReleases(true) : onGithubInstall}
          disabled={
            !hasOtaSlot ||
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
            cursor: (!cloudRelease?.updateAvailable && cloudRelease && !confirmInstall) ? 'default' : 'pointer',
          }}
        >
          {cloudRelease && !cloudRelease.updateAvailable && !confirmInstall ? (
            <CheckCircle2 size={15} color="#10B981" />
          ) : (
            <DownloadCloud size={15} />
          )}
          <span>
            {!hasOtaSlot
              ? 'OTA Disabled (USB 4MB Partition)'
              : installingGithub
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

        {hasOtaSlot && cloudRelease && !cloudRelease.updateAvailable && cloudRelease.hasBin && !installingGithub && (
          <div className="u77">
            <button
              type="button"
              onClick={onGithubInstall}
              className="u29 u26 u2 u18 u9"
              style={{ textDecoration: 'underline' }}
            >
              {confirmInstall ? `Confirm reinstall ${cloudRelease.tag}` : `Reinstall ${cloudRelease.tag} anyway`}
            </button>
          </div>
        )}
      </div>
    </div>
  )
}
