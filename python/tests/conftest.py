from __future__ import annotations

from pathlib import Path

import pytest

from obr.build import binary_path
from obr.synth import SynthConfig, generate


@pytest.fixture(scope="session")
def feed(tmp_path_factory: pytest.TempPathFactory) -> list[str]:
    """Two small seeded instruments; returns their message paths."""
    out = tmp_path_factory.mktemp("feed")
    res = generate(SynthConfig(instruments=2, messages=5_000, seed=3, fills=100), out)
    return [r["message_path"] for r in res]


@pytest.fixture(scope="session")
def engine() -> Path:
    exe = binary_path()
    if not exe.exists():
        pytest.skip("engine not built: run `uv run obr build`")
    return exe
