from __future__ import annotations

from pathlib import Path

from obr.load import load, table


def test_streaming_memory_does_not_grow_with_the_feed(engine: Path) -> None:
    r = load(lengths=[100_000, 800_000], widths=[1, 6], wide_length=50_000, threads=2)
    peak = {(x["mode"], x["messages"] > 400_000): x["peak_memory_mb"] for x in r["length"]}
    assert peak["whole", True] > peak["whole", False] + 15
    assert abs(peak["stream", True] - peak["stream", False]) < 3
    one, six = (x["messages"] for x in r["width"])
    assert 5.5 * one < six < 6.5 * one
    assert "stream" in table(r)
