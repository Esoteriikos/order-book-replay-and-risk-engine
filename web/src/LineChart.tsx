import { useState } from "react";
import { count } from "./format";

interface Props {
  title: string;
  points: { seq: number; value: number | null }[];
  format: (v: number) => string;
}

const W = 600;
const H = 160;
const LEFT = 64;
const RIGHT = 12;
const TOP = 10;
const BOTTOM = 22;

/** One series against event number, with a crosshair on hover. */
export function LineChart({ title, points, format }: Props) {
  const [hover, setHover] = useState<number | null>(null);
  const known = points.flatMap((p) => (p.value === null ? [] : [{ seq: p.seq, value: p.value }]));
  const first = known[0];
  const last = known[known.length - 1];
  if (!first || !last || first === last) {
    return <section className="card"><header><h2>{title}</h2></header><p className="muted">Waiting for updates</p></section>;
  }
  let lo = Math.min(...known.map((p) => p.value));
  let hi = Math.max(...known.map((p) => p.value));
  if (hi === lo) {
    const pad = Math.abs(hi) * 0.001 || 1;
    lo -= hi === 0 ? 0 : pad;
    hi += pad;
  }
  const x = (seq: number) => LEFT + ((seq - first.seq) / (last.seq - first.seq)) * (W - LEFT - RIGHT);
  const y = (v: number) => TOP + (1 - (v - lo) / (hi - lo)) * (H - TOP - BOTTOM);
  // Values hold until the next event, so the line steps instead of sloping.
  const path = known.map((p, i) => (i ? `H${x(p.seq).toFixed(1)}V${y(p.value).toFixed(1)}` : `M${x(p.seq).toFixed(1)} ${y(p.value).toFixed(1)}`)).join("");
  const at =
    hover === null
      ? null
      : known.reduce((a, b) => (Math.abs(x(b.seq) - hover) < Math.abs(x(a.seq) - hover) ? b : a));
  const shown = at ?? last;
  return (
    <section className="card">
      <header>
        <h2>{title}</h2>
        <p className="readout">{format(shown.value)} <span>event {count(shown.seq)}</span></p>
      </header>
      <svg
        viewBox={`0 0 ${W} ${H}`}
        role="img"
        aria-label={`${title}, latest ${format(last.value)}`}
        onPointerMove={(e) => {
          const box = e.currentTarget.getBoundingClientRect();
          setHover(((e.clientX - box.left) / box.width) * W);
        }}
        onPointerLeave={() => setHover(null)}
      >
        {[hi, (hi + lo) / 2, lo].map((v, i) => (
          <g key={i}>
            <line className="grid" x1={LEFT} x2={W - RIGHT} y1={y(v)} y2={y(v)} />
            <text x={LEFT - 8} y={y(v) + 4} textAnchor="end">{format(v)}</text>
          </g>
        ))}
        <text x={LEFT} y={H - 4}>{count(first.seq)}</text>
        <text x={W - RIGHT} y={H - 4} textAnchor="end">{count(last.seq)}</text>
        <path className="line" d={path} />
        {at && <line className="cross" x1={x(at.seq)} x2={x(at.seq)} y1={TOP} y2={H - BOTTOM} />}
        <circle className="dot" cx={x(shown.seq)} cy={y(shown.value)} r={4} />
      </svg>
    </section>
  );
}
