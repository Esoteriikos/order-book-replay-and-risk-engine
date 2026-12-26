# Rebuilding an order book and its risk on every message

## The question

How fast can a limit order book be rebuilt from a public message feed, with risk recomputed after every message, and what is the p99 per message?

"Rebuilt" means every add, cancel and execution is applied to a price-level book. "Risk" means position, exposure, mid, spread, top-of-book imbalance and a rolling VaR, written to a log after each message.

## The data

LOBSTER publishes level-10 sample files for one NASDAQ trading day, 2012-06-21. AMZN and GOOG are used here: 417,664 messages. The feed has no positions, so a seeded 2% of the visible executions are treated as our own fills. `obr synth` writes a generated feed in the same layout for tests and load.

## What went wrong first

**Messages were not enough.** The first version applied messages to a book seeded from the opening snapshot. On generated data it was exact. On GOOG the best price was wrong after 95% of messages. A level-10 feed only reports events inside the ten visible levels. When a level empties, the eleventh appears without a message. When a level is inserted, the tenth drops out, and its later changes are never reported.

The fix reads LOBSTER's orderbook file once and records only the levels that cross the edge of the view. A difference anywhere else would be an error in the replay or in the data, so it is counted and never patched. That keeps the depth check meaningful: on AMZN and GOOG there are no unexplained differences, and all ten levels match after each of 417,662 messages.

**The p99 was one rare case.** On an early generated feed the p99 was about 2 µs while the median was 0.14 µs. Nearly all the slow messages were ones where a side of the book ran empty: the search for the next level scanned all 2,048 words of the bitmap. A second bitmap over the first one brought that p99 to about 0.26 µs.

**The log buffer added to the tail.** Its pages were first touched inside the timed loop. Touching them before the loop starts removed those page faults.

## Results

Median runs on AMZN and GOOG, 418,029 events including own fills. Intel Core Ultra 7 155U, Windows 11, GCC 15.2.0, Python 3.12.11, commit `090d84c`.

| | Messages/s | Range | p50 | p99 | p99 range | Peak memory |
|---|---|---|---|---|---|---|
| pandas baseline | 20,264 | 9,422 to 27,602 | 19.5 µs | 157.9 µs | 92.8 µs to 171.3 µs | 165 MB |
| engine, 1 thread | 927,932 | 393,469 to 1,966,184 | 143 ns | 287 ns | 223 ns to 431 ns | 25 MB |
| engine, 2 threads | 1,513,205 | 401,443 to 3,334,227 | 167 ns | 271 ns | 231 ns to 303 ns | 30 MB |

Other programs kept the CPU at 100% during these runs, which is why the throughput ranges are wide. It also inflates the baseline's p99, because a message that takes longer is more likely to be interrupted. Engine latency includes about 33 ns for reading the clock.

## Where it loses

- **Small feeds.** A replay has a fixed cost of about 20 ms for the book arrays, threads and log file. On 1,004 generated events the engine reaches 50,191 messages/s, 3 times the baseline instead of 46 (`results/small.json`).
- **Setup.** It needs a C++ toolchain and a build. The baseline needs only Python.
- **Memory per book.** Each instrument being replayed takes about 5 MB for its arrays and log buffer, however few levels are occupied. A dict stores only the occupied ones.
- **Slowest messages.** The largest single latencies are milliseconds, when the operating system interrupts the thread. Threads are not pinned.

## Limits

- The price window is 131,072 ticks, $1,310 at one cent. Messages outside it or off the tick grid are dropped and counted.
- Depth beyond the feed's visible levels is unknown, so it is not in the book.
- VaR is parametric, assumes normal returns, and has a horizon of one message. It exercises the update path and is not a desk's risk number.
