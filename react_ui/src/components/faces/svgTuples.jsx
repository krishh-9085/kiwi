import React from 'react'

const SVG_COLORS = ['#07090E', 'currentColor', 'none', '#000']

export function renderSvgTuples(items) {
  if (!Array.isArray(items) || items.length === 0) return null
  return items.map((t, idx) => {
    const kind = t[0]
    if (kind === 'p') {
      const [, d, fill = 1, sw, flags = 0, st = 1] = t
      return (
        <path
          key={idx}
          d={d}
          fill={SVG_COLORS[fill]}
          stroke={sw ? SVG_COLORS[st] : undefined}
          strokeWidth={sw}
          strokeLinecap={(flags & 1) ? 'round' : undefined}
          strokeLinejoin={(flags & 2) ? 'round' : undefined}
        />
      )
    }
    if (kind === 'r') {
      const [, x, y, width, height, rx = 0, fill = 1, sw] = t
      return (
        <rect
          key={idx}
          x={x}
          y={y}
          width={width}
          height={height}
          rx={rx || undefined}
          fill={SVG_COLORS[fill]}
          stroke={sw ? 'currentColor' : undefined}
          strokeWidth={sw}
        />
      )
    }
    if (kind === 'c') {
      const [, cx, cy, r, fill = 1, sw] = t
      return (
        <circle
          key={idx}
          cx={cx}
          cy={cy}
          r={r}
          fill={SVG_COLORS[fill]}
          stroke={sw ? 'currentColor' : undefined}
          strokeWidth={sw}
        />
      )
    }
    if (kind === 'e') {
      const [, cx, cy, rx, ry, fill = 1, sw] = t
      return (
        <ellipse
          key={idx}
          cx={cx}
          cy={cy}
          rx={rx}
          ry={ry}
          fill={SVG_COLORS[fill]}
          stroke={sw ? 'currentColor' : undefined}
          strokeWidth={sw}
        />
      )
    }
    if (kind === 'l') {
      const [, x1, y1, x2, y2, sw, cap] = t
      return (
        <line
          key={idx}
          x1={x1}
          y1={y1}
          x2={x2}
          y2={y2}
          stroke="currentColor"
          strokeWidth={sw}
          strokeLinecap={cap ? 'round' : undefined}
        />
      )
    }
    if (kind === 'g') {
      return <polygon key={idx} points={t[1]} fill="currentColor" />
    }
    return null
  })
}
