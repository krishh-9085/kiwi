import React, { useMemo } from 'react'
import { renderSvgTuples } from './svgTuples'

// Mini OLED Aperture Screen with CRT scanlines & vector glow - Expands to fill outer container
const FaceAperture = React.memo(function FaceAperture({
  svgContent,
  color = '#38BDF8',
  width = '100%',
  height = 'auto',
  active = false,
  style = {},
}) {
  const isNumericWidth = typeof width === 'number'
  const isNumericHeight = typeof height === 'number'
  const svgNodes = useMemo(() => renderSvgTuples(svgContent), [svgContent])

  return (
    <div
      style={{
        width: isNumericWidth ? `${width}px` : width,
        height: isNumericHeight ? `${height}px` : height,
        aspectRatio: !isNumericHeight ? '2 / 1' : undefined,
        background: '#07090E',
        borderRadius: '10px',
        boxShadow: 'inset 0 0 14px rgba(0, 0, 0, 0.95)',
        position: 'relative',
        overflow: 'hidden',
        display: 'flex',
        alignItems: 'center',
        justifyContent: 'center',
        color,
        flexShrink: 0,
        boxSizing: 'border-box',
        padding: '2px',
        ...style,
      }}
    >
      {/* Scanline CRT overlay */}
      <div
        className="u75 u93"
        style={{
          inset: 0,
          background: 'repeating-linear-gradient(0deg, rgba(255, 255, 255, 0.035) 0px 1px, transparent 1px 3px)',
          zIndex: 2,
        }}
      />
      {svgNodes ? (
        <svg
          viewBox="0 0 64 32"
          fill="none"
          xmlns="http://www.w3.org/2000/svg"
          aria-hidden="true"
          preserveAspectRatio="xMidYMid meet"
          style={{
            width: '100%',
            height: '100%',
            display: 'block',
            color: 'inherit',
            filter: active ? 'drop-shadow(0 0 3.5px currentColor)' : 'none',
          }}
        >
          {svgNodes}
        </svg>
      ) : null}
    </div>
  )
})

export default FaceAperture
