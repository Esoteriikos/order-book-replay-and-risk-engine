"""The pandas baseline: load with pandas, iterate rows, dict book, same risk.

This is the version a quant writes in an afternoon. It writes the same
checkpoint hashes and binary records as the engine so the two can be compared.
"""

from __future__ import annotations

import json
import time
from pathlib import Path

import numpy as np
import pandas as pd

from obr.book import Book, Orders, Risk
from obr.lobster import (
    EXECUTE,
    FLAG_ONE_SIDED,
    FLAG_OWN_FILL,
    OWN_FILL,
    RECORD_DTYPE,
    instrument_name,
    load_events,
    read_window,
)


def replay_instrument(
    name: str,
    df: pd.DataFrame,
    seed: tuple[dict, dict],
    first: int,
    window_updates: list[tuple[int, int, int]],
    instrument: int,
    window: int = 1000,
    z: float = 2.326,
    checkpoint_every: int = 10_000,
    timing: bool = True,
) -> dict:
    book = Book()
    book.seed(*seed)
    risk = Risk(window, z)
    order_ids = df["order_id"].to_numpy(dtype=np.int64)
    id_only = bool(((df["direction"] == 0) & (df["type"] <= EXECUTE)).any())
    orders = Orders() if id_only else None
    if orders is not None and first:
        orders.resolve(*df.attrs["seed_message"])  # already in the seed book
    n = len(df)
    types = df["type"].to_numpy(dtype=np.int64)
    sides = df["direction"].to_numpy(dtype=np.int64)
    prices = df["price"].to_numpy(dtype=np.int64)
    sizes = df["size"].to_numpy(dtype=np.int64)
    ts = df["ts_ns"].to_numpy(dtype=np.int64)
    window_n = df["window_n"].to_numpy(dtype=np.int64)
    next_window = iter(window_updates)

    records = np.zeros(n, dtype=RECORD_DTYPE)
    lat = np.zeros(n, dtype=np.int64) if timing else None
    checkpoints: list[tuple[int, int]] = []
    clock = time.perf_counter_ns
    t_start = time.perf_counter()
    for i in range(n):
        t0 = clock() if timing else 0
        seq = first + i
        typ = int(types[i])
        side = int(sides[i])
        flags = 0
        if typ == OWN_FILL:
            risk.on_fill(side, int(sizes[i]))
            flags |= FLAG_OWN_FILL
        else:
            if orders is None:
                book.apply(typ, side, int(prices[i]), int(sizes[i]))
            else:
                known = orders.resolve(typ, int(order_ids[i]), side, int(prices[i]), int(sizes[i]))
                if known is not None:
                    book.apply(typ, *known)
            for _ in range(window_n[i]):
                book.set(*next(next_window))
        bid, ask, bid_sz, ask_sz = risk.update(book)
        if not (bid and ask):
            flags |= FLAG_ONE_SIDED
        rec = records[i]
        rec["seq"] = seq
        rec["ts_ns"] = ts[i]
        rec["bid"] = bid
        rec["ask"] = ask
        rec["bid_sz"] = bid_sz
        rec["ask_sz"] = ask_sz
        rec["position"] = risk.position
        rec["exposure"] = risk.exposure
        rec["var"] = risk.var
        rec["instrument"] = instrument
        rec["type"] = typ
        rec["flags"] = flags
        if timing:
            dt = clock() - t0
            lat[i] = dt
            rec["latency_ns"] = min(dt, 0xFFFFFFFF)
        if checkpoint_every and (seq + 1) % checkpoint_every == 0:
            checkpoints.append((seq, book.hash(risk.position, seq)))
    elapsed = time.perf_counter() - t_start
    if not checkpoints or checkpoints[-1][0] != first + n - 1:
        last = first + n - 1
        checkpoints.append((last, book.hash(risk.position, last)))

    out = {
        "name": name,
        "messages": n,
        "elapsed_s": elapsed,
        "clamps": book.clamps,
        "checkpoints": checkpoints,
        "final_position": risk.position,
        "final_var": risk.var,
        "final_hash": f"{checkpoints[-1][1]:016x}",
        "records": records,
    }
    if timing and lat is not None and len(lat):
        out["latency"] = {
            "p50": int(np.percentile(lat, 50)),
            "p90": int(np.percentile(lat, 90)),
            "p99": int(np.percentile(lat, 99)),
            "p999": int(np.percentile(lat, 99.9)),
            "max": int(lat.max()),
            "mean": float(lat.mean()),
        }
    return out


def run(
    message_paths: list[str],
    out_dir: str | Path | None,
    window: int = 1000,
    z: float = 2.326,
    checkpoint_every: int = 10_000,
    timing: bool = True,
) -> dict:
    t0 = time.perf_counter()
    loaded = [(instrument_name(p), *load_events(p), read_window(p)) for p in message_paths]
    parse_s = time.perf_counter() - t0
    t1 = time.perf_counter()
    results = [
        replay_instrument(name, df, seed, first, updates, k, window, z, checkpoint_every, timing)
        for k, (name, df, seed, first, updates) in enumerate(loaded)
    ]
    # The engine writes its log inside the replay time, so this does too.
    logs: dict[str, str] = {}
    if out_dir is not None:
        Path(out_dir).mkdir(parents=True, exist_ok=True)
        for r in results:
            log = Path(out_dir) / f"{r['name']}.risk.bin"
            r["records"].tofile(log)
            logs[r["name"]] = str(log)
    replay_s = time.perf_counter() - t1
    total = sum(r["messages"] for r in results)
    summary: dict = {
        "messages": total,
        "instruments": len(results),
        "threads": 1,
        "timing": timing,
        "parse_s": parse_s,
        "replay_wall_s": replay_s,
        "messages_per_s": total / replay_s if replay_s > 0 else 0.0,
        "clamps": sum(r["clamps"] for r in results),
        "partitions": [],
    }
    if timing:
        lat = np.concatenate([r["records"]["latency_ns"].astype(np.int64) for r in results])
        summary["latency_ns"] = {
            "count": int(len(lat)),
            "min": int(lat.min()),
            "mean": float(lat.mean()),
            "p50": int(np.percentile(lat, 50)),
            "p90": int(np.percentile(lat, 90)),
            "p99": int(np.percentile(lat, 99)),
            "p999": int(np.percentile(lat, 99.9)),
            "max": int(lat.max()),
        }
    if out_dir is not None:
        out = Path(out_dir)
        with open(out / "checkpoints.csv", "w", newline="\n") as f:
            f.write("instrument,seq,hash\n")
            for r in results:
                for seq, h in r["checkpoints"]:
                    f.write(f"{r['name']},{seq},{h:016x}\n")
    for r in results:
        part = {k: v for k, v in r.items() if k not in ("records", "checkpoints")}
        if out_dir is not None:
            part["log"] = logs[r["name"]]
        summary["partitions"].append(part)
    from obr.measure import peak_memory_mb

    summary["peak_memory_mb"] = peak_memory_mb()
    if out_dir is not None:
        with open(Path(out_dir) / "summary.json", "w") as f:
            json.dump(summary, f, indent=2)
    return summary
