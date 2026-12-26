from __future__ import annotations

import asyncio
import json
import socket
from pathlib import Path

import pytest
from websockets.asyncio.client import connect

from obr.baseline import run
from obr.lobster import read_records
from obr.stream import load_pair, serve


@pytest.fixture(scope="module")
def log_dir(feed: list[str], tmp_path_factory: pytest.TempPathFactory) -> Path:
    out = tmp_path_factory.mktemp("log")
    run(feed[:1], out)
    return out


def test_stream_sends_the_logged_risk_with_matching_depth(feed: list[str], log_dir: Path) -> None:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]

    async def go() -> list[dict]:
        server = asyncio.create_task(serve(feed[:1], log_dir, port=port, rate=0))
        try:
            for _ in range(100):
                try:
                    ws = await connect(f"ws://127.0.0.1:{port}")
                    break
                except OSError:
                    await asyncio.sleep(0.05)
            async with ws:
                return [json.loads(await ws.recv()) for _ in range(300)]
        finally:
            server.cancel()

    got = asyncio.run(go())
    records = read_records(log_dir / "SYN0.risk.bin")
    for update, rec in zip(got, records, strict=False):
        assert update["seq"] == rec["seq"]
        assert update["position"] == rec["position"]
        assert update["var"] == rec["var"]
        for side, px, size in (("bids", "bid", "bid_sz"), ("asks", "ask", "ask_sz")):
            top = update[side][0] if update[side] else [0, 0]
            assert top == [rec[px], rec[size]]
        assert len(update["bids"]) <= 10
        assert update["sent_ms"] > 0


def test_a_log_from_other_data_is_refused(feed: list[str], log_dir: Path, tmp_path: Path) -> None:
    whole = (log_dir / "SYN0.risk.bin").read_bytes()
    (tmp_path / "SYN0.risk.bin").write_bytes(whole[:640])
    with pytest.raises(ValueError, match="run `obr replay`"):
        load_pair(feed[0], tmp_path)
