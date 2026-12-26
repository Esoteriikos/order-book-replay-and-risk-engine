# order-book-replay-and-risk-engine

A C++20 engine that rebuilds a limit order book from a public message feed and recomputes risk after every message. It answers one question: how fast can that be done, and what is the p99 per message?

![Risk view replaying a feed: book depth, position, VaR and per-event latency](docs/view.jpg)

## Quickstart

Needs CMake 3.25+, Ninja, a C++20 compiler and [uv](https://docs.astral.sh/uv/).

```
uv run obr demo
```

This generates a feed for four instruments, builds the engine, checks ten levels of depth after every message, then replays with timing:

```
verify: 199996 rows, 0 mismatches
engine: 200796 messages on 4 instruments, 4 threads, 1516452 msg/s
per-message latency: p50 151 ns, p99 215 ns, p99.9 1727 ns, max 10105003 ns
```

On Windows, install GCC through [MSYS2](https://www.msys2.org/) and the command finds it:

```
pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja
```

### Replay NASDAQ data

```
uv run obr fetch AMZN GOOG              # LOBSTER's public samples, into data/lobster
uv run obr fills --data data/lobster    # mark 2% of executions as our own fills
uv run obr replay --data data/lobster --out results/raw/lobster --verify
```

### Watch it

```
uv run obr stream --data data/lobster --log results/raw/lobster
npm --prefix web ci && npm --prefix web run dev
```

Then open http://localhost:5173.

### Tests

```
uv run obr build --tests && ctest --test-dir build
uv run pytest
npm --prefix web test
docker build -t obr .                   # C++ build and tests on Ubuntu 24.04
```

## Results

AMZN and GOOG for one trading day, 418,029 events: LOBSTER's level-10 samples for 2012-06-21, with a seeded 2% of visible executions taken as own fills.

| | Messages/s | p50 | p99 | Peak memory |
|---|---|---|---|---|
| pandas baseline | 20,264 | 19.5 µs | 157.9 µs | 165 MB |
| engine, 1 thread | 927,932 | 143 ns | 287 ns | 25 MB |
| engine, 2 threads | 1,513,205 | 167 ns | 271 ns | 30 MB |

One engine thread handles 46 times as many messages per second as the baseline on this data, with a median latency 136 times lower. Both replay the same files, write the same log and end with the same checkpoint hashes in every run.

- **Baseline:** pandas loads the files, then a Python loop keeps each side in a dict and computes the same risk (`python/obr/baseline.py`).
- **Latency** covers the book update, risk and the log record for one message. **Throughput** covers the whole replay, including writing the log to disk.
- **Hardware:** Intel Core Ultra 7 155U, Windows 11, GCC 15.2.0, Python 3.12.11, commit `090d84c`. Each row is the median of 15 engine runs or 5 baseline runs, taken while other programs kept the CPU at 100%.

Every run, with ranges and machine load, is in [`results/lobster.json`](results/lobster.json). The [write-up](docs/writeup.md) covers the method and the design.

To reproduce, after the fetch and fills commands above:

```
uv run obr measure --data data/lobster --out results/lobster.json --source "LOBSTER samples"
```

## Design

**The book is a flat array.** Each side is an array of sizes indexed by price tick, so the levels around the touch share a few cache lines. When the best level empties, a two-level bitmap finds the next one in a handful of instructions, however far away it is.

**The visible window is handled exactly.** A level-10 feed only reports events inside the ten visible levels: when one empties, the eleventh appears without a message. `obr prepare`, which `obr fetch` runs for you, records the levels that cross the edge of the view, and the engine applies each one right after the message that caused it. On AMZN and GOOG all ten levels match LOBSTER's own orderbook file after each of 417,662 messages.

**Replay is deterministic.** Each instrument is one partition, replayed in file order on one thread, and results are collected in input order. The book is hashed every 10,000 messages. Hashes and risk logs are byte-identical for any thread count, apart from the latency field, and risk values equal the Python baseline bit for bit.

**Choices rejected:**

- `std::map` for price levels, because every lookup walks nodes scattered over the heap.
- Serving the WebSocket from the engine. The stream reads the engine's log, which keeps sockets out of the timed loop.

[`docs/writeup.md`](docs/writeup.md) explains the design in full, and [`docs/record.md`](docs/record.md) describes the log format.

## Licence

The code is under the licence in [`LICENSE`](LICENSE). Market data is not included: `obr fetch` downloads LOBSTER's public sample files from lobsterdata.com, which publishes no licence for them, so please do not redistribute them.

## Resume names

Desk Risk Workbench, Market Data Research Engine
