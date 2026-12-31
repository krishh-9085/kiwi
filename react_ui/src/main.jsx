import { StrictMode } from 'react'
import { createRoot } from 'react-dom/client'
import './index.css'
import App from './App.jsx'

// Prevent mobile captive-portal / Safari keyboard snap-back & refocus loops:
// tapping anywhere outside the focused field immediately blurs it so closing
// the keyboard or scrolling never snaps the viewport back to an input.
if (typeof window !== 'undefined') {
  document.addEventListener(
    'pointerdown',
    (e) => {
      const active = document.activeElement
      if (!active) return
      const tag = active.tagName
      if (tag !== 'INPUT' && tag !== 'TEXTAREA' && tag !== 'SELECT') return
      if (active.contains(e.target)) return
      const label = e.target.closest?.('label')
      if (label && active.id && label.htmlFor === active.id) return
      active.blur()
    },
    { passive: true, capture: true }
  )
}

createRoot(document.getElementById('root')).render(
  <StrictMode>
    <App />
  </StrictMode>,
)
