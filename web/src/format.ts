export const price = (ticks: number) => (ticks / 10000).toFixed(2);
export const count = (n: number) => n.toLocaleString("en-US");

export function dollars(v: number, digits = 0): string {
  const s = Math.abs(v).toLocaleString("en-US", {
    minimumFractionDigits: digits,
    maximumFractionDigits: digits,
  });
  return `${v < 0 ? "\u2212" : ""}$${s}`;
}

export const signed = (n: number) => (n < 0 ? `\u2212${count(-n)}` : count(n));

/** Nanoseconds after midnight as HH:MM:SS.mmm */
export function clock(ns: number): string {
  const ms = Math.floor(ns / 1e6);
  const p = (n: number, w = 2) => String(n).padStart(w, "0");
  return `${p(Math.floor(ms / 3600000))}:${p(Math.floor(ms / 60000) % 60)}:${p(Math.floor(ms / 1000) % 60)}.${p(ms % 1000, 3)}`;
}

const TYPES: Record<number, string> = {
  1: "Add",
  2: "Cancel",
  3: "Delete",
  4: "Execute",
  5: "Hidden execution",
  6: "Cross",
  7: "Halt",
  8: "Own fill",
  9: "Gap",
  10: "Resync",
};
export const eventName = (t: number) => TYPES[t] ?? `Type ${t}`;
