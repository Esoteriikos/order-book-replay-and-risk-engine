"""`obr` command line: data, replay, baseline, compare, measure, stream, demo."""

from __future__ import annotations

import argparse
import csv
import json
import sys
from pathlib import Path

from obr.build import build, run_engine


def _add_inputs(p: argparse.ArgumentParser) -> None:
    p.add_argument("inputs", nargs="*", help="LOBSTER message files (*_message_N.csv)")
    p.add_argument("--data", default=None, help="directory: use every *_message_*.csv in it")


def _resolve_inputs(args: argparse.Namespace) -> list[str]:
    paths = [str(Path(p)) for p in args.inputs]
    if args.data:
        paths += sorted(str(p) for p in Path(args.data).glob("*_message_*.csv"))
    if not paths:
        sys.exit("no input files: pass message files or --data DIR (run `obr synth` first)")
    return paths


def cmd_synth(args: argparse.Namespace) -> int:
    from obr.synth import SynthConfig, generate

    cfg = SynthConfig(
        instruments=args.instruments,
        messages=args.messages,
        seed=args.seed,
        levels=args.levels,
        fills=args.fills,
        id_only=args.id_only,
    )
    res = generate(cfg, args.out)
    for r in res:
        print(f"{r['name']}: {r['messages']} messages, {r['fills']} fills -> {r['message_path']}")
    return 0


def cmd_fills(args: argparse.Namespace) -> int:
    from obr.synth import sample_fills

    for p in _resolve_inputs(args):
        out, n = sample_fills(p, args.fraction, args.seed)
        print(f"{n} fills -> {out}")
    return 0


def cmd_fetch(args: argparse.Namespace) -> int:
    from obr.fetch import fetch

    messages = []
    for t in args.tickers:
        r = fetch(t, args.out)
        messages += [f for f in r["files"] if "_message_" in f]
        print(f"{r['ticker']}: {r['url']}\n  sha256 {r['sha256']}")
        for f in r["files"]:
            print(f"  {f}")
    return _prepare(messages)


def _prepare(paths: list[str]) -> int:
    from concurrent.futures import ProcessPoolExecutor

    from obr.window import write_window

    with ProcessPoolExecutor(max_workers=min(len(paths), 4)) as pool:
        for r in pool.map(write_window, paths):
            print(
                f"{r['path']}: {r['updates']} edge levels over {r['messages']} messages, "
                f"{r['unexplained']} unexplained differences"
            )
    return 0


def cmd_prepare(args: argparse.Namespace) -> int:
    return _prepare(_resolve_inputs(args))


def cmd_build(args: argparse.Namespace) -> int:
    exe = build(tests=args.tests)
    print(exe)
    return 0


def cmd_replay(args: argparse.Namespace) -> int:
    paths = _resolve_inputs(args)
    eng = [
        "--out",
        args.out,
        "--checkpoint-every",
        str(args.checkpoint_every),
        "--window",
        str(args.window),
        "--z",
        str(args.z),
    ]
    if args.threads:
        eng += ["--threads", str(args.threads)]
    if args.verify:
        eng.append("--verify")
    if args.no_timing:
        eng.append("--no-timing")
    for flag in ("track_orders", "stream", "skip_bad_lines", "resync"):
        if getattr(args, flag):
            eng.append("--" + flag.replace("_", "-"))
    for p in paths:
        eng += ["--input", p]
    r = run_engine(eng)
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    return r.returncode


def cmd_baseline(args: argparse.Namespace) -> int:
    from obr.baseline import run

    paths = _resolve_inputs(args)
    s = run(paths, args.out, args.window, args.z, args.checkpoint_every, not args.no_timing)
    lat = s.get("latency_ns")
    line = (
        f"baseline: {s['messages']} messages, {s['instruments']} instruments: "
        f"parse {s['parse_s']:.3f} s, replay {s['replay_wall_s']:.3f} s, "
        f"{s['messages_per_s']:.0f} msg/s"
    )
    if lat:
        line += f", latency p50 {lat['p50']} ns, p99 {lat['p99']} ns, max {lat['max']} ns"
    print(line)
    return 0


def read_checkpoints(path: Path) -> dict[tuple[str, int], str]:
    out: dict[tuple[str, int], str] = {}
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            out[(row["instrument"], int(row["seq"]))] = row["hash"]
    return out


def cmd_compare(args: argparse.Namespace) -> int:
    a = read_checkpoints(Path(args.a) / "checkpoints.csv")
    b = read_checkpoints(Path(args.b) / "checkpoints.csv")
    keys = sorted(set(a) | set(b))
    bad = 0
    for k in keys:
        ha, hb = a.get(k), b.get(k)
        if ha != hb:
            bad += 1
            print(f"MISMATCH {k[0]} seq {k[1]}: {ha} vs {hb}")
    print(f"{len(keys)} checkpoints, {bad} mismatches")
    return 1 if bad else 0


def cmd_stream(args: argparse.Namespace) -> int:
    import asyncio

    from obr.stream import serve

    paths = _resolve_inputs(args)
    asyncio.run(serve(paths, args.log, args.host, args.port, args.rate, args.levels))
    return 0


def cmd_demo(args: argparse.Namespace) -> int:
    """Generate a feed, build if needed, replay, print p50/p99."""
    from obr.synth import SynthConfig, generate

    data = Path(args.data)
    if not list(data.glob("*_message_*.csv")) or args.regen:
        print(f"generating {args.instruments} x {args.messages} messages into {data}")
        generate(
            SynthConfig(instruments=args.instruments, messages=args.messages, seed=args.seed), data
        )
    paths = sorted(str(p) for p in data.glob("*_message_*.csv"))
    out = Path(args.out)
    inputs = [a for p in paths for a in ("--input", p)]
    # Verify first, then time: reading the orderbook file would disturb the caches.
    check = run_engine(["--no-timing", "--verify", *inputs])
    sys.stdout.write(check.stdout)
    sys.stderr.write(check.stderr)
    if check.returncode:
        return check.returncode
    r = run_engine(["--out", str(out), *inputs])
    sys.stdout.write(r.stdout)
    sys.stderr.write(r.stderr)
    if r.returncode:
        return r.returncode
    summary = json.loads((out / "summary.json").read_text())
    lat = summary["latency_ns"]
    print()
    print(
        f"engine: {summary['messages']} messages on {summary['instruments']} instruments, "
        f"{summary['threads']} threads, {summary['messages_per_s']:.0f} msg/s"
    )
    print(
        f"per-message latency: p50 {lat['p50']} ns, p99 {lat['p99']} ns, "
        f"p99.9 {lat['p999']} ns, max {lat['max']} ns"
    )
    print(f"risk log: {out}")
    return r.returncode


def cmd_measure(args: argparse.Namespace) -> int:
    from obr.measure import measure, table

    report = measure(_resolve_inputs(args), args.source, args.engine_runs, args.baseline_runs)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(report, indent=2) + "\n", newline="\n")
    print(table(report))
    print(f"wrote {out}")
    return 0


def cmd_disturb(args: argparse.Namespace) -> int:
    from obr.disturb import Damage, disturb, report

    damage = Damage(args.drop, args.burst, args.repeat, args.late, args.garble, args.seed)
    if args.report:
        r = report(_resolve_inputs(args), args.source, damage)
        Path(args.report).parent.mkdir(parents=True, exist_ok=True)
        Path(args.report).write_text(json.dumps(r, indent=2) + "\n", newline="\n")
        print(json.dumps(r["instruments"], indent=2))
        return 0
    if not args.out:
        sys.exit("give --out DIR for the damaged feed, or --report FILE to replay it")
    for p in _resolve_inputs(args):
        r = disturb(p, args.out, damage)
        print(
            f"{r['path']}: {r['messages']} messages, {r['dropped']} dropped, "
            f"{r['repeated']} repeated, {r['garbled']} garbled"
        )
    return 0


def cmd_load(args: argparse.Namespace) -> int:
    from obr.load import load, table

    report = load(args.lengths, args.widths, args.wide_length, args.threads)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(report, indent=2) + "\n", newline="\n")
    print(table(report))
    print(f"wrote {out}")
    return 0


def cmd_layouts(args: argparse.Namespace) -> int:
    from obr.layouts import compare, table

    report = compare(_resolve_inputs(args), args.source, args.repeats)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(report, indent=2) + "\n", newline="\n")
    print(table(report))
    print(f"wrote {out}")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="obr", description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("synth", help="write a seeded feed in the LOBSTER layout")
    p.add_argument("--out", default="data/synth")
    p.add_argument("--instruments", type=int, default=4)
    p.add_argument("--messages", type=int, default=200_000)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--levels", type=int, default=10)
    p.add_argument("--fills", type=int, default=200)
    p.add_argument("--id-only", action="store_true", help="cancels name only the order")
    p.set_defaults(fn=cmd_synth)

    p = sub.add_parser("fetch", help="download LOBSTER's public sample files")
    p.add_argument("tickers", nargs="+", choices=["AAPL", "AMZN", "GOOG", "INTC", "MSFT"])
    p.add_argument("--out", default="data/lobster")
    p.set_defaults(fn=cmd_fetch)

    p = sub.add_parser("prepare", help="find levels crossing a level-N feed's visible depth")
    _add_inputs(p)
    p.set_defaults(fn=cmd_prepare)

    p = sub.add_parser("fills", help="mark a sample of the feed's executions as own fills")
    _add_inputs(p)
    p.add_argument("--fraction", type=float, default=0.02)
    p.add_argument("--seed", type=int, default=1)
    p.set_defaults(fn=cmd_fills)

    p = sub.add_parser("build", help="build the C++ engine with CMake")
    p.add_argument("--tests", action="store_true")
    p.set_defaults(fn=cmd_build)

    for name, fn, helptext in (
        ("replay", cmd_replay, "run the C++ engine"),
        ("baseline", cmd_baseline, "run the pandas baseline"),
    ):
        p = sub.add_parser(name, help=helptext)
        _add_inputs(p)
        p.add_argument("--out", required=True)
        p.add_argument("--checkpoint-every", type=int, default=10_000)
        p.add_argument("--window", type=int, default=1000)
        p.add_argument("--z", type=float, default=2.326)
        p.add_argument("--no-timing", action="store_true")
        if name == "replay":
            p.add_argument("--threads", type=int, default=0)
            p.add_argument("--verify", action="store_true")
            p.add_argument("--track-orders", action="store_true", help="keep every order by id")
            p.add_argument("--stream", action="store_true", help="read in bounded memory")
            p.add_argument("--skip-bad-lines", action="store_true")
            p.add_argument("--resync", action="store_true", help="reload the book after a gap")
        p.set_defaults(fn=fn)

    p = sub.add_parser("compare", help="compare checkpoints.csv of two runs")
    p.add_argument("a")
    p.add_argument("b")
    p.set_defaults(fn=cmd_compare)

    p = sub.add_parser("stream", help="serve a risk log over WebSocket for the view")
    _add_inputs(p)
    p.add_argument("--log", required=True, help="directory with <name>.risk.bin")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8791)
    p.add_argument("--rate", type=float, default=50.0, help="updates per second (0 = unpaced)")
    p.add_argument("--levels", type=int, default=10)
    p.set_defaults(fn=cmd_stream)

    p = sub.add_parser("demo", help="generate a feed, build, replay, print p50/p99")
    p.add_argument("--data", default="data/synth")
    p.add_argument("--out", default="results/raw/demo")
    p.add_argument("--instruments", type=int, default=4)
    p.add_argument("--messages", type=int, default=50_000)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--regen", action="store_true")
    p.set_defaults(fn=cmd_demo)

    p = sub.add_parser("measure", help="time the engine against the baseline")
    _add_inputs(p)
    p.add_argument("--out", required=True, help="JSON report")
    p.add_argument("--source", required=True, help="where the data comes from, for the report")
    p.add_argument("--engine-runs", type=int, default=9)
    p.add_argument("--baseline-runs", type=int, default=3)
    p.set_defaults(fn=cmd_measure)

    p = sub.add_parser("disturb", help="lose, repeat, delay and garble messages of a feed")
    _add_inputs(p)
    p.add_argument("--out", help="directory for the damaged feed")
    p.add_argument("--report", help="replay the damaged feed and write this JSON report")
    p.add_argument("--source", default="", help="where the data comes from, for the report")
    p.add_argument("--drop", type=float, default=0.0, help="share of messages lost")
    p.add_argument("--burst", type=int, default=1, help="messages lost together")
    p.add_argument("--repeat", type=float, default=0.0, help="share sent twice")
    p.add_argument("--late", type=int, default=0, help="arrive up to this many places late")
    p.add_argument("--garble", type=float, default=0.0, help="share made unreadable")
    p.add_argument("--seed", type=int, default=1)
    p.set_defaults(fn=cmd_disturb)

    p = sub.add_parser("load", help="replay long and wide feeds and record peak memory")
    p.add_argument("--out", required=True, help="JSON report")
    p.add_argument("--lengths", type=int, nargs="+", default=[1_000_000, 4_000_000, 16_000_000])
    p.add_argument("--widths", type=int, nargs="+", default=[1, 8, 64])
    p.add_argument("--wide-length", type=int, default=250_000, help="messages per instrument")
    p.add_argument("--threads", type=int, default=4)
    p.set_defaults(fn=cmd_load)

    p = sub.add_parser("layouts", help="compare book layouts and order tables")
    _add_inputs(p)
    p.add_argument("--out", required=True, help="JSON report")
    p.add_argument("--source", required=True, help="where the data comes from, for the report")
    p.add_argument("--repeats", type=int, default=21)
    p.set_defaults(fn=cmd_layouts)

    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
