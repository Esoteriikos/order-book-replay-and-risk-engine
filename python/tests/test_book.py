from __future__ import annotations

import random

from obr.book import Book
from obr.lobster import ADD, CANCEL, EXECUTE, OWN_FILL, load_events, read_messages


def check_invariants(book: Book) -> None:
    bids, asks = book.top(1, 10**6), book.top(-1, 10**6)
    assert [p for p, _ in bids] == sorted((p for p, _ in bids), reverse=True)
    assert [p for p, _ in asks] == sorted(p for p, _ in asks)
    assert all(q > 0 for _, q in bids + asks)
    assert book.best_bid == (bids[0][0] if bids else None)
    assert book.best_ask == (asks[0][0] if asks else None)


def test_random_messages_keep_order_and_positive_sizes() -> None:
    rng = random.Random(5)
    book = Book()
    for _ in range(5_000):
        side = rng.choice((1, -1))
        price = 1_000_000 - side * 100 * rng.randint(1, 30)
        book.apply(rng.choice((ADD, ADD, CANCEL, EXECUTE)), side, price, rng.randint(1, 300))
        check_invariants(book)
    assert book.clamps > 0  # cancels were not limited to resting size


def test_generated_feed_never_crosses_or_clamps(feed: list[str]) -> None:
    for path in feed:
        events, seed, first = load_events(path)
        assert first == 1
        book = Book()
        book.seed(*seed)
        cols = (events[c].tolist() for c in ("type", "direction", "price", "size"))
        for typ, side, price, size in zip(*cols, strict=True):
            if typ != OWN_FILL:
                book.apply(typ, side, price, size)
            if book.best_bid is not None and book.best_ask is not None:
                assert book.best_bid < book.best_ask
        assert book.clamps == 0
        check_invariants(book)


def test_generated_times_are_sorted(feed: list[str]) -> None:
    assert read_messages(feed[0])["ts_ns"].is_monotonic_increasing
