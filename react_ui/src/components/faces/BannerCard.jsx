import React, { useState } from 'react'
import { Tooltip } from '../Tooltip'
import { MessageSquare, Send, StopCircle } from '../Icons'

const QUICK_BANNERS = ['HELLO KIWI', 'FOCUS MODE', 'COFFEE BREAK', 'GG EZ']

export default function BannerCard({ onSendBanner, onStopBanner }) {
  const [bannerText, setBannerText] = useState('')
  const canSendBanner = Boolean(bannerText.trim())

  const handleQuickBanner = async (txt) => {
    setBannerText(txt)
    await onSendBanner(txt)
  }

  const handleSubmit = async (e) => {
    e.preventDefault()
    await onSendBanner(bannerText)
  }

  return (
    <div className="flux-white-card u0 u15 u36">
      <div className="flux-card-header u57">
        <span className="flux-card-title">
          <MessageSquare size={15} />
          <span>OLED Marquee Banner</span>
        </span>
        <span className="u35 u50 u46 u72 u126 u90 u66 u10">
          128×64 OLED
        </span>
      </div>

      <form
        onSubmit={handleSubmit}
        className="u0 u1 u8 u10 u20 u6"
        style={{ padding: '4px 4px 4px 14px' }}
      >
        <input
          type="text"
          aria-label="OLED banner text"
          maxLength={120}
          value={bannerText}
          onChange={(e) => setBannerText(e.target.value)}
          placeholder="Enter banner text..."
          className="u31 u21 u114 u29 u26 u4 u52 u17"
        />
        <Tooltip title="Stop scrolling OLED banner">
          <button
            type="button"
            onClick={onStopBanner}
            aria-label="Stop banner"
            className="u44 u92 u0 u1 u33 u16 u9 u25 u2 u6"
            style={{ width: '44px', height: '44px', transition: 'color 0.15s ease, border-color 0.15s ease' }}
          >
            <StopCircle size={15} />
          </button>
        </Tooltip>
        <button
          type="submit"
          disabled={!canSendBanner}
          aria-label="Scroll banner"
          style={{
            height: '44px',
            padding: '0 14px',
            borderRadius: '999px',
            display: 'inline-flex',
            alignItems: 'center',
            justifyContent: 'center',
            gap: '6px',
            flexShrink: 0,
            fontSize: '12px',
            fontWeight: 700,
            fontFamily: 'inherit',
            cursor: canSendBanner ? 'pointer' : 'not-allowed',
            background: canSendBanner
              ? 'linear-gradient(135deg, #0EA5E9 0%, #0284C7 100%)'
              : 'var(--card-white)',
            color: canSendBanner ? '#FFFFFF' : 'var(--text-muted)',
            border: canSendBanner ? '1px solid rgba(56, 189, 248, 0.45)' : '1px solid var(--border-light)',
            boxShadow: canSendBanner ? '0 2px 10px rgba(14, 165, 233, 0.28)' : 'none',
            transition: 'all 0.15s ease',
          }}
        >
          <Send size={13} />
          <span>Scroll</span>
        </button>
      </form>

      <div className="flux-chip-row">
        {QUICK_BANNERS.map((txt) => (
          <button
            key={txt}
            type="button"
            className="flux-hit-btn u80 u10 u24 u13 u17 u9 u22 u16"
            onClick={() => handleQuickBanner(txt)}
            style={{ background: 'var(--card-subtle)', border: '1px solid var(--border-light)', color: 'var(--text-muted)' }}
          >
            {txt}
          </button>
        ))}
      </div>
    </div>
  )
}
