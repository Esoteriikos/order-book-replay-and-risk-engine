// Messages sent by `obr stream`, and the state the page keeps from them.

export type Level = [price: number, size: number]; // price in 1e-4 dollars

export interface Update {
  instrument: string;
  seq: number;
  ts_ns: number;
  type: number;
  bids: Level[];
  asks: Level[];
  mid: number | null;
  spread: number | null;
  imbalance: number;
  position: number;
  exposure: number;
  var: number;
  latency_ns: number;
  flags: number;
  sent_ms: number;
}

export interface Point {
  seq: number;
  mid: number | null;
  var: number;
}

export interface InstrumentState {
  last: Update;
  hopMs: number; // server send to browser receive
  history: Point[];
  latencies: number[]; // engine ns, most recent last
  recent: Update[]; // most recent first
}

export type State = Record<string, InstrumentState>;

export const HISTORY = 600;
export const LATENCY_WINDOW = 1000;
export const RECENT = 12;

export function parseUpdate(text: string): Update | null {
  let v: unknown;
  try {
    v = JSON.parse(text);
  } catch {
    return null;
  }
  if (typeof v !== "object" || v === null) return null;
  const u = v as Partial<Update>;
  const ok =
    typeof u.instrument === "string" &&
    typeof u.seq === "number" &&
    typeof u.latency_ns === "number" &&
    Array.isArray(u.bids) &&
    Array.isArray(u.asks);
  return ok ? (v as Update) : null;
}

/** Apply a batch of updates. A sequence number going back means the replay restarted. */
export function applyUpdates(state: State, batch: { update: Update; receivedMs: number }[]): State {
  const next = { ...state };
  for (const { update: u, receivedMs } of batch) {
    const old = next[u.instrument];
    const prev = old && u.seq > old.last.seq ? old : undefined;
    next[u.instrument] = {
      last: u,
      hopMs: Math.max(0, receivedMs - u.sent_ms),
      history: [...(prev?.history ?? []), { seq: u.seq, mid: u.mid, var: u.var }].slice(-HISTORY),
      latencies: [...(prev?.latencies ?? []), u.latency_ns].slice(-LATENCY_WINDOW),
      recent: [u, ...(prev?.recent ?? [])].slice(0, RECENT),
    };
  }
  return next;
}

/** Nearest-rank percentile, the same definition the engine's histogram uses. */
export function percentile(values: number[], p: number): number | null {
  if (values.length === 0) return null;
  const sorted = [...values].sort((a, b) => a - b);
  const rank = Math.max(1, Math.ceil((p / 100) * sorted.length));
  return sorted[rank - 1] ?? null;
}
