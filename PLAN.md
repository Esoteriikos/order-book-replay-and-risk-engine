# Plan: order-book-replay-and-risk-engine

From the roadmap in `Github_Updates/github-roadmap.md`. Standards in `Github_Updates/projects/STANDARDS.md`.

**Key features:** C++20 order-book replay with deterministic partitions, p99 latency, TypeScript risk view

**Resume names:** Desk Risk Workbench, Market Data Research Engine

## Status

Level 2 of 4, 2026-12-26.

- Level 1: every criterion below is met.
- Level 2: `results/lobster.json` and `results/small.json`, summarised in the
  README. Measured while other work held the CPU at 100%; worth repeating on an
  idle machine, mainly for throughput.
- Next, level 3: the order-id map, and the flat array measured against
  `std::map` and a sorted vector.

## The question

How fast can a limit order book be rebuilt from a public message feed, with
risk recomputed on every update, and what is the p99 per-message latency?
"Rebuilt" means: every add, cancel and execute applied to a price-level book;
"risk" means: position, exposure, mid, spread, top-of-book imbalance and a
rolling parametric VaR, recomputed after every message and written to a log.

## The baseline

A straightforward Python replay: load the message file with pandas, iterate
rows, keep each side of the book in a dict keyed by price, compute the same
risk numbers, write the same checkpoint hashes. It is the version a desk
quant writes in an afternoon, and it is what the C++ engine is compared with
on the same files (level 2).

## The hard problem

Two things are hard, and they pull against each other.

1. A cache-friendly book. The book must stay hot in L1/L2 while hundreds of
   thousands of messages per second hit it. Tree maps (`std::map`) scatter
   levels across the heap and miss the cache on every lookup.
2. Deterministic replay. Instruments replay in parallel, but the output (book
   state, risk values, checkpoint hashes) must be byte-identical run to run and
   independent of thread count, or no result can be reproduced or compared.

## Design

### Data

- Public feed: LOBSTER level-10 sample files (AAPL, AMZN, GOOG, INTC, MSFT on
  2012-06-21) from https://php.lobsterdata.com/info/DataSamples.php, built by
  LOBSTER from NASDAQ's historical TotalView-ITCH sample. The site publishes
  no licence for the samples, so they are never committed: `obr fetch`
  downloads them into `data/` (gitignored).
- Message schema (LOBSTER): `time, type, order_id, size, price, direction`.
  Time is seconds after midnight; price is in units of $0.0001 (the tick for
  these stocks is $0.01, so 100 units); direction 1 is buy, -1 sell; types
  1 add, 2 partial cancel, 3 delete, 4 visible execution, 5 hidden execution,
  6 cross, 7 halt.
- A LOBSTER orderbook file gives the top 10 levels after each message. Row 0
  is the book after message 0 and seeds the replay, so sequence numbers start
  at 1.
- A level-10 message file only carries events inside the ten visible levels.
  When a level empties, the eleventh appears without a message; when a level
  is inserted, the tenth drops out and goes stale. Replaying messages alone
  gets the touch wrong after about 95% of GOOG messages. `obr prepare` reads
  the orderbook file once and writes the levels that cross the edge of the
  window to `*_window_*.csv`; the engine applies them right after the message
  that caused them. A difference anywhere but the edge is counted and never
  patched, so comparing all ten levels still tests the replay.
- Own fills, which drive position, are not part of LOBSTER. A separate
  `*_fills_*.csv` with `time, size, price, direction` is merged by timestamp
  (fills after feed messages at an equal time). The synthetic generator writes
  one; for LOBSTER data `obr fills` marks a seeded sample of the visible
  executions as ours.
- Synthetic generator (`obr synth`): seeded random walk of the mid, orders
  near the mid, cancels only of resting size, executions at the touch. Writes
  the same three files as LOBSTER (message, orderbook, fills) so every tool
  reads both without a flag. Every result names its data source.

### Book

- Price-level book, one per instrument and side, as a flat `int32` array of
  sizes indexed by `(price - base) / tick`. The window is 2^17 ticks
  (512 KiB per side) centred on the seed mid, so the hot levels sit in a few
  contiguous cache lines. A message outside the window is counted and dropped.
- A two-level bitmap (one bit per level, one summary bit per 64 levels) finds
  the next non-empty level after the touch empties, instead of scanning sizes.
  With one level only, a side running empty scanned all 2,048 words and took
  about 2 us, which set the p99 on feeds where that happens.
- Add: size += q. Cancel, delete, visible execution: size -= q, clamped at 0.
  Hidden executions, crosses and halts do not touch the book.
- No order-id map. LOBSTER cancels carry price and side, so a level book is
  exact for this feed. An order map (needed for feeds that only carry ids)
  is level-3 work.
- Snapshot at any sequence number: top-N levels plus a 64-bit FNV-1a hash
  over every non-empty level (price, size), bids ascending then asks
  ascending, then position and sequence. The hash is the checkpoint.

### Replay

- Messages are parsed once into a packed array before timing starts.
  Parsing is reported separately.
- One partition per instrument; partitions run on separate threads
  (`std::thread`, up to hardware concurrency). Inside a partition the order is
  the file order, which is already time-sorted. Partition outputs are merged
  by instrument id at the end, so the result does not depend on scheduling.
- Per-message latency is book apply + window updates + risk update + log
  record write, measured with fenced `rdtsc`/`rdtscp` (calibrated against
  `steady_clock` at start) because `steady_clock` on Windows ticks at 100 ns.
  Readings include the cost of the timer itself, reported as
  `timer_overhead_ns`. The histogram is HDR-style:
  power-of-two buckets with 16 linear sub-buckets, so p50/p99/p99.9/max are
  read from the histogram, not from a sorted vector.
- `--no-timing` runs the same loop without `rdtsc` to report throughput
  without the measurement cost.

### Risk

Per message: best bid/ask, mid, spread, imbalance `(bid_sz - ask_sz) /
(bid_sz + ask_sz)`, position (from fills), exposure `position * mid`, and VaR
= `|position| * mid * z * stdev(returns over the last W messages)`, z = 2.326
(99%), W = 1000. Returns are simple returns of the mid per message. Rolling
variance uses a ring buffer with running sum and sum of squares; the same
operation order in C++ and Python so values agree exactly.

Output: a binary log of 64-byte little-endian records per instrument
(`seq, ts_ns, bid, ask, bid_sz, ask_sz, position, exposure, var, latency_ns`,
see `docs/record.md`) and a WebSocket stream. The stream is served by the
Python package (`obr stream`) reading the binary log and pacing it, so the
C++ engine stays dependency-free.

### View

Vite + React page subscribing to the stream. Shows a 10-level depth ladder,
position, exposure, VaR, spread, imbalance, and two latencies: the engine's
per-message latency from the record and the wall time from the server sending
an update to the browser receiving it.

### Toolchain

- Windows: MSYS2 mingw64 GCC 15.2, CMake and Ninja from pacman
  (`pacman -S mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja`). MSVC is not
  installed on this machine and is not needed.
- Linux: `Dockerfile` (Ubuntu 24.04, GCC 13) builds and tests; CI runs it.
- Tests: Catch2 v3 via CMake FetchContent; pytest for Python.

## Done criteria

Level 1 (works):
- `uv run obr demo` generates synthetic data, builds the engine if needed,
  replays, and prints p50 and p99 per message and messages per second.
- Book tests: price ordering of the top-N, sizes never negative, snapshot
  equals the generator's orderbook file after every message.
- Determinism tests: checkpoint hashes identical across two runs and across
  thread counts 1 and N; Python baseline hashes equal the C++ hashes.
- CI green: Docker job builds and tests the C++; Python and web jobs pass.
- README in STANDARDS layout with real numbers from `results/`.

Level 2 (measured): messages per second and p99 for the engine against the
pandas baseline on the same files, in `results/` and the README, with where
the engine loses (startup, memory).

Level 3 (hard part): order-id map and a comparison of book layouts (flat
array vs `std::map` vs sorted vector) with a test per choice.

Level 4 (proven): corrupt and out-of-order feeds, memory ceilings, a write-up.

## Decisions

- 2026-12-25: level book without order ids, because LOBSTER messages carry
  price and side. Order map deferred to level 3.
- 2026-12-25: fills come from a separate file rather than inferring our fills
  from the feed, so position is explicit and reproducible.
- 2026-12-25: WebSocket served from Python over the binary log, not from C++,
  to avoid a socket layer in the engine at level 1.
- 2026-12-25: `rdtsc` for per-message timing because Windows `steady_clock`
  is 100 ns.
- 2026-12-26: levels crossing the edge of the visible depth come from the
  orderbook file through a preparation step. The first design clamped negative
  sizes and counted them; on LOBSTER data that left the book wrong for most of
  the day.
- 2026-12-26: compiled with `-ffp-contract=off`, so fused multiply-add cannot
  change risk values between machines or against the Python reference.
- 2026-12-26: two-level bitmap, after profiling showed that messages emptying a
  side set the p99 at about 2 us.
- 2026-12-26: throughput includes writing the log for both the engine and the
  baseline. The first measurement counted it only for the engine.
- 2026-12-26: VaR has a one-message horizon. It exercises the update path and
  is not a desk risk number.
