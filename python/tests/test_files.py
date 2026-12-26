from __future__ import annotations

import io
import zipfile
from pathlib import Path

import pandas as pd
import pytest

from obr.fetch import extract_csv
from obr.lobster import EXECUTE, load_events, read_fills, read_messages, sibling_path, time_to_ns
from obr.synth import SynthConfig, generate, sample_fills


def test_time_is_exact_to_the_nanosecond() -> None:
    got = time_to_ns(pd.Series(["34200.017459617", "34200.5", "34200", "34200.1897676071"]))
    assert got.tolist() == [34200017459617, 34200500000000, 34200000000000, 34200189767607]


def test_sibling_path() -> None:
    p = Path("d/AMZN_2012-06-21_1_2_message_10.csv")
    assert sibling_path(p, "orderbook").name == "AMZN_2012-06-21_1_2_orderbook_10.csv"
    with pytest.raises(ValueError):
        sibling_path("d/AMZN.csv", "fills")


def test_generator_is_deterministic(tmp_path: Path) -> None:
    cfg = SynthConfig(instruments=1, messages=2_000, seed=11, fills=20)
    generate(cfg, tmp_path / "a")
    generate(cfg, tmp_path / "b")
    names = sorted(p.name for p in (tmp_path / "a").iterdir())
    assert len(names) == 3
    for n in names:
        assert (tmp_path / "a" / n).read_bytes() == (tmp_path / "b" / n).read_bytes()


def test_fills_sort_after_feed_at_equal_time(tmp_path: Path) -> None:
    m = tmp_path / "ABC_x_message_1.csv"
    m.write_text("34200.1,1,1,10,999900,1\n34200.2,1,2,10,999900,1\n")
    (tmp_path / "ABC_x_orderbook_1.csv").write_text("1000100,5,999900,10\n1000100,5,999900,20\n")
    (tmp_path / "ABC_x_fills_1.csv").write_text("34200.0,7,999900,1\n34200.2,3,999900,-1\n")
    events, seed, first = load_events(m)
    assert first == 1
    assert seed == ({999900: 10}, {1000100: 5})
    assert events["type"].tolist() == [8, 1, 8]


def test_sampled_fills_come_from_executions(feed: list[str], tmp_path: Path) -> None:
    src = Path(feed[0])
    dst = tmp_path / src.name
    dst.write_bytes(src.read_bytes())
    out, n = sample_fills(dst, fraction=0.5, seed=2)
    fills = read_fills(out)
    msgs = read_messages(dst)
    assert n == len(fills) > 0
    assert set(fills["ts_ns"]) <= set(msgs.loc[msgs["type"] == EXECUTE, "ts_ns"])


def test_archive_members_cannot_leave_the_directory(tmp_path: Path) -> None:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        z.writestr("../../evil.csv", "1")
        z.writestr("readme.txt", "x")
    files = extract_csv(buf.getvalue(), tmp_path / "out")
    assert files == [tmp_path / "out" / "evil.csv"]
