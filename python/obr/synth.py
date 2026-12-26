"""Seeded message feed generator in the LOBSTER layout.

Seeded, so the same arguments give the same files. Every order is tracked, so
cancels and executions name an order that is really resting. The orderbook file
has the top N levels after each message, like LOBSTER's.
"""

from __future__ import annotations

import random
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass
from pathlib import Path

from obr.lobster import (
    ADD,
    CANCEL,
    DELETE,
    EMPTY_ASK,
    EMPTY_BID,
    EXECUTE,
    format_time,
    read_messages,
    sibling_path,
)


@dataclass
class SynthConfig:
    instruments: int = 4
    messages: int = 200_000
    seed: int = 1
    levels: int = 10
    tick: int = 100  # 1e-4 dollars
    mid: int = 1_000_000  # $100.00
    fills: int = 200
    date: str = "2026-01-01"
    start_s: int = 34_200  # 09:30
    end_s: int = 57_600  # 16:00
    mean_gap_us: float = 200.0
    id_only: bool = False  # leave price and direction out of cancels and executions


def _row(bids: dict[int, int], asks: dict[int, int], levels: int) -> str:
    a = sorted(asks.items())
    b = sorted(bids.items(), reverse=True)
    cols: list[int] = []
    for i in range(levels):
        ap, asz = a[i] if i < len(a) else (EMPTY_ASK, 0)
        bp, bsz = b[i] if i < len(b) else (EMPTY_BID, 0)
        cols += [ap, asz, bp, bsz]
    return ",".join(map(str, cols))


class _Orders:
    """Every resting order, with first-in first-out queues per level."""

    def __init__(self) -> None:
        self.queues: dict[int, dict[int, list[int]]] = {1: {}, -1: {}}
        self.sizes: dict[int, dict[int, int]] = {1: {}, -1: {}}
        self.orders: dict[int, list[int]] = {}  # id -> [side, price, size]
        self.ids: dict[int, list[int]] = {1: [], -1: []}  # may hold ids already gone

    def add(self, oid: int, side: int, price: int, size: int) -> None:
        self.orders[oid] = [side, price, size]
        self.queues[side].setdefault(price, []).append(oid)
        self.sizes[side][price] = self.sizes[side].get(price, 0) + size
        self.ids[side].append(oid)

    def take(self, oid: int, size: int) -> bool:
        """Remove shares from an order; True if it is gone."""
        side, price, have = order = self.orders[oid]
        order[2] = have - size
        self.sizes[side][price] -= size
        if order[2] > 0:
            return False
        del self.orders[oid]
        self.queues[side][price].remove(oid)
        if not self.queues[side][price]:
            del self.queues[side][price], self.sizes[side][price]
        return True

    def pick(self, side: int, rng: random.Random) -> int:
        ids = self.ids[side]
        while True:
            k = rng.randrange(len(ids))
            oid = ids[k]
            if oid in self.orders:
                return oid
            ids[k] = ids[-1]
            ids.pop()


def generate_instrument(name: str, cfg: SynthConfig, rng: random.Random, out_dir: Path) -> dict:
    """Start from an empty book, so every order in the feed has its add in the feed."""
    tick, levels = cfg.tick, cfg.levels
    mid = cfg.mid + rng.randint(-50, 50) * tick
    book = _Orders()
    t_ns = cfg.start_s * 1_000_000_000
    end_ns = cfg.end_s * 1_000_000_000 - 1
    gap_ns = cfg.mean_gap_us * 1000.0
    next_id = 1
    msgs: list[str] = []
    rows: list[str] = []

    def emit(typ: int, oid: int, size: int, price: int, side: int) -> None:
        where = "," if cfg.id_only and typ != ADD else f"{price},{side}"
        msgs.append(f"{format_time(t_ns)},{typ},{oid},{size},{where}")
        rows.append(_row(book.sizes[1], book.sizes[-1], levels))

    def add(side: int, price: int, size: int) -> None:
        nonlocal next_id
        book.add(next_id, side, price, size)
        emit(ADD, next_id, size, price, side)
        next_id += 1

    for i in range(levels):
        for side in (-1, 1):
            add(side, mid - side * tick * (i + 1), 100 * rng.randint(1, 20))

    pressure = 0.0  # slow-moving buy or sell pressure, so the mid drifts
    while len(msgs) < cfg.messages:
        t_ns = min(end_ns, t_ns + int(rng.expovariate(1.0 / gap_ns)) + 1)
        pressure = 0.98 * pressure + rng.gauss(0.0, 0.05)
        side = 1 if rng.random() < 0.5 + max(-0.3, min(0.3, pressure)) else -1
        own, other = book.sizes[side], book.sizes[-side]
        # Signed prices, so that larger is always closer to the touch.
        best = max(p * side for p in own)
        far = min(p * side for p in other)
        u = rng.random()
        # Keep a few levels a side: a liquid stock is never one-sided for long.
        if len(own) < levels // 2 or u < 0.45:
            depth = 0
            while depth < levels * 2 and rng.random() < 0.6:
                depth += 1
            price = best - depth * tick
            # Step inside a wide spread, or executions would pull the sides apart.
            room = (far - best) // tick - 1
            if room > 0 and rng.random() < 0.5:
                price = best + tick * rng.randint(1, (room + 1) // 2)
            add(side, price * side, 100 * rng.randint(1, 10))
        elif u < 0.80:
            oid = book.pick(side, rng)
            _, price, have = book.orders[oid]
            if have >= 200 and rng.random() < 0.5:
                size = 100 * rng.randint(1, have // 100 - 1)
                book.take(oid, size)
                emit(CANCEL, oid, size, price, side)
            else:
                book.take(oid, have)
                emit(DELETE, oid, have, price, side)
        elif len(other) >= levels // 2:
            # An aggressive order trades with the oldest order at the other touch.
            price = far * side
            oid = book.queues[-side][price][0]
            size = min(book.orders[oid][2], 100 * rng.randint(1, 5))
            book.take(oid, size)
            emit(EXECUTE, oid, size, price, -side)

    base = f"{name}_{cfg.date}_{cfg.start_s * 1000}_{cfg.end_s * 1000}"
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / f"{base}_message_{levels}.csv").write_text("\n".join(msgs) + "\n", newline="\n")
    (out_dir / f"{base}_orderbook_{levels}.csv").write_text("\n".join(rows) + "\n", newline="\n")

    # Own fills: random times within the feed, at the seed mid, round lots either way.
    fill_span = max(1, t_ns - cfg.start_s * 1_000_000_000)
    fills: list[tuple[int, int, int, int]] = []
    for _ in range(cfg.fills):
        ft = cfg.start_s * 1_000_000_000 + rng.randrange(fill_span)
        fills.append((ft, 100 * rng.randint(1, 5), mid, rng.choice((1, -1))))
    fills.sort()
    with open(out_dir / f"{base}_fills_{levels}.csv", "w", newline="\n") as f:
        for ft, size, price, fside in fills:
            f.write(f"{format_time(ft)},{size},{price},{fside}\n")

    return {
        "name": name,
        "message_path": str(out_dir / f"{base}_message_{levels}.csv"),
        "messages": len(msgs),
        "fills": len(fills),
        "resting_orders": len(book.orders),
    }


def generate(cfg: SynthConfig, out_dir: str | Path) -> list[dict]:
    out = Path(out_dir)
    if cfg.instruments == 1:
        return [_generate_one(0, cfg, out)]
    # Each instrument has its own seed, so the files do not depend on the pool.
    with ProcessPoolExecutor(max_workers=min(cfg.instruments, 4)) as pool:
        n = cfg.instruments
        return list(pool.map(_generate_one, range(n), [cfg] * n, [out] * n))


def _generate_one(k: int, cfg: SynthConfig, out: Path) -> dict:
    rng = random.Random(cfg.seed * 1_000_003 + k)
    return generate_instrument(f"SYN{k}", cfg, rng, out)


def sample_fills(
    message_path: str | Path, fraction: float = 0.02, seed: int = 1
) -> tuple[Path, int]:
    """Mark a seeded sample of the feed's visible executions as our own fills.

    A feed carries no positions. This writes `<name>_fills_N.csv` as if our
    resting order had been the one hit, so position and VaR have something to do.
    """
    rng = random.Random(seed)
    msgs = read_messages(message_path)
    hits = msgs[msgs["type"] == EXECUTE]
    out = sibling_path(message_path, "fills")
    n = 0
    with open(out, "w", newline="\n") as f:
        for ts, size, price, side in zip(
            hits["ts_ns"], hits["size"], hits["price"], hits["direction"], strict=True
        ):
            if rng.random() < fraction:
                f.write(f"{format_time(int(ts))},{size},{price},{side}\n")
                n += 1
    return out, n
