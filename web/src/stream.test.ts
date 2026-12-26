import { describe, expect, it } from "vitest";
import { clock, dollars, eventName, signed } from "./format";
import { HISTORY, applyUpdates, parseUpdate, percentile, type Update } from "./stream";

const update = (seq: number, over: Partial<Update> = {}): Update => ({
  instrument: "A", seq, ts_ns: 34_200_000_000_000 + seq, type: 1,
  bids: [[999_900, 100]], asks: [[1_000_100, 200]], mid: 100, spread: 0.02,
  imbalance: -1 / 3, position: 0, exposure: 0, var: 0, latency_ns: seq, flags: 0, sent_ms: 1000,
  ...over,
});
const at = (u: Update, receivedMs = 1002.5) => ({ update: u, receivedMs });

describe("parseUpdate", () => {
  it("accepts a stream message and rejects anything else", () => {
    expect(parseUpdate(JSON.stringify(update(1)))?.seq).toBe(1);
    expect(parseUpdate("{")).toBeNull();
    expect(parseUpdate("null")).toBeNull();
    expect(parseUpdate('{"instrument":"A"}')).toBeNull();
  });
});

describe("applyUpdates", () => {
  it("keeps instruments apart and measures the hop", () => {
    const s = applyUpdates({}, [at(update(1)), at(update(1, { instrument: "B" })), at(update(2))]);
    expect(Object.keys(s)).toEqual(["A", "B"]);
    expect(s.A?.history.map((p) => p.seq)).toEqual([1, 2]);
    expect(s.A?.hopMs).toBe(2.5);
    expect(s.A?.recent[0]?.seq).toBe(2);
  });
  it("starts over when the replay restarts", () => {
    const s = applyUpdates(applyUpdates({}, [at(update(50))]), [at(update(1))]);
    expect(s.A?.history.map((p) => p.seq)).toEqual([1]);
  });
  it("bounds the history", () => {
    const s = applyUpdates({}, Array.from({ length: HISTORY + 50 }, (_, i) => at(update(i + 1))));
    expect(s.A?.history.length).toBe(HISTORY);
    expect(s.A?.history[0]?.seq).toBe(51);
  });
  it("does not change the state it was given", () => {
    const a = applyUpdates({}, [at(update(1))]);
    applyUpdates(a, [at(update(2))]);
    expect(a.A?.last.seq).toBe(1);
  });
});

it("percentile uses nearest rank", () => {
  const v = Array.from({ length: 100 }, (_, i) => 100 - i);
  expect(percentile(v, 50)).toBe(50);
  expect(percentile(v, 99)).toBe(99);
  expect(percentile([], 99)).toBeNull();
});

it("formats", () => {
  expect(clock(34_200_123_456_789)).toBe("09:30:00.123");
  expect(dollars(-1234.5, 2)).toBe("\u2212$1,234.50");
  expect(signed(-1797)).toBe("\u22121,797");
  expect(eventName(8)).toBe("Own fill");
});
