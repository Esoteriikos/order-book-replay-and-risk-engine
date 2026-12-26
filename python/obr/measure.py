"""Time the engine against the pandas baseline on the same files.

Each run is a fresh process, so start-up, parsing and memory are included.
After a warm-up round the configurations take turns. The median run by
throughput is reported with the range, because other work on the machine shows
up in both.
"""

from __future__ import annotations

import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from obr.build import ROOT, compiler, ensure_binary


def peak_memory_mb() -> float:
    """Peak resident memory of this process."""
    if platform.system() == "Windows":
        return _peak_windows(-1)
    import resource

    return resource.getrusage(resource.RUSAGE_SELF).ru_maxrss / 1024


def _peak_windows(handle: int) -> float:
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
            (n, ctypes.c_size_t) for n in ("peak", "ws", "a", "b", "c", "d", "e", "f")
        ]

    c = Counters(cb=ctypes.sizeof(Counters))
    fn = ctypes.WinDLL("kernel32").K32GetProcessMemoryInfo
    fn.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
    if not fn(handle, ctypes.byref(c), c.cb):
        raise ctypes.WinError()
    return c.peak / 2**20


def run_engine(paths: list[str], *extra: str) -> dict:
    with tempfile.TemporaryDirectory() as out:
        cmd = [str(ensure_binary()), "--out", out, "--quiet", *extra]
        for p in paths:
            cmd += ["--input", p]
        t0 = time.perf_counter()
        proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL)
        if platform.system() == "Windows":
            code = proc.wait()
            peak = _peak_windows(int(proc._handle))  # type: ignore[attr-defined]
        else:
            _, status, usage = os.wait4(proc.pid, 0)
            code = proc.returncode = os.waitstatus_to_exitcode(status)
            peak = usage.ru_maxrss / 1024
        total = time.perf_counter() - t0
        if code:
            raise RuntimeError(f"engine exited with {code}")
        summary = json.loads((Path(out) / "summary.json").read_text())
        hashes = (Path(out) / "checkpoints.csv").read_text()
    return _row(summary, total, peak) | {"hashes": hashes, "partitions": summary["partitions"]}


def run_baseline(paths: list[str], *extra: str) -> dict:
    with tempfile.TemporaryDirectory() as out:
        t0 = time.perf_counter()
        cmd = [sys.executable, "-m", "obr.cli", "baseline", "--out", out, *extra, *paths]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
        total = time.perf_counter() - t0
        summary = json.loads((Path(out) / "summary.json").read_text())
        hashes = (Path(out) / "checkpoints.csv").read_text()
    return _row(summary, total, summary["peak_memory_mb"]) | {"hashes": hashes}


def _row(summary: dict, total_s: float, peak_mb: float) -> dict:
    lat = summary.get("latency_ns")
    return {
        "messages": summary["messages"],
        "threads": summary["threads"],
        "messages_per_s": round(summary["messages_per_s"]),
        "latency_ns": {k: lat[k] for k in ("p50", "p99", "p999", "max")}
        if lat and lat["count"]
        else None,
        "timer_overhead_ns": summary.get("timer_overhead_ns"),
        "parse_s": round(summary["parse_s"], 4),
        "replay_s": round(summary["replay_wall_s"], 4),
        "process_s": round(total_s, 4),
        "peak_memory_mb": round(peak_mb, 1),
    }


def pick_median(runs: list[dict]) -> dict:
    """The median run by throughput, with the range of the headline numbers."""
    ordered = sorted(runs, key=lambda r: r["messages_per_s"])
    mid = dict(ordered[(len(ordered) - 1) // 2])
    mid["runs"] = len(runs)
    mid["messages_per_s_range"] = [ordered[0]["messages_per_s"], ordered[-1]["messages_per_s"]]
    if mid["latency_ns"]:
        p99 = [r["latency_ns"]["p99"] for r in runs]
        mid["p99_ns_range"] = [min(p99), max(p99)]
    mid["process_s_median"] = round(statistics.median(r["process_s"] for r in runs), 4)
    return mid


def measure(paths: list[str], source: str, engine_runs: int = 9, baseline_runs: int = 3) -> dict:
    configs = {
        "baseline": (run_baseline, [], baseline_runs),
        "engine, 1 thread": (run_engine, ["--threads", "1"], engine_runs),
    }
    if len(paths) > 1:
        name = f"engine, {len(paths)} threads"
        configs[name] = (run_engine, ["--threads", str(len(paths))], engine_runs)
    configs["engine, 1 thread, timer off"] = (
        run_engine,
        ["--threads", "1", "--no-timing"],
        engine_runs,
    )
    runs: dict[str, list[dict]] = {name: [] for name in configs}
    hashes = set()
    # One unrecorded round first, so no configuration pays for cold files and
    # imports. Then take turns, so a change in machine load hits all of them.
    for i in range(-1, max(engine_runs, baseline_runs)):
        for name, (fn, extra, n) in configs.items():
            if i < n:
                run = fn(paths, *extra)
                hashes.add(run.pop("hashes"))
                run.pop("partitions", None)
                if i >= 0:
                    runs[name].append(run)
    results = {name: pick_median(rs) for name, rs in runs.items()}
    if len(hashes) != 1:
        raise RuntimeError("runs disagree on checkpoint hashes")
    return {
        "source": source,
        "files": [Path(p).name for p in paths],
        "input_mb": round(sum(Path(p).stat().st_size for p in paths) / 2**20, 1),
        "same_hashes_in_every_run": True,
        "results": results,
        "system": system_info(),
    }


def system_info() -> dict:
    info = {
        "platform": platform.platform(),
        "python": platform.python_version(),
        "compiler": compiler(),
        "cpu": platform.processor(),
    }
    if platform.system() == "Windows":
        query = (
            "$c = Get-CimInstance Win32_Processor; $c.Name; $c.LoadPercentage;"
            "(Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory"
        )
        cmd = ["powershell", "-NoProfile", "-Command", query]
        lines = subprocess.run(cmd, capture_output=True, text=True).stdout.split("\n")
        info["cpu"] = lines[0].strip()
        info["cpu_load_percent_after"] = int(lines[1] or 0)
        info["free_memory_mb_after"] = int(lines[2]) // 1024
    elif Path("/proc/cpuinfo").exists():
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.startswith("model name"):
                info["cpu"] = line.split(":", 1)[1].strip()
                break
        info["load_average_after"] = os.getloadavg()[0]
    git = subprocess.run(
        ["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True, text=True
    )
    info["commit"] = git.stdout.strip()
    return info


def table(report: dict) -> str:
    lines = [
        f"{'':30} {'msg/s':>11} {'p50 ns':>8} {'p99 ns':>8} {'process s':>10} {'peak MB':>8}",
    ]
    for name, r in report["results"].items():
        lat = r["latency_ns"] or {"p50": "", "p99": ""}
        lines.append(
            f"{name:30} {r['messages_per_s']:>11,} {lat['p50']:>8} {lat['p99']:>8} "
            f"{r['process_s_median']:>10.3f} {r['peak_memory_mb']:>8.1f}"
        )
    return "\n".join(lines)
