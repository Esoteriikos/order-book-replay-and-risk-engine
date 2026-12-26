import { count, price } from "./format";
import type { Level } from "./stream";

const LEVELS = 10;

function Row({ level, side, max }: { level: Level | undefined; side: "bid" | "ask"; max: number }) {
  return (
    <tr>
      <td className="num">{level ? price(level[0]) : "\u2013"}</td>
      <td className="num">{level ? count(level[1]) : "\u2013"}</td>
      <td className="bar-cell">
        <div
          className={`bar ${side}`}
          style={{ width: level ? `${Math.max(1, (100 * level[1]) / max)}%` : 0 }}
        />
      </td>
    </tr>
  );
}

/** Ten levels a side, asks on top, both sides on one size scale. */
export function Depth({ bids, asks, spread }: { bids: Level[]; asks: Level[]; spread: number | null }) {
  const max = Math.max(1, ...bids.map((l) => l[1]), ...asks.map((l) => l[1]));
  const idx = Array.from({ length: LEVELS }, (_, i) => i);
  return (
    <section className="card">
      <header>
        <h2>Book depth</h2>
        <ul className="legend">
          <li><i className="ask" />Asks</li>
          <li><i className="bid" />Bids</li>
        </ul>
      </header>
      <table className="depth">
        <thead>
          <tr><th className="num">Price</th><th className="num">Shares</th><th aria-hidden="true" /></tr>
        </thead>
        <tbody>
          {idx.map((i) => <Row key={`a${i}`} level={asks[LEVELS - 1 - i]} side="ask" max={max} />)}
          <tr className="spread">
            <td colSpan={3}>{spread === null ? "One side is empty" : `Spread $${spread.toFixed(2)}`}</td>
          </tr>
          {idx.map((i) => <Row key={`b${i}`} level={bids[i]} side="bid" max={max} />)}
        </tbody>
      </table>
    </section>
  );
}
