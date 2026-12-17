import React, { useState, useMemo } from 'react'
import { Smile, Search, X } from '../Icons'
import { OLED_FACES, ALL_42_EMOTIONS, EMOTION_CATEGORIES } from '../../data/faceData'
import PresetTile from './PresetTile'

export default function EmotionsCard({ currentEmotion, onTriggerEmotion }) {
  const [searchQuery, setSearchQuery] = useState('')
  const [selectedCategory, setSelectedCategory] = useState('All')

  const categoryCounts = useMemo(() => {
    const counts = { All: ALL_42_EMOTIONS.length }
    for (const emo of ALL_42_EMOTIONS) {
      counts[emo.category] = (counts[emo.category] || 0) + 1
    }
    return counts
  }, [])

  const filteredEmotions = useMemo(() => {
    const q = searchQuery.trim().toLowerCase()
    return ALL_42_EMOTIONS.filter((emo) => {
      const catOk = selectedCategory === 'All' || emo.category === selectedCategory
      if (!catOk) return false
      if (!q) return true
      return (
        emo.title.toLowerCase().includes(q) ||
        emo.desc.toLowerCase().includes(q) ||
        emo.id.toLowerCase().includes(q)
      )
    })
  }, [searchQuery, selectedCategory])

  return (
    <div className="flux-white-card u0 u15 u36">
      <div className="u0 u5 u1 u12 u45">
        <div className="u0 u1 u7">
          <span className="flux-card-title">
            <Smile size={15} />
            <span>Expressions</span>
          </span>
          <span className="u19 u50 u2 u34 u6 u69 u10">
            {filteredEmotions.length}
          </span>
        </div>

        <div className="u0 u1 u8 u20 u10 u78 u6 u121" style={{ maxWidth: '240px' }}>
          <Search size={13} className="u2 u16" />
          <input
            type="text"
            aria-label="Filter face presets"
            maxLength={40}
            value={searchQuery}
            onChange={(e) => setSearchQuery(e.target.value)}
            placeholder="Filter presets..."
            className="u26 u29 u44 u4 u11 u17 u31 u21"
            style={{ lineHeight: 1.3 }}
          />
          {searchQuery && (
            <button
              type="button"
              className="flux-hit-btn u44 u9 u0 u1"
              onClick={() => setSearchQuery('')}
              aria-label="Clear search"
              style={{ border: 'none', background: 'transparent', color: 'var(--text-muted)' }}
            >
              <X size={13} />
            </button>
          )}
        </div>
      </div>

      {/* Category Filter Tabs */}
      <div className="flux-chip-row">
        {EMOTION_CATEGORIES.map((cat) => {
          const activeCat = selectedCategory === cat
          return (
            <button
              key={cat}
              type="button"
              className="flux-hit-btn"
              onClick={() => setSelectedCategory(cat)}
              style={{
                padding: '5px 12px',
                borderRadius: '999px',
                fontSize: '11px',
                fontWeight: activeCat ? 700 : 600,
                fontFamily: 'inherit',
                whiteSpace: 'nowrap',
                flexShrink: 0,
                cursor: 'pointer',
                background: activeCat ? 'rgba(14, 165, 233, 0.12)' : 'var(--card-subtle)',
                color: activeCat ? '#0284C7' : 'var(--text-muted)',
                border: activeCat ? '1px solid rgba(14, 165, 233, 0.38)' : '1px solid var(--border-light)',
                transition: 'all 0.14s ease',
              }}
            >
              {cat} ({categoryCounts[cat] || 0})
            </button>
          )
        })}
      </div>

      {/* Emotion Cards Grid */}
      <div className="flux-emotion-grid">
        {filteredEmotions.map((emo) => (
          <PresetTile
            key={`${emo.catId}-${emo.id}-${emo.key}`}
            item={emo}
            label={emo.title}
            isActive={currentEmotion.toLowerCase() === emo.id.toLowerCase()}
            svgMarkup={OLED_FACES[emo.key] || OLED_FACES[emo.id] || ''}
            onSelect={onTriggerEmotion}
            compact
          />
        ))}
      </div>

      {filteredEmotions.length === 0 && (
        <div className="u77 u2 u27 u0 u15 u1 u7" style={{ padding: '28px 12px' }}>
          <span>No emotions matching &quot;{searchQuery}&quot;.</span>
          <button
            type="button"
            onClick={() => {
              setSearchQuery('')
              setSelectedCategory('All')
            }}
            className="flux-btn u23 u78"
            style={{ background: 'var(--card-muted)', border: '1px solid var(--border-light)', color: 'var(--text-dark)' }}
          >
            Reset filters
          </button>
        </div>
      )}
    </div>
  )
}
