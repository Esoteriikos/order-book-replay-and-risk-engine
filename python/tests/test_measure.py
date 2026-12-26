from __future__ import annotations

from pathlib import Path

from obr.measure import measure, peak_memory_mb, pick_median, table


def row(rate: int, p99: int) -> dict:
    lat = {"p50": 1, "p99": p99, "p999": 1, "max": 1}
    return {"messages_per_s": rate, "latency_ns": lat, "process_s": rate / 10, "peak_memory_mb": 1}


def test_median_run_and_ranges() -> None:
    m = pick_median([row(30, 5), row(10, 9), row(20, 7)])
    assert m["messages_per_s"] == 20
    assert m["messages_per_s_range"] == [10, 30]
    assert m["p99_ns_range"] == [5, 9]
    assert m["process_s_median"] == 2.0


def test_measure_checks_hashes_and_fills_every_row(engine: Path, feed: list[str]) -> None:
    r = measure(feed, "generated", engine_runs=1, baseline_runs=1)
    assert r["same_hashes_in_every_run"]
    assert len(r["results"]) == 4
    for name, v in r["results"].items():
        assert v["messages_per_s"] > 0
        assert v["peak_memory_mb"] > 1
        assert (v["latency_ns"] is None) == ("timer off" in name)
        assert name in table(r)
    assert peak_memory_mb() > 10
