from __future__ import annotations

import json
import subprocess
from pathlib import Path

import pytest

from obr.cli import read_checkpoints
from obr.disturb import Damage, disturb, report
from obr.lobster import read_messages
from obr.window import write_window


@pytest.fixture(scope="module")
def prepared(feed: list[str], tmp_path_factory: pytest.TempPathFactory) -> str:
    """One instrument with its window file, so a reloaded top ten stays exact."""
    src = Path(feed[0])
    out = tmp_path_factory.mktemp("prepared")
    for f in src.parent.glob("SYN0_*"):
        (out / f.name).write_bytes(f.read_bytes())
    write_window(out / src.name)
    return str(out / src.name)


def replay(engine: Path, path: str, out: Path, *extra: str) -> dict:
    cmd = [str(engine), "--input", path, "--out", str(out), "--verify", "--no-timing", *extra]
    r = subprocess.run(cmd, capture_output=True, text=True)
    assert r.returncode in (0, 3), r.stderr
    return json.loads((out / "summary.json").read_text())["partitions"][0]


def test_late_and_repeated_messages_change_nothing(
    engine: Path, prepared: str, tmp_path: Path
) -> None:
    d = disturb(prepared, tmp_path / "bad", Damage(repeat=0.05, late=200))
    replay(engine, prepared, tmp_path / "a")
    p = replay(engine, d["path"], tmp_path / "b")
    assert p["reordered"] > 0
    assert p["repeated"] == d["repeated"] > 0
    assert p["lost"] == p["verify_mismatches"] == 0
    want = read_checkpoints(tmp_path / "a" / "checkpoints.csv")
    assert read_checkpoints(tmp_path / "b" / "checkpoints.csv") == want


def test_every_loss_is_found_and_the_book_recovers(
    engine: Path, prepared: str, tmp_path: Path
) -> None:
    damage = Damage(drop=0.01, burst=5, garble=0.002, late=50, repeat=0.01)
    d = disturb(prepared, tmp_path / "bad", damage)
    left = replay(engine, d["path"], tmp_path / "a", "--skip-bad-lines")
    assert left["verify_mismatches"] > 0
    p = replay(engine, d["path"], tmp_path / "b", "--skip-bad-lines", "--resync", "--stream")
    assert p["gaps"] == p["resyncs"] > 0
    assert p["bad_lines"] > 0
    # Losses after the last message to arrive cannot be seen.
    assert 0 <= d["dropped"] + d["garbled"] - p["lost"] <= 10
    assert p["verify_mismatches"] == 0


def test_report_counts_what_was_sent_and_found(engine: Path, prepared: str) -> None:
    r = report([prepared], "generated", Damage(drop=0.01, burst=4, repeat=0.02, late=20))
    one = r["instruments"]["SYN0"]
    assert one["found"]["repeated"] == one["sent"]["repeated"]
    assert one["depth"]["left as is"]["verify_mismatches"] > 0
    assert one["depth"]["reloaded"]["verify_mismatches"] == 0


def test_the_baseline_refuses_a_numbered_feed(prepared: str, tmp_path: Path) -> None:
    d = disturb(prepared, tmp_path, Damage())
    with pytest.raises(ValueError, match="sequence numbers"):
        read_messages(d["path"])


def test_streaming_writes_the_same_log(engine: Path, prepared: str, tmp_path: Path) -> None:
    replay(engine, prepared, tmp_path / "a")
    replay(engine, prepared, tmp_path / "b", "--stream")
    name = "SYN0.risk.bin"
    assert (tmp_path / "a" / name).read_bytes() == (tmp_path / "b" / name).read_bytes()
