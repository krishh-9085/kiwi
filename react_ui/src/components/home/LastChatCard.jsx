import React from 'react'
import { Volume2, RotateCcw } from '../Icons'

export default function LastChatCard({
  question,
  answer,
  history,
  repeatReady,
  onRepeat,
  onClear,
  extraStyle = {}
}) {
  if (!(question || answer || (history ?? 0) > 0)) return null

  return (
    <div
      style={{
        background: 'var(--card-subtle)',
        border: '1px solid var(--border-light)',
        borderRadius: '12px',
        padding: '10px 12px',
        fontSize: '12px',
        lineHeight: 1.45,
        display: 'flex',
        flexDirection: 'column',
        gap: '5px',
        overflowWrap: 'anywhere',
        wordBreak: 'break-word',
        maxHeight: '170px',
        overflowY: 'auto',
        ...extraStyle
      }}
    >
      <div className="u0 u5 u1 u7">
        <span className="u19 u50 u2 u56 u46">
          Last Chat{history ? ` · ${history} turns` : ''}
        </span>
        <div className="u14 u1 u8">
          {repeatReady && (
            <button
              type="button"
              className="flux-hit-btn u14 u1 u32 u62 u10 u19 u3 u17 u9"
              onClick={onRepeat}
              title="Replay last audio instantly from PSRAM"
              style={{ border: '1px solid rgba(16, 185, 129, 0.35)', background: 'rgba(16, 185, 129, 0.12)', color: '#059669' }}
            >
              <Volume2 size={10} />
              <span>Repeat</span>
            </button>
          )}
          <button
            type="button"
            className="flux-hit-btn u14 u1 u32 u62 u10 u19 u3 u17 u9"
            onClick={onClear}
            style={{ border: '1px solid var(--border-light)', background: 'var(--card-white)', color: 'var(--text-muted)' }}
          >
            <RotateCcw size={10} />
            <span>New Topic</span>
          </button>
        </div>
      </div>
      {question && <div><strong className="u2">You:</strong> {question}</div>}
      {answer && <div><strong className="u4">Kiwi:</strong> {answer}</div>}
    </div>
  )
}
