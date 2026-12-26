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

| | Messages/s, median run | Range | p50 | p99 | p99 range | Peak memory |
|---|---|---|---|---|---|---|
| pandas baseline, 1 process | 20,264 | 9,422 to 27,602 | 19.5 µs | 157.9 µs | 92.8 µs to 171.3 µs | 165 MB |
| engine, 1 thread | 927,932 | 393,469 to 1,966,184 | 143 ns | 287 ns | 223 ns to 431 ns | 25 MB |
| engine, 2 threads | 1,513,205 | 401,443 to 3,334,227 | 167 ns | 271 ns | 231 ns to 303 ns | 30 MB |

One engine thread handles 46 times as many messages per second as the baseline, and its median message is 136 times faster. The gap at p99 is larger, about 550 times, but part of that is the busy machine: a message that takes longer is more likely to be interrupted. Both replay the same files, write the same log and end with the same checkpoint hashes in every run.

- **Baseline:** pandas loads the files, then a Python loop keeps each side in a dict and computes the same risk (`python/obr/baseline.py`).
- **Latency** covers the book update, risk and the log record for one message. It includes about 33 ns for reading the clock.
- **Throughput** covers the whole replay, including writing the log to disk.
- **Machine:** Intel(R) Core(TM) Ultra 7 155U, Windows 11, GCC 15.2.0, Python 3.12.11, commit `090d84c`. Other programs kept the CPU at 100% during the runs, which is why the throughput ranges are wide. Latency percentiles moved much less.
- **Runs:** 15 for each engine row and 5 for the baseline, taking turns, each in a fresh process.

To reproduce, after the fetch and fills commands above:

```
uv run obr measure --data data/lobster --out results/lobster.json --source "LOBSTER samples"
```

### Where the engine loses

A replay has a fixed cost of about 20 ms for the book arrays, threads and log file. On 1,004 messages from `obr synth` that cost dominates: the engine falls to 50,191 messages/s, 3 times the baseline instead of 46 (`results/small.json`). It also needs a C++ toolchain and a build before the first run, where the baseline needs only Python.

## Design

**The book is a flat array.** Each side is an array of sizes indexed by price tick, so the levels around the touch share a few cache lines. When the best level empties, a two-level bitmap finds the next one. The bitmap started with one level. A side running empty then scanned 2,048 words, about 2 µs, and that alone set the p99 on a feed where it happened often.

**Messages are not enough to rebuild the book.** A level-10 feed only reports events inside the ten visible levels. When a level empties, the eleventh appears without a message, and a level pushed out of view goes stale. Replaying GOOG from messages alone gives the wrong best price after 95% of them. `obr prepare`, which `obr fetch` runs for you, reads LOBSTER's orderbook file and records only the levels that cross the edge of the view. A difference anywhere else counts as an error and is never patched. On AMZN and GOOG there are none, and all ten levels match LOBSTER's file after each of 417,662 messages.

**Replay is deterministic.** Each instrument is one partition, replayed in file order on one thread, and results are collected in input order. The book is hashed every 10,000 messages. Hashes and risk logs are byte-identical for any thread count, apart from the latency field. Fused multiply-add is turned off, so risk values also equal the Python baseline bit for bit.

**Choices rejected:**

- `std::map` for price levels: every lookup walks nodes scattered over the heap.
- A map from order id to order: LOBSTER messages carry price and side, so it would cost memory and add nothing for this feed.
- Serving the WebSocket from the engine: the stream reads the engine's log, which keeps sockets out of the timed loop.

`PLAN.md` has the full design and the decisions made along the way. `docs/record.md` describes the log format.

## Limits

- Each instrument being replayed takes about 5 MB for its arrays and log buffer, however few levels are occupied. A dict stores only the occupied ones.
- The slowest single messages take milliseconds, when the operating system interrupts the thread. Threads are not pinned to cores.
- The feed must carry price and side on every message. Feeds that refer to orders by id alone need an order map first.
- The price window is 131,072 ticks, $1,310 at one cent. Messages outside it, or off the tick grid, are dropped and counted.
- A level-10 feed needs its orderbook file as well, for the levels that cross the edge of the view.
- Depth beyond the visible ten levels is unknown, so it is not in the book.
- VaR is parametric, assumes normal returns, and covers a horizon of one message. It measures how fast risk can be recomputed and is not a desk's risk number.
- LOBSTER publishes no licence for its samples, so they are downloaded and never redistributed here.

## Resume names

Desk Risk Workbench, Market Data Research Engine
