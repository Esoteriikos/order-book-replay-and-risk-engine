"""WebSocket stream of the engine's risk log for the web view.

Reads `<name>.risk.bin` written by obr-replay and the message file it came
from, rebuilds book depth in Python as it paces through the records, and sends
one JSON object per update: top-N depth, risk fields from the record, the
engine's per-message latency, and the send time so the view can measure the
hop to the browser. The risk values are the engine's; the depth is rebuilt
here because the record only carries the touch.
"""

from __future__ import annotations

import asyncio
import json
import time
from pathlib import Path

import numpy as np

from obr.book import Book, Orders
from obr.lobster import (
    OWN_FILL,
    instrument_name,
    load_events,
    read_records,
    read_window,
)


def load_pair(message_path: str | Path, log_dir: str | Path) -> dict:
    name = instrument_name(message_path)
    events, seed, first = load_events(message_path)
    records = read_records(Path(log_dir) / f"{name}.risk.bin")
    if len(records) != len(events):
        raise ValueError(
            f"{name}: log has {len(records)} records but the feed has {len(events)} events; "
            "run `obr replay` on these files again"
        )
    return {
        "name": name,
        "messages": events,
        "seed": seed,
        "first": first,
        "window": read_window(message_path),
        "records": records,
    }


def iter_updates(pair: dict, levels: int = 10):
    """Yield one dict per record, with depth rebuilt from the messages."""
    df = pair["messages"]
    types = df["type"].to_numpy(np.int64)
    sides = df["direction"].to_numpy(np.int64)
    prices = df["price"].to_numpy(np.int64)
    sizes = df["size"].to_numpy(np.int64)
    window_n = df["window_n"].to_numpy(np.int64)
    updates = iter(pair["window"])
    ids = df["order_id"].to_numpy(np.int64)
    orders = Orders()
    if pair["first"]:
        orders.resolve(*df.attrs["seed_message"])
    book = Book()
    book.seed(*pair["seed"])
    for rec in pair["records"]:
        i = int(rec["seq"]) - pair["first"]
        typ = int(types[i])
        if typ != OWN_FILL:
            known = orders.resolve(typ, int(ids[i]), int(sides[i]), int(prices[i]), int(sizes[i]))
            if known is not None:
                book.apply(typ, *known)
            for _ in range(window_n[i]):
                book.set(*next(updates))
        bid, ask = int(rec["bid"]), int(rec["ask"])
        both = bid > 0 and ask > 0
        yield {
            "instrument": pair["name"],
            "seq": int(rec["seq"]),
            "ts_ns": int(rec["ts_ns"]),
            "type": typ,
            "bids": book.top(1, levels),
            "asks": book.top(-1, levels),
            "bid": bid,
            "ask": ask,
            "bid_sz": int(rec["bid_sz"]),
            "ask_sz": int(rec["ask_sz"]),
            "mid": (bid + ask) / 2.0 / 10000.0 if both else None,
            "spread": (ask - bid) / 10000.0 if both else None,
            "imbalance": (
                (int(rec["bid_sz"]) - int(rec["ask_sz"]))
                / (int(rec["bid_sz"]) + int(rec["ask_sz"]))
                if (int(rec["bid_sz"]) + int(rec["ask_sz"])) > 0
                else 0.0
            ),
            "position": int(rec["position"]),
            "exposure": float(rec["exposure"]),
            "var": float(rec["var"]),
            "latency_ns": int(rec["latency_ns"]),
            "flags": int(rec["flags"]),
        }


async def serve(
    message_paths: list[str],
    log_dir: str | Path,
    host: str = "127.0.0.1",
    port: int = 8791,
    rate: float = 50.0,
    levels: int = 10,
    loop_forever: bool = True,
) -> None:
    """Serve every client its own paced replay at `rate` updates per second."""
    import websockets

    pairs = [load_pair(p, log_dir) for p in message_paths]
    total = sum(len(p["records"]) for p in pairs)

    async def handler(ws):
        while True:
            gens = [iter_updates(p, levels) for p in pairs]
            heads = [next(g, None) for g in gens]
            period = 1.0 / rate if rate > 0 else 0.0
            while any(h is not None for h in heads):
                # merge by timestamp across instruments
                k = min(
                    (i for i, h in enumerate(heads) if h is not None),
                    key=lambda i: heads[i]["ts_ns"],
                )
                upd = heads[k]
                heads[k] = next(gens[k], None)
                upd["sent_ms"] = time.time() * 1000.0
                await ws.send(json.dumps(upd))
                if period:
                    await asyncio.sleep(period)
            if not loop_forever:
                break

    try:
        server = await websockets.serve(handler, host, port)
    except OSError as e:
        raise SystemExit(f"cannot listen on {host}:{port} ({e}); choose another --port") from None
    async with server:
        print(
            f"serving {len(pairs)} instruments, {total} records on ws://{host}:{port} at {rate}/s",
            flush=True,
        )
        await asyncio.Future()
