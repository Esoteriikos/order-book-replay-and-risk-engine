"""The C++ engine and the pandas reference must agree on every value."""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

import numpy as np
import pytest

from obr.baseline import run
from obr.cli import read_checkpoints
from obr.lobster import RECORD_DTYPE, read_records
from obr.synth import SynthConfig, generate

FIELDS = [n for n in RECORD_DTYPE.names if n != "latency_ns"]


def run_cpp(engine: Path, feed: list[str], out: Path, *extra: str) -> dict:
    cmd = [str(engine), "--out", str(out), "--checkpoint-every", "500", *extra]
    for p in feed:
        cmd += ["--input", p]
    r = subprocess.run(cmd, capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    return json.loads((out / "summary.json").read_text())


@pytest.fixture(scope="module")
def cpp(engine: Path, feed: list[str], tmp_path_factory: pytest.TempPathFactory) -> Path:
    out = tmp_path_factory.mktemp("cpp")
    s = run_cpp(engine, feed, out, "--verify")
    assert s["verify_rows"] > 0
    assert s["verify_mismatches"] == 0
    assert s["clamps"] == s["out_of_range"] == 0
    return out


def test_python_reference_matches_engine_exactly(
    cpp: Path, feed: list[str], tmp_path: Path
) -> None:
    run(feed, tmp_path, checkpoint_every=500)
    want = read_checkpoints(tmp_path / "checkpoints.csv")
    assert read_checkpoints(cpp / "checkpoints.csv") == want
    assert len(want) >= 20
    for name in ("SYN0", "SYN1"):
        a = read_records(cpp / f"{name}.risk.bin")
        b = read_records(tmp_path / f"{name}.risk.bin")
        assert len(a) == len(b) > 0
        for f in FIELDS:
            np.testing.assert_array_equal(a[f], b[f], err_msg=f)
        assert np.abs(a["var"]).max() > 0


@pytest.mark.parametrize("threads", ["1", "2"])
def test_engine_output_does_not_depend_on_threads(
    engine: Path, cpp: Path, feed: list[str], tmp_path: Path, threads: str
) -> None:
    run_cpp(engine, feed, tmp_path, "--threads", threads)
    assert (tmp_path / "checkpoints.csv").read_bytes() == (cpp / "checkpoints.csv").read_bytes()


def test_snapshot_matches_orderbook_file(engine: Path, feed: list[str], tmp_path: Path) -> None:
    # Without fills, sequence numbers are orderbook row numbers.
    src = Path(feed[0])
    for kind in ("message", "orderbook"):
        name = src.name.replace("_message_", f"_{kind}_")
        (tmp_path / name).write_bytes((src.parent / name).read_bytes())
    run_cpp(engine, [str(tmp_path / src.name)], tmp_path / "out", "--snapshot-at", "777")
    rows = (tmp_path / "out" / "snapshots.csv").read_text().splitlines()[1:]
    book = (tmp_path / src.name.replace("_message_", "_orderbook_")).read_text().splitlines()
    want = [int(x) for x in book[777].split(",")]
    for r in rows:
        f = r.split(",")
        side, level, price, size = (int(x) for x in f[5:])
        base = 4 * (level - 1) + (2 if side > 0 else 0)
        assert [price, size] == want[base : base + 2]
    assert len(rows) > 2


def test_engine_reports_bad_input(engine: Path, tmp_path: Path) -> None:
    bad = tmp_path / "X_message_1.csv"
    bad.write_text("34200.1,1,1\n")
    r = subprocess.run([str(engine), "--input", str(bad)], capture_output=True, text=True)
    assert r.returncode == 1
    assert "expected 6 columns" in r.stderr


@pytest.fixture(scope="module")
def id_only(tmp_path_factory: pytest.TempPathFactory) -> list[str]:
    """The `feed` fixture's instruments with price and direction left out of cancels."""
    out = tmp_path_factory.mktemp("id_only")
    cfg = SynthConfig(instruments=2, messages=5_000, seed=3, fills=100, id_only=True)
    return [r["message_path"] for r in generate(cfg, out)]


def test_id_only_feed_gives_the_same_book(
    engine: Path, cpp: Path, id_only: list[str], tmp_path: Path
) -> None:
    assert ",,\n" in Path(id_only[0]).read_text()
    s = run_cpp(engine, id_only, tmp_path / "cpp", "--verify")
    assert s["verify_mismatches"] == 0
    for p in s["partitions"]:
        assert p["tracked"]
        assert p["unknown_ids"] == p["duplicate_ids"] == p["id_mismatches"] == 0
        assert p["resting_orders"] > 0
    want = read_checkpoints(cpp / "checkpoints.csv")
    assert read_checkpoints(tmp_path / "cpp" / "checkpoints.csv") == want
    run(id_only, tmp_path / "py", checkpoint_every=500)
    assert read_checkpoints(tmp_path / "py" / "checkpoints.csv") == want


def test_tracking_a_full_feed_changes_nothing(
    engine: Path, cpp: Path, feed: list[str], tmp_path: Path
) -> None:
    s = run_cpp(engine, feed, tmp_path, "--track-orders")
    assert all(p["id_mismatches"] == p["unknown_ids"] == 0 for p in s["partitions"])
    assert (tmp_path / "checkpoints.csv").read_bytes() == (cpp / "checkpoints.csv").read_bytes()
