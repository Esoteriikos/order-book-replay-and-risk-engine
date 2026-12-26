"""Find the levels that enter or leave a level-N feed's visible depth.

A LOBSTER level-10 message file only carries events for the ten best levels a
side. When a level empties, the eleventh becomes visible without a message;
when a new level is inserted, the tenth drops out and its later changes are
never reported. Replaying messages alone therefore goes wrong within minutes.

This reads the orderbook file once and writes `<name>_window_N.csv` with rows
of `row,side,price,size`: after message `row`, set that level (0 = it left).
Only levels at the edge of the window are written. A difference anywhere else
would be an error in the replay or the data, so it is counted, never patched.
"""

from __future__ import annotations

from pathlib import Path

import pandas as pd

from obr.lobster import ADD, EMPTY_ASK, EMPTY_BID, EXECUTE, read_messages, sibling_path


def edge_updates(
    side: int, expected: dict[int, int], actual: dict[int, int], levels: int
) -> tuple[list[tuple[int, int, int]], int]:
    """Updates turning `expected` into `actual` at the deep edge, and unexplained differences."""
    if expected == actual:
        return [], 0
    updates: list[tuple[int, int, int]] = []
    unexplained = 0
    kept = [p * side for p in expected if p in actual]
    worst_kept = min(kept) if kept else None  # signed, so smaller is deeper on both sides
    worst_actual = min((p * side for p in actual), default=None)
    for p, q in expected.items():
        if p in actual:
            unexplained += actual[p] != q
        elif len(actual) == levels and worst_actual is not None and p * side < worst_actual:
            updates.append((side, p, 0))
        else:
            unexplained += 1
    for p, q in actual.items():
        if p not in expected:
            if worst_kept is None or p * side < worst_kept:
                updates.append((side, p, q))
            else:
                unexplained += 1
    return updates, unexplained


def _sides(row: list[int]) -> tuple[dict[int, int], dict[int, int]]:
    """(bids, asks) of one orderbook row, without the dummy entries for empty levels."""
    asks = dict(zip(row[0::4], row[1::4], strict=True))
    bids = dict(zip(row[2::4], row[3::4], strict=True))
    for d in (bids, asks):
        d.pop(EMPTY_ASK, None)
        d.pop(EMPTY_BID, None)
    return bids, asks


def write_window(message_path: str | Path) -> dict:
    msgs = read_messages(message_path)
    book = pd.read_csv(sibling_path(message_path, "orderbook"), header=None)
    levels = book.shape[1] // 4
    rows = book.to_numpy().tolist()
    cols = [msgs[c].tolist() for c in ("type", "direction", "price", "size")]
    out = sibling_path(message_path, "window")
    prev = _sides(rows[0])
    count = unexplained = 0
    with open(out, "w", newline="\n") as f:
        for i, (typ, side, price, size) in enumerate(zip(*cols, strict=True)):
            if i == 0:
                continue
            now = _sides(rows[i])
            if ADD <= typ <= EXECUTE:
                d = prev[0] if side > 0 else prev[1]
                left = d.get(price, 0) + (size if typ == ADD else -size)
                if left > 0:
                    d[price] = left
                else:
                    d.pop(price, None)
            for s, want, have in ((1, prev[0], now[0]), (-1, prev[1], now[1])):
                ups, bad = edge_updates(s, want, have, levels)
                unexplained += bad
                count += len(ups)
                f.writelines(f"{i},{a},{p},{q}\n" for a, p, q in ups)
            prev = now
    return {"path": str(out), "messages": len(msgs), "updates": count, "unexplained": unexplained}
