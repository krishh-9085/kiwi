import { useId, useState, useRef } from 'react';
import { ChevronDown } from '../Icons';
import './ContextMeter.css';

const examples = [
  { label: 'Conversation', tokens: 43200 },
  { label: 'Files', tokens: 24800 },
  { label: 'Tool calls', tokens: 10800 },
  { label: 'Instructions', tokens: 3120 }
];

const palette = ['#688dff', '#3ec8ab', '#ffb254', '#c68fff'];

const amount = n => (Number.isFinite(n) ? Math.max(0, Math.round(n)) : 0);
const defaultFormat = n => n.toLocaleString('en-US');

export default function ContextMeter({
  items = examples,
  limit = 128000,
  title = 'Context window',
  defaultOpen = false,
  onOpenChange,
  onSelect,
  segments = 48,
  showRemaining = true,
  width = 320,
  radius = 22,
  duration = 360,
  surfaceColor = 'light-dark(#f5f5f6, #19191b)',
  color = 'light-dark(#18181b, #fafafa)',
  listBackground,
  unit = 'tokens',
  formatValue = defaultFormat,
  overlay = false,
  independent = false,
  className = '',
  style
} = {}) {
  const [open, setOpen] = useState(defaultOpen);
  const [hover, setHover] = useState(-1);
  const [focused, setFocused] = useState(-1);
  const [pinned, setPinned] = useState(-1);
  const button = useRef(null);
  const id = useId();

  const max = Math.max(1, amount(limit));
  const count = Math.max(16, Math.min(96, amount(segments)));

  const data = items.map((item, i) => ({
    ...item,
    tokens: amount(item.tokens),
    color: item.color ?? palette[i % palette.length]
  }));

  const clampPct = v => (Number.isFinite(v) ? Math.max(0, Math.min(100, Math.round(v))) : 0);

  let total = 0;
  const ends = independent ? [] : data.map(item => {
    total += item.tokens;
    return total / max;
  });

  const current = hover >= 0 ? hover : focused >= 0 ? focused : pinned;
  const chosen = data[current];
  const primary = independent ? data[0] : null;
  const activeIndependent = independent ? (chosen ?? primary) : null;

  const percentage = value => {
    const pct = Math.round((value / max) * 100);
    return pct > 999 ? '999%+' : `${pct}%`;
  };

  const primaryPct = independent ? clampPct(primary?.barPct) : 0;
  const activeIndPct = independent ? clampPct(activeIndependent?.barPct) : 0;
  const over = independent ? false : (total > max);
  const pctText = independent
    ? (activeIndependent ? `${activeIndPct}%` : '--')
    : percentage(chosen?.tokens ?? total);
  const timeMs = Math.max(0, duration);

  const reset = () => {
    setHover(-1);
    setFocused(-1);
    setPinned(-1);
    if (pinned !== -1) onSelect?.(null);
  };

  const toggle = () => {
    if (open) reset();
    const next = !open;
    setOpen(next);
    onOpenChange?.(next);
  };

  const unitSuffix = unit ? ` ${unit}` : '';
  const headline = chosen?.label ?? title;
  const caption = independent
    ? (chosen
      ? (chosen.sublabel ?? '--')
      : (primary ? `${primary.label} ${formatValue(primary.tokens)} / ${formatValue(max)}${unitSuffix}` : '--'))
    : (chosen
      ? (chosen.sublabel ?? `${formatValue(chosen.tokens)}${unitSuffix}`)
      : `${formatValue(total)} / ${formatValue(max)}${unitSuffix}`);
  const ariaLabel = independent
    ? (primary
      ? `${title}, ${primary.label} ${formatValue(primary.tokens)} of ${formatValue(max)}${unitSuffix} used (${primaryPct}%)`
      : title)
    : `${title}, ${formatValue(total)} of ${formatValue(max)}${unitSuffix} used${over ? ', over limit' : ''}`;
  const compactText = independent
    ? (primary ? `${primaryPct}% used` : '--')
    : `${percentage(total)} used`;

  const strokeWidth = Math.min(5, 138 / count);

  return (
    <div
      className={`context-meter ${open ? 'is-open' : 'is-closed'} ${overlay ? 'is-overlay' : ''} ${className}`}
      style={{
        width,
        '--cm-ink': color,
        '--cm-bg': surfaceColor,
        '--cm-radius': `${radius}px`,
        '--cm-dur': `${timeMs}ms`,
        ...(listBackground ? { '--cm-list-bg': listBackground } : {}),
        ...style
      }}
      onKeyDown={e => {
        if (e.key === 'Escape' && open) {
          e.preventDefault();
          toggle();
          button.current?.focus({ preventScroll: true });
        }
      }}
    >
      <div className="context-meter__panel">
        <button
          ref={button}
          type="button"
          className="context-meter__toggle"
          aria-expanded={open}
          aria-controls={id}
          onClick={toggle}
          aria-label={ariaLabel}
        >
          <span
            className="context-meter__dial"
            aria-hidden="true"
          >
            <svg viewBox="0 0 80 80" width="100%" height="100%">
              {Array.from({ length: count }, (_, i) => {
                let tickColor = 'var(--cm-empty)';
                let lit = false;
                let dimmed = false;
                if (independent) {
                  const fillFrac = activeIndPct / 100;
                  const active = (i + 0.5) / count <= fillFrac;
                  tickColor = active ? (activeIndependent?.color ?? 'var(--cm-empty)') : 'var(--cm-empty)';
                  lit = Boolean(chosen && active);
                } else {
                  const owner = ends.findIndex(end => end > (i + 0.5) / count);
                  const segment = data[owner];
                  lit = Boolean(chosen && owner === current);
                  dimmed = Boolean(chosen && !lit);
                  tickColor = segment?.color ?? 'var(--cm-empty)';
                }
                const y2 = lit ? 15 : open ? 12 : 14;
                const delayMs = lit ? Math.round((timeMs * 0.18 * i) / count) : 0;
                return (
                  <g key={i} transform={`rotate(${(360 * i) / count} 40 40)`}>
                    <line
                      className="context-meter__tick"
                      x1="40"
                      y1="3"
                      x2="40"
                      y2={y2}
                      stroke={tickColor}
                      strokeWidth={strokeWidth}
                      strokeLinecap="round"
                      style={{
                        opacity: dimmed ? 0.24 : 1,
                        transitionDelay: `${delayMs}ms`
                      }}
                    />
                  </g>
                );
              })}
            </svg>
            <span
              className="context-meter__percent"
              style={{ color: over && !chosen ? 'var(--cm-alert)' : undefined }}
            >
              {pctText}
            </span>
          </span>

          <span className="context-meter__reading">
            <span className="context-meter__detail">
              <span className="context-meter__name">{headline}</span>
              <span className="context-meter__sub">{caption}</span>
            </span>
            <span
              className="context-meter__name context-meter__compact"
              style={{ color: over ? 'var(--cm-alert)' : undefined }}
            >
              {compactText}
            </span>
          </span>

          <span className="context-meter__chevron" aria-hidden="true">
            <ChevronDown size={17} strokeWidth={1.85} />
          </span>
        </button>

        <div
          className="context-meter__clip"
          aria-hidden={!open}
          id={id}
          inert={!open ? '' : undefined}
        >
          <div className="context-meter__body">
            <div className="context-meter__list" onPointerLeave={() => setHover(-1)}>
              {data.map((item, i) => {
                const fillPct = Number.isFinite(item.barPct)
                  ? Math.max(0, Math.min(100, item.barPct))
                  : Math.min(100, (item.tokens / max) * 100);
                const delayMs = open ? Math.round(timeMs * 0.045 * Math.min(i, 5)) : 0;
                const hasRichMeta = Boolean(item.freeLabel || item.ratioLabel);
                return (
                  <button
                    key={item.key ?? i}
                    type="button"
                    className={`context-meter__row ${hasRichMeta ? 'is-rich' : ''}`}
                    data-active={current === i ? '' : undefined}
                    aria-pressed={pinned === i}
                    onPointerMove={e => {
                      if (e.pointerType === 'mouse') setHover(i);
                    }}
                    onFocus={e => {
                      if (e.currentTarget.matches(':focus-visible')) setFocused(i);
                    }}
                    onBlur={() => setFocused(-1)}
                    onClick={() => {
                      const next = pinned === i ? -1 : i;
                      setPinned(next);
                      onSelect?.(items[next] ?? null);
                    }}
                  >
                    {hasRichMeta ? (
                      <div className="context-meter__rich">
                        <div className="context-meter__rich-top">
                          <span className="context-meter__swatch" style={{ background: item.color }} />
                          <span className="context-meter__item">{item.label}</span>
                          <span className="context-meter__free" style={{ color: item.color }}>
                            {item.freeLabel ?? formatValue(item.tokens)}
                          </span>
                        </div>
                        <div className="context-meter__rich-bot">
                          <span className="context-meter__bar context-meter__bar--wide">
                            <span
                              className="context-meter__fill"
                              style={{
                                width: open ? `${fillPct}%` : '0%',
                                opacity: chosen && current !== i ? 0.45 : 1,
                                background: item.color,
                                transitionDelay: `${delayMs}ms`
                              }}
                            />
                          </span>
                          {item.ratioLabel && (
                            <span className="context-meter__ratio">{item.ratioLabel}</span>
                          )}
                        </div>
                      </div>
                    ) : (
                      <>
                        <span className="context-meter__swatch" style={{ background: item.color }} />
                        <span className="context-meter__item">{item.label}</span>
                        <span className="context-meter__bar">
                          <span
                            className="context-meter__fill"
                            style={{
                              width: open ? `${fillPct}%` : '0%',
                              opacity: chosen && current !== i ? 0.45 : 1,
                              background: item.color,
                              transitionDelay: `${delayMs}ms`
                            }}
                          />
                        </span>
                        <span className="context-meter__count">{formatValue(item.tokens)}</span>
                      </>
                    )}
                  </button>
                );
              })}

              {!independent && (!data.length || showRemaining || over) && (
                <div
                  className="context-meter__remaining"
                  onPointerEnter={() => setHover(-1)}
                  style={{ color: over ? 'var(--cm-alert)' : undefined }}
                >
                  <span>{over ? 'Over limit' : 'Available'}</span>
                  <span>{formatValue(Math.abs(max - total))}{unitSuffix}</span>
                </div>
              )}
            </div>
          </div>
        </div>
      </div>
    </div>
  );
}
