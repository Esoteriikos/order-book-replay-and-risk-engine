from __future__ import annotations

from pathlib import Path

from obr.lobster import read_window
from obr.window import edge_updates, write_window

STEM = "W_2012-06-21_1_2_"


def test_edge_levels_are_updates_and_inner_differences_are_not() -> None:
    # Best bid gone, a deeper level revealed.
    assert edge_updates(1, {99: 5}, {99: 5, 98: 4}, 2) == ([(1, 98, 4)], 0)
    # A new best ask pushed the deepest one out.
    assert edge_updates(-1, {100: 1, 101: 2, 102: 3}, {100: 1, 101: 2}, 2) == ([(-1, 102, 0)], 0)
    # A wrong size, a hole in the middle, and a surprise at the touch stay unexplained.
    assert edge_updates(1, {99: 5}, {99: 6}, 2) == ([], 1)
    assert edge_updates(1, {99: 5, 98: 1, 97: 1}, {99: 5, 97: 1}, 2) == ([], 1)
    assert edge_updates(1, {98: 5}, {99: 1, 98: 5}, 2) == ([], 1)


def test_write_window_round_trip(tmp_path: Path) -> None:
    m = tmp_path / f"{STEM}message_1.csv"
    m.write_text("1.0,1,1,5,100,1\n2.0,3,1,5,100,1\n3.0,1,2,7,300,-1\n")
    (tmp_path / f"{STEM}orderbook_1.csv").write_text("400,9,100,5\n400,9,50,3\n300,7,50,3\n")
    r = write_window(m)
    assert (r["updates"], r["unexplained"]) == (2, 0)
    assert read_window(m) == [(1, 50, 3), (-1, 400, 0)]


def test_generated_feed_has_no_unexplained_differences(feed: list[str], tmp_path: Path) -> None:
    src = Path(feed[0])
    for kind in ("message", "orderbook"):
        name = src.name.replace("_message_", f"_{kind}_")
        (tmp_path / name).write_bytes((src.parent / name).read_bytes())
    assert write_window(tmp_path / src.name)["unexplained"] == 0
