"""Damage a clean feed the way a network does, with sequence numbers added.

The orderbook, window and fills files are copied unchanged, so a replay of the
damaged feed can be checked against the true book.
"""

from __future__ import annotations

import random
import shutil
from dataclasses import dataclass
from pathlib import Path

from obr.lobster import sibling_path


@dataclass
class Damage:
    drop: float = 0.0  # share of messages lost
    burst: int = 1  # messages lost together
    repeat: float = 0.0  # share sent twice
    late: int = 0  # messages arrive up to this many places late
    garble: float = 0.0  # share replaced by unreadable bytes
    seed: int = 1


def disturb(message_path: str | Path, out_dir: str | Path, d: Damage) -> dict:
    src, out = Path(message_path), Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    for kind in ("orderbook", "window", "fills"):
        p = sibling_path(src, kind)
        if p.exists():
            shutil.copyfile(p, out / p.name)
    rng = random.Random(d.seed)
    lines = src.read_text().splitlines()
    arrivals: list[tuple[int, str]] = []
    counts = {"dropped": 0, "repeated": 0, "garbled": 0}
    skip = 0
    for i, line in enumerate(lines):
        # Message 0 is part of the opening snapshot.
        if i and skip == 0 and rng.random() < d.drop / d.burst:
            skip = d.burst
        if skip:
            skip -= 1
            counts["dropped"] += 1
            continue
        text = f"{line},{i}"
        if i and rng.random() < d.garble:
            text = "".join(chr(rng.randrange(33, 48)) for _ in text)
            counts["garbled"] += 1
        arrivals.append((i + rng.randint(0, d.late), text))
        if rng.random() < d.repeat:
            arrivals.append((i + rng.randint(0, d.late), text))
            counts["repeated"] += 1
    arrivals.sort(key=lambda a: a[0])  # stable
    (out / src.name).write_text("\n".join(t for _, t in arrivals) + "\n", newline="\n")
    return {"path": str(out / src.name), "messages": len(lines), **counts}
