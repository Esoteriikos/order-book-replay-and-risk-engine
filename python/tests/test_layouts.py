from __future__ import annotations

from pathlib import Path

from obr.layouts import compare, parse_cachegrind, table

SUMMARY = """\
==1== I   refs:      1,234,567
==1== D   refs:      400,000  (300,000 rd   + 100,000 wr)
==1== D1  misses:      5,678  (  5,000 rd   +     678 wr)
==1== LLd misses:         90  (     80 rd   +      10 wr)
==1== D1  miss rate:     1.4% (    1.7%     +     0.7%  )
"""


def test_parse_cachegrind() -> None:
    assert parse_cachegrind(SUMMARY) == {
        "instructions": 1_234_567,
        "d1_misses": 5_678,
        "ll_misses": 90,
    }


def test_every_workload_is_reported(engine: Path, feed: list[str], monkeypatch: object) -> None:
    import obr.layouts

    monkeypatch.setattr(obr.layouts.shutil, "which", lambda _: None)  # type: ignore[attr-defined]
    monkeypatch.setattr(obr.layouts, "THIN_MESSAGES", 2_000)  # type: ignore[attr-defined]
    r = compare(feed, "generated", repeats=1)
    assert [len(w["layouts"]) for w in r["workloads"].values()] == [5, 5, 2]
    assert "std::map" in table(r)
