"""Seeded message feed generator in the LOBSTER layout.

Seeded, so the same arguments give the same files. The generator keeps a
complete book and writes the top-N after every message, like LOBSTER's
orderbook file. The seed row (row 0) holds at most N levels per side so the
engine, which seeds from that row, can match every later row exactly.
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


def _row(bids: dict[int, int], asks: dict[int, int], levels: int) -> str:
    a = sorted(asks.items())
    b = sorted(bids.items(), reverse=True)
    cols: list[int] = []
    for i in range(levels):
        ap, asz = a[i] if i < len(a) else (EMPTY_ASK, 0)
        bp, bsz = b[i] if i < len(b) else (EMPTY_BID, 0)
        cols += [ap, asz, bp, bsz]
    return ",".join(map(str, cols))


def generate_instrument(name: str, cfg: SynthConfig, rng: random.Random, out_dir: Path) -> dict:
    tick, levels = cfg.tick, cfg.levels
    mid = cfg.mid + rng.randint(-50, 50) * tick
    bids: dict[int, int] = {}
    asks: dict[int, int] = {}
    # Seed: `levels` levels a side, sizes in round lots.
    for i in range(levels):
        bids[mid - tick * (i + 1)] = 100 * rng.randint(1, 20)
        asks[mid + tick * (i + 1)] = 100 * rng.randint(1, 20)

    span_ns = (cfg.end_s - cfg.start_s) * 1_000_000_000
    t_ns = cfg.start_s * 1_000_000_000
    gap_ns = cfg.mean_gap_us * 1000.0
    oid = 1
    msgs: list[str] = []
    rows: list[str] = []

    def emit(typ: int, size: int, price: int, side: int) -> None:
        nonlocal oid
        msgs.append(f"{format_time(t_ns)},{typ},{oid},{size},{price},{side}")
        rows.append(_row(bids, asks, levels))
        oid += 1

    # Message 0 is already reflected in row 0 (the seed), as in LOBSTER.
    first_px = mid + tick
    asks[first_px] += 100
    emit(ADD, 100, first_px, -1)

    pressure = 0.0  # slow-moving buy/sell pressure so the mid drifts
    while len(msgs) < cfg.messages:
        t_ns += int(rng.expovariate(1.0 / gap_ns)) + 1
        if t_ns >= cfg.start_s * 1_000_000_000 + span_ns:
            t_ns = cfg.start_s * 1_000_000_000 + span_ns - 1
        pressure = 0.98 * pressure + rng.gauss(0.0, 0.05)
        buy = rng.random() < 0.5 + max(-0.3, min(0.3, pressure))
        side = 1 if buy else -1
        book = bids if buy else asks
        other = asks if buy else bids
        u = rng.random()
        # Keep a few levels a side: a liquid stock is never one-sided for long.
        if len(book) < levels // 2 or u < 0.45:
            # passive add near the touch, deeper with geometric decay
            if book:
                best = max(book) if buy else min(book)
            else:
                best = (
                    (min(other) - tick) if buy and other else (max(other) + tick) if other else mid
                )
            depth = 0
            while depth < levels * 2 and rng.random() < 0.6:
                depth += 1
            price = best - depth * tick if buy else best + depth * tick
            # Step inside a wide spread, or executions would pull the sides apart.
            if book and other:
                gap = abs(min(other) - max(book)) if buy else abs(min(book) - max(other))
                room = gap // tick - 1
                if room > 0 and rng.random() < 0.5:
                    price = best + side * tick * rng.randint(1, (room + 1) // 2)
            # do not cross the book
            if buy and other and price >= min(other):
                price = min(other) - tick
            if not buy and other and price <= max(other):
                price = max(other) + tick
            size = 100 * rng.randint(1, 10)
            book[price] = book.get(price, 0) + size
            emit(ADD, size, price, side)
        elif u < 0.80:
            price = rng.choice(list(book))
            have = book[price]
            if rng.random() < 0.5 and have > 100:
                size = 100 * rng.randint(1, have // 100 - 1) if have >= 200 else have
                typ = CANCEL
            else:
                size = have
                typ = DELETE
            if size >= have:
                size = have
                del book[price]
            else:
                book[price] -= size
            emit(typ, size, price, side)
        else:
            # aggressive order from the other side executes against our touch
            if len(other) < levels // 2:
                continue
            price = min(other) if buy else max(other)
            # 'other' here is the side being hit: a buy aggressor hits asks.
            hit = other
            have = hit[price]
            size = min(have, 100 * rng.randint(1, 5))
            if size >= have:
                del hit[price]
            else:
                hit[price] -= size
            emit(EXECUTE, size, price, -side)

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
        "final_levels": [len(bids), len(asks)],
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
