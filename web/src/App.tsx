import { useState } from "react";
import { Depth } from "./Depth";
import { LineChart } from "./LineChart";
import { clock, count, dollars, eventName, price, signed } from "./format";
import { percentile, type InstrumentState } from "./stream";
import { useStream } from "./useStream";

const URL_DEFAULT = "ws://127.0.0.1:8791";
const wsUrl = new URLSearchParams(location.search).get("ws") ?? URL_DEFAULT;

function Tile({ label, value, note }: { label: string; value: string; note?: string }) {
  return (
    <div className="tile">
      <dt>{label}</dt>
      <dd>{value}</dd>
      {note && <dd className="note">{note}</dd>}
    </div>
  );
}

function Instrument({ s }: { s: InstrumentState }) {
  const u = s.last;
  const p99 = percentile(s.latencies, 99);
  return (
    <>
      <dl className="tiles">
        <Tile label="Position" value={signed(u.position)} note="shares" />
        <Tile label="Exposure" value={dollars(u.exposure)} />
        <Tile label="VaR, 99%" value={dollars(u.var, 2)} note="over one message" />
        <Tile label="Mid" value={u.mid === null ? "\u2013" : `$${u.mid.toFixed(3)}`} />
        <Tile label="Imbalance" value={u.imbalance.toFixed(2).replace("-", "\u2212")} note="1 is all bids" />
        <Tile
          label="Engine latency"
          value={`${count(u.latency_ns)} ns`}
          note={p99 === null ? undefined : `p99 ${count(p99)} ns, last ${count(s.latencies.length)}`}
        />
        <Tile label="Stream to page" value={`${s.hopMs.toFixed(1)} ms`} />
      </dl>
      <div className="grid-main">
        <Depth bids={u.bids} asks={u.asks} spread={u.spread} />
        <div className="stack">
          <LineChart
            title="Mid price"
            points={s.history.map((p) => ({ seq: p.seq, value: p.mid }))}
            format={(v) => `$${v.toFixed(3)}`}
          />
          <LineChart
            title="VaR, 99%"
            points={s.history.map((p) => ({ seq: p.seq, value: p.var }))}
            format={(v) => dollars(v, 2)}
          />
          <section className="card">
            <header><h2>Recent events</h2></header>
            <div className="scroll">
              <table className="events">
                <thead>
                  <tr>
                    <th>Time</th><th>Event</th><th className="num">Bid</th><th className="num">Ask</th>
                    <th className="num">Position</th><th className="num">VaR</th><th className="num">Latency</th>
                  </tr>
                </thead>
                <tbody>
                  {s.recent.map((r) => (
                    <tr key={r.seq}>
                      <td>{clock(r.ts_ns)}</td>
                      <td>{eventName(r.type)}</td>
                      <td className="num">{r.bids[0] ? price(r.bids[0][0]) : "\u2013"}</td>
                      <td className="num">{r.asks[0] ? price(r.asks[0][0]) : "\u2013"}</td>
                      <td className="num">{signed(r.position)}</td>
                      <td className="num">{dollars(r.var, 2)}</td>
                      <td className="num">{count(r.latency_ns)} ns</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </section>
        </div>
      </div>
    </>
  );
}

export function App() {
  const { state, connection } = useStream(wsUrl);
  const [picked, setPicked] = useState<string | null>(null);
  const names = Object.keys(state).sort();
  const name = picked && state[picked] ? picked : names[0];
  const current = name ? state[name] : undefined;
  return (
    <main>
      <header className="top">
        <h1>Order book and risk</h1>
        {current && (
          <label>
            Instrument
            <select value={name} onChange={(e) => setPicked(e.target.value)}>
              {names.map((n) => <option key={n}>{n}</option>)}
            </select>
          </label>
        )}
        {current && <span className="muted">Feed time {clock(current.last.ts_ns)}, event {count(current.last.seq)}</span>}
        <span className={`status ${connection}`} role="status">
          {connection === "live" ? "\u25CF Live" : connection === "connecting" ? "\u25CB Connecting" : "\u25B2 Disconnected, retrying"}
        </span>
      </header>
      {current ? (
        <Instrument key={name} s={current} />
      ) : (
        <p className="muted">
          No updates yet from {wsUrl}. Start the stream with <code>uv run obr stream --data data/synth --log results/raw/demo</code>
        </p>
      )}
    </main>
  );
}
