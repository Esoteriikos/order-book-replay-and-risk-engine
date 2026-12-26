"""Pure-Python price-level book and risk, the reference for the C++ engine.

The arithmetic order in `Risk.update` is the same as `cpp/src/risk.cpp`, so
the two implementations produce identical doubles and identical hashes.
"""

from __future__ import annotations

import math
import struct

from obr.lobster import ADD, CANCEL, DELETE, EXECUTE

FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
MASK64 = (1 << 64) - 1

_I32 = struct.Struct("<i")
_I64 = struct.Struct("<q")
_U64 = struct.Struct("<Q")


def _fnv(h: int, data: bytes) -> int:
    for b in data:
        h ^= b
        h = (h * FNV_PRIME) & MASK64
    return h


class Book:
    """Two dicts price->size. Best levels found with max/min when the touch empties."""

    __slots__ = ("bids", "asks", "best_bid", "best_ask", "clamps")

    def __init__(self) -> None:
        self.bids: dict[int, int] = {}
        self.asks: dict[int, int] = {}
        self.best_bid: int | None = None
        self.best_ask: int | None = None
        self.clamps = 0

    def seed(self, bids: dict[int, int], asks: dict[int, int]) -> None:
        self.bids = dict(bids)
        self.asks = dict(asks)
        self.best_bid = max(self.bids) if self.bids else None
        self.best_ask = min(self.asks) if self.asks else None

    def set(self, side: int, price: int, size: int) -> None:
        """Set a level directly: one that entered or left the visible depth."""
        book = self.bids if side > 0 else self.asks
        book.pop(price, None)
        if size > 0:
            book[price] = size
        if side > 0:
            self.best_bid = max(book) if book else None
        else:
            self.best_ask = min(book) if book else None

    def apply(self, typ: int, side: int, price: int, size: int) -> bool:
        if typ == ADD:
            if side > 0:
                self.bids[price] = self.bids.get(price, 0) + size
                if self.best_bid is None or price > self.best_bid:
                    self.best_bid = price
            else:
                self.asks[price] = self.asks.get(price, 0) + size
                if self.best_ask is None or price < self.best_ask:
                    self.best_ask = price
            return True
        if typ in (CANCEL, DELETE, EXECUTE):
            book = self.bids if side > 0 else self.asks
            after = book.get(price, 0) - size
            if after < 0:
                self.clamps += 1
                after = 0
            if after == 0:
                book.pop(price, None)
                if side > 0 and price == self.best_bid:
                    self.best_bid = max(book) if book else None
                elif side < 0 and price == self.best_ask:
                    self.best_ask = min(book) if book else None
            else:
                book[price] = after
            return True
        return False

    def top(self, side: int, n: int) -> list[tuple[int, int]]:
        if side > 0:
            prices = sorted(self.bids, reverse=True)[:n]
            return [(p, self.bids[p]) for p in prices]
        prices = sorted(self.asks)[:n]
        return [(p, self.asks[p]) for p in prices]

    def hash(self, position: int, seq: int) -> int:
        h = FNV_OFFSET
        for p in sorted(self.bids):
            h = _fnv(h, _I32.pack(p))
            h = _fnv(h, _I32.pack(self.bids[p]))
        for p in sorted(self.asks):
            h = _fnv(h, _I32.pack(p))
            h = _fnv(h, _I32.pack(self.asks[p]))
        h = _fnv(h, _I64.pack(position))
        h = _fnv(h, _U64.pack(seq))
        return h


class Orders:
    """Resting orders by id, for feeds that name only the order. Mirrors obr::OrderMap."""

    def __init__(self) -> None:
        self.by_id: dict[int, list[int]] = {}  # id -> [side, price, size]

    def resolve(
        self, typ: int, oid: int, side: int, price: int, size: int
    ) -> tuple[int, int, int] | None:
        """(side, price, size) to apply, or None for an order never seen."""
        if typ == ADD:
            if oid in self.by_id:
                return None
            self.by_id[oid] = [side, price, size]
            return side, price, size
        if typ not in (CANCEL, DELETE, EXECUTE):
            return side, price, size
        order = self.by_id.get(oid)
        if order is None:
            return (side, price, size) if side else None
        if not side:
            side, price = order[0], order[1]
            if typ == DELETE or size > order[2]:
                size = order[2]
        if typ == DELETE or size >= order[2]:
            del self.by_id[oid]
        else:
            order[2] -= size
        return side, price, size


class Risk:
    """Rolling parametric VaR. Mirrors obr::Risk."""

    __slots__ = (
        "window",
        "z",
        "position",
        "mid",
        "spread",
        "imbalance",
        "var",
        "ring",
        "head",
        "n",
        "sum",
        "sumsq",
        "exposure",
    )

    def __init__(self, window: int = 1000, z: float = 2.326) -> None:
        self.window = window
        self.z = z
        self.position = 0
        self.mid = 0.0
        self.spread = 0.0
        self.imbalance = 0.0
        self.var = 0.0
        self.exposure = 0.0
        self.ring = [0.0] * window
        self.head = 0
        self.n = 0
        self.sum = 0.0
        self.sumsq = 0.0

    def on_fill(self, side: int, size: int) -> None:
        self.position += size if side > 0 else -size

    def update(self, book: Book) -> tuple[int, int, int, int]:
        bb, ba = book.best_bid, book.best_ask
        bid = bb if bb is not None else 0
        ask = ba if ba is not None else 0
        bid_sz = book.bids[bb] if bb is not None else 0
        ask_sz = book.asks[ba] if ba is not None else 0
        if bb is not None and ba is not None:
            new_mid = (float(bid) + float(ask)) / 2.0 / 10000.0
            self.spread = (float(ask) - float(bid)) / 10000.0
            tot = float(bid_sz) + float(ask_sz)
            self.imbalance = (float(bid_sz) - float(ask_sz)) / tot if tot > 0.0 else 0.0
            if self.mid > 0.0:
                ret = (new_mid - self.mid) / self.mid
                if self.n == self.window:
                    old = self.ring[self.head]
                    self.sum -= old
                    self.sumsq -= old * old
                else:
                    self.n += 1
                self.ring[self.head] = ret
                self.head = 0 if self.head + 1 == self.window else self.head + 1
                self.sum += ret
                self.sumsq += ret * ret
            self.mid = new_mid
        stdev = 0.0
        if self.n >= 2:
            nn = float(self.n)
            var = (self.sumsq - self.sum * self.sum / nn) / (nn - 1.0)
            if var < 0.0:
                var = 0.0
            stdev = math.sqrt(var)
        self.exposure = float(self.position) * self.mid
        self.var = float(abs(self.position)) * self.mid * self.z * stdev
        return bid, ask, bid_sz, ask_sz
