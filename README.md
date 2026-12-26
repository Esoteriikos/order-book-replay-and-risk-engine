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
engine: 200796 messages on 4 instruments, 4 threads, 8523510 msg/s
per-message latency: p50 123 ns, p99 207 ns, p99.9 351 ns, max 193716 ns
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
| pandas baseline | 159,765 | 5.4 µs | 8.0 µs | 204 MB |
| engine, 1 thread | 7,775,073 | 71 ns | 91 ns | 25 MB |
| engine, 2 threads | 12,031,325 | 71 ns | 91 ns | 30 MB |

One engine thread handles 49 times as many messages per second as the baseline on this data, and its p99 is 88 times lower. Both replay the same files, write the same log and end with the same checkpoint hashes in every run.

- **Baseline:** pandas loads the files, then a Python loop keeps each side in a dict and computes the same risk (`python/obr/baseline.py`).
- **Latency** covers the book update, risk and the log record for one message. **Throughput** covers the whole replay, including writing the log.
- **Hardware:** GitHub-hosted runner, AMD EPYC 9V74, Ubuntu 24.04, GCC 13.3.0, Python 3.12.3, commit `deb8736`. Medians of 9 engine runs and 3 baseline runs.

On the same runner:

- **Damaged feeds:** with messages lost, garbled, repeated and up to 300 places late, the engine reported exactly the 529 messages that were missing from AMZN and GOOG. After reloading from the snapshot file at each gap, all ten levels matched in every one of the 417,394 rows compared.
- **Long feeds:** 16,042,779 generated messages, a 618 MB file, replay inside a container limited to 32 MB, risk log included.
- **Wide feeds:** 64 generated instruments replay on 4 threads at 3.3 million messages per second, with order tracking on.

To reproduce, after the fetch and fills commands above:

```
uv run obr measure --data data/lobster --out out/lobster.json --source "LOBSTER samples"
uv run obr layouts --data data/lobster --out out/layouts.json --source "LOBSTER samples"
uv run obr disturb --data data/lobster --report out/damage.json --drop 0.001 --burst 5 --repeat 0.01 --late 300 --garble 0.0005
uv run obr load --out out/load.json
scripts/ceiling.sh 16000000 out/ceiling.json 32 64
```

The reports are in [`results/`](results). The [write-up](docs/writeup.md) covers the method, the design and every table.

## Design

**The book is a flat array.** Each side is an array of sizes indexed by price tick. When the best level empties, a two-level bitmap finds the next one in a handful of instructions, however far away it is. On AMZN and GOOG it takes 13 ns per message where `std::map` takes 43 ns.

**Orders are followed by id when the feed needs it.** Some feeds name only the order in a cancel or execution. The engine keeps resting orders in one flat hash table that deletes without leaving gaps to search past. An id-only feed ends with the same book, hash for hash, as the full one.

**The visible window is handled exactly.** A level-10 feed only reports events inside the ten visible levels: when one empties, the eleventh appears without a message. `obr prepare`, which `obr fetch` runs for you, records the levels that cross the edge of the view, and the engine applies each one right after the message that caused it. On AMZN and GOOG all ten levels match LOBSTER's own orderbook file after each of 417,662 messages.

**Missing data is never silent.** Feeds with sequence numbers are put back in order. Each run of missing messages becomes one event in the log, and records after it are flagged until the book is reloaded.

**Replay is deterministic.** Each instrument is one partition, replayed in order on one thread, and results are collected in input order. The book is hashed every 10,000 messages. Hashes and risk logs are byte-identical for any thread count, apart from the latency field, and risk values equal the Python baseline bit for bit.

**Choices rejected:**

- `std::map` for price levels: 3.2 times the time per message on AMZN and GOOG.
- `std::unordered_map` for orders: 1.9 times the time of the flat table on the same data.
- Serving the WebSocket from the engine. The stream reads the engine's log, which keeps sockets out of the timed loop.

[`docs/writeup.md`](docs/writeup.md) explains the design in full, and [`docs/record.md`](docs/record.md) describes the log format.

## Licence

The code is under the licence in [`LICENSE`](LICENSE). Market data is not included: `obr fetch` downloads LOBSTER's public sample files from lobsterdata.com, which publishes no licence for them, so please do not redistribute them.

## Resume names

Desk Risk Workbench, Market Data Research Engine
