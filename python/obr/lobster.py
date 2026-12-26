"""LOBSTER file layout: paths, message columns, orderbook rows, binary records."""

from __future__ import annotations

from pathlib import Path

import numpy as np
import pandas as pd

MESSAGE_COLUMNS = ["time", "type", "order_id", "size", "price", "direction"]
FILL_COLUMNS = ["time", "size", "price", "direction"]
WINDOW_COLUMNS = ["row", "side", "price", "size"]
EMPTY_ASK = -9999999999
EMPTY_BID = 9999999999

ADD, CANCEL, DELETE, EXECUTE, EXECUTE_HIDDEN, CROSS, HALT, OWN_FILL = 1, 2, 3, 4, 5, 6, 7, 8

# Matches obr::Record in cpp/include/obr/risk.hpp (64 bytes, little-endian).
RECORD_DTYPE = np.dtype(
    [
        ("seq", "<u8"),
        ("ts_ns", "<i8"),
        ("bid", "<i4"),
        ("ask", "<i4"),
        ("bid_sz", "<i4"),
        ("ask_sz", "<i4"),
        ("position", "<i8"),
        ("exposure", "<f8"),
        ("var", "<f8"),
        ("latency_ns", "<u4"),
        ("instrument", "<u2"),
        ("type", "u1"),
        ("flags", "u1"),
    ]
)
assert RECORD_DTYPE.itemsize == 64

FLAG_CLAMP, FLAG_OUT_OF_RANGE, FLAG_OWN_FILL, FLAG_ONE_SIDED = 1, 2, 4, 8
FLAG_GAP, FLAG_STALE = 16, 32


def sibling_path(message_path: str | Path, kind: str) -> Path:
    """`X_message_10.csv` -> `X_<kind>_10.csv`."""
    p = Path(message_path)
    name = p.name
    i = name.rfind("_message_")
    if i < 0:
        raise ValueError(f"{name} does not contain '_message_'")
    return p.with_name(name[:i] + f"_{kind}_" + name[i + len("_message_") :])


def instrument_name(message_path: str | Path) -> str:
    return Path(message_path).name.split("_", 1)[0]


def _read_csv(path: str | Path, columns: list[str]) -> pd.DataFrame:
    with open(path) as f:
        if f.readline().count(",") > len(columns) - 1:
            raise ValueError(f"{path} has sequence numbers; only the engine puts those in order")
    # Time is read as text: pandas' default float parser can lose the last digit.
    df = pd.read_csv(path, header=None, names=columns, dtype={"time": str})
    if not df["time"].iloc[:1].str.match(r"\s*\d").all():  # header row
        df = pd.read_csv(path, header=0, names=columns, dtype={"time": str})
    df["ts_ns"] = time_to_ns(df["time"])
    if df["price"].dtype.kind == "f":  # empty where the feed gives only the order id
        df[["price", "direction"]] = df[["price", "direction"]].fillna(0).astype(np.int64)
    return df


def read_messages(path: str | Path) -> pd.DataFrame:
    return _read_csv(path, MESSAGE_COLUMNS)


def read_fills(path: str | Path) -> pd.DataFrame:
    return _read_csv(path, FILL_COLUMNS)


def time_to_ns(times: pd.Series) -> np.ndarray:
    """Seconds after midnight as text to int64 nanoseconds, exact to 9 decimals."""
    parts = times.astype(str).str.strip().str.partition(".")
    frac = parts[2].str.slice(0, 9).str.ljust(9, "0")
    return parts[0].to_numpy(dtype=np.int64) * 1_000_000_000 + frac.to_numpy(dtype=np.int64)


def load_events(message_path: str | Path) -> tuple[pd.DataFrame, tuple[dict, dict], int]:
    """Feed and own fills merged by time, the seed book, and the first sequence number.

    Row 0 of the orderbook file is the book after message 0, so when it exists
    message 0 is dropped and sequence numbers start at 1. Fills sort after feed
    messages with the same timestamp.
    """
    events = read_messages(message_path)
    events["window_n"] = 0
    window_path = sibling_path(message_path, "window")
    if window_path.exists():
        rows = pd.read_csv(window_path, header=None, names=WINDOW_COLUMNS)["row"]
        events["window_n"] = np.bincount(rows, minlength=len(events))
    seed: tuple[dict, dict] = ({}, {})
    first = 0
    seed_message = None
    ob_path = sibling_path(message_path, "orderbook")
    if ob_path.exists():
        seed = seed_from_row(pd.read_csv(ob_path, header=None, nrows=1).to_numpy(np.int64)[0])
        if (seed[0] or seed[1]) and len(events):
            m0 = events.iloc[0]
            seed_message = tuple(
                int(m0[c]) for c in ("type", "order_id", "direction", "price", "size")
            )
            events = events.iloc[1:]
            first = 1
    fills_path = sibling_path(message_path, "fills")
    if fills_path.exists():
        fills = read_fills(fills_path).assign(type=OWN_FILL, order_id=0, window_n=0)
        events = pd.concat([events, fills[events.columns]], ignore_index=True)
        events = events.sort_values("ts_ns", kind="stable")
    events = events.reset_index(drop=True)
    events.attrs["seed_message"] = seed_message
    return events, seed, first


def read_window(message_path: str | Path) -> list[tuple[int, int, int]]:
    """(side, price, size) updates in feed order; `window_n` says how many follow each message."""
    path = sibling_path(message_path, "window")
    if not path.exists():
        return []
    df = pd.read_csv(path, header=None, names=WINDOW_COLUMNS)
    return list(zip(df["side"].tolist(), df["price"].tolist(), df["size"].tolist(), strict=True))


def seed_from_row(row: np.ndarray) -> tuple[dict[int, int], dict[int, int]]:
    """(bids, asks) price->size from one orderbook row; empty levels skipped."""
    bids: dict[int, int] = {}
    asks: dict[int, int] = {}
    for i in range(0, len(row), 4):
        ap, asz, bp, bsz = (int(x) for x in row[i : i + 4])
        if asz > 0 and 0 < ap <= 2_000_000_000:
            asks[ap] = asz
        if bsz > 0 and 0 < bp <= 2_000_000_000:
            bids[bp] = bsz
    return bids, asks


def read_records(path: str | Path) -> np.ndarray:
    return np.fromfile(path, dtype=RECORD_DTYPE)


def records_to_frame(path: str | Path) -> pd.DataFrame:
    r = read_records(path)
    df = pd.DataFrame(r)
    both = (df["bid"] > 0) & (df["ask"] > 0)
    df["mid"] = np.where(both, (df["bid"] + df["ask"]) / 2.0 / 10000.0, np.nan)
    df["spread"] = np.where(both, (df["ask"] - df["bid"]) / 10000.0, np.nan)
    tot = df["bid_sz"] + df["ask_sz"]
    df["imbalance"] = np.where(tot > 0, (df["bid_sz"] - df["ask_sz"]) / tot.where(tot > 0, 1), 0.0)
    return df


def format_time(ts_ns: int) -> str:
    return f"{ts_ns // 1_000_000_000}.{ts_ns % 1_000_000_000:09d}"
