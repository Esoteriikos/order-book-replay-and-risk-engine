"""Compare book layouts and order tables on the same messages.

Times come from `obr-layouts`. Instruction and cache-miss counts come from
running it under cachegrind: a run of one pass is subtracted from a run of
several, so loading the files cancels out and only the replay is left.
"""

from __future__ import annotations

import json
import re
import shutil
import subprocess
from pathlib import Path

from obr.build import binary_path, ensure_binary
from obr.measure import system_info

THIN_MESSAGES = 50_000
CACHES = ["--I1=32768,8,64", "--D1=32768,8,64", "--LL=8388608,16,64"]


def _tool() -> Path:
    ensure_binary()
    exe = binary_path()
    return exe.with_name(exe.name.replace("replay", "layouts"))


def _run(args: list[str]) -> dict:
    r = subprocess.run([str(_tool()), *args], capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(r.stderr)
    return json.loads(r.stdout)


def parse_cachegrind(text: str) -> dict[str, int]:
    """Instructions, first-level data misses and last-level data misses."""
    out = {}
    for key, label in (
        ("instructions", r"I\s+refs:"),
        ("d1_misses", r"D1\s+misses:"),
        ("ll_misses", r"LLd misses:"),
    ):
        m = re.search(label + r"\s+([\d,]+)", text)
        if not m:
            raise ValueError(f"no {key} in cachegrind output")
        out[key] = int(m.group(1).replace(",", ""))
    return out


def _count(args: list[str], name: str, repeats: int) -> dict[str, int]:
    cmd = ["valgrind", "--tool=cachegrind", "--cache-sim=yes", *CACHES]
    cmd += ["--cachegrind-out-file=/dev/null", str(_tool()), *args, "--only", name]
    cmd += ["--no-timing", "--repeats", str(repeats)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(r.stderr)
    return parse_cachegrind(r.stderr)


def add_counts(report: dict, args: list[str], passes: int) -> None:
    for layout in report["layouts"]:
        one = _count(args, layout["name"], 1)
        many = _count(args, layout["name"], 1 + passes)
        n = passes * report["messages"]
        for k in one:
            layout[f"{k}_per_message"] = round((many[k] - one[k]) / n, 3)


def compare(paths: list[str], source: str, repeats: int, passes: int = 4) -> dict:
    files = [a for p in paths for a in ("--input", p)]
    workloads = {
        "book": (source, files),
        "book, thin": (
            f"Generated in obr-layouts: {THIN_MESSAGES:,} messages, zero to four levels a side, "
            "up to 20,000 ticks apart",
            ["--thin", str(THIN_MESSAGES)],
        ),
        "orders": (source, [*files, "--what", "orders"]),
    }
    out: dict = {"workloads": {}, "system": system_info()}
    for name, (data, args) in workloads.items():
        report = _run([*args, "--repeats", str(repeats)])
        if shutil.which("valgrind"):
            add_counts(report, args, passes)
        out["workloads"][name] = {"source": data, **report}
    return out


def table(report: dict) -> str:
    lines = []
    for name, w in report["workloads"].items():
        lines.append(f"{name}: {w['messages']:,} messages")
        for x in w["layouts"]:
            line = f"  {x['name']:24} {x['ns_per_message']:>9.1f} ns/msg  p99 {x['p99_ns']:>6} ns"
            if "d1_misses_per_message" in x:
                line += (
                    f"  {x['instructions_per_message']:>8.0f} instructions"
                    f"  {x['d1_misses_per_message']:>7.2f} D1 misses"
                )
            lines.append(line)
    return "\n".join(lines)
