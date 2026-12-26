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

## The design

### One flat array a side

Each side of the book is an array of sizes indexed by price tick. A message changes one element. What needs care is finding the next best level when the best one empties, so a bitmap marks the occupied levels and a second bitmap marks the non-empty words of the first.

To see what each part gains, `obr-layouts` replays the same messages through five layouts and checks that they report the same best prices after every message. AMZN and GOOG are liquid: the next level is usually next door. The thin book is generated, with zero to four levels a side up to 20,000 ticks apart, like a rarely traded stock. Instructions and cache misses are counted by cachegrind on AMZN and GOOG.

| Book layout | AMZN and GOOG | p99 | Thin book | p99 | Instructions | First-level cache misses |
|---|---|---|---|---|---|---|
| flat, two-level bitmap (the engine) | 13.4 ns | 61 ns | 15.0 ns | 71 ns | 114 | 0.67 |
| flat, one-level bitmap | 12.5 ns | 61 ns | 75.0 ns | 607 ns | 138 | 0.67 |
| flat, scan | 10.6 ns | 61 ns | 2,108.4 ns | 34.8 µs | 104 | 0.67 |
| sorted vector | 26.5 ns | 91 ns | 19.3 ns | 71 ns | 196 | 0.59 |
| `std::map` | 42.9 ns | 135 ns | 30.4 ns | 83 ns | 288 | 0.59 |

- **The array beats the tree by running less code.** `std::map` executes 2.5 times the instructions. The expectation was that it would lose on cache misses, and the counts say otherwise: only ten levels a side are occupied, so its nodes stay in the first-level cache.
- **The bitmaps are insurance.** On the liquid book a plain scan finds the next level sooner, and the second bitmap costs about 1 ns a message. On the thin book it takes the mean from 75 ns to 15 ns and the p99 from 607 ns to 71 ns, and the scan reaches 34.8 µs. The engine takes the layout whose time does not depend on how the book looks.

### Orders by id

LOBSTER repeats price and side on every message, but many feeds name only the order in a cancel or execution. The engine then follows each resting order in a hash table: one flat array, linear probing, and deletion that shifts later entries back. Nearly every order added is also deleted, so markers left behind by deletions would make each search longer as the day goes on.

| Order table | Per message | Instructions | First-level cache misses |
|---|---|---|---|
| flat table (the engine) | 8.7 ns | 61 | 1.50 |
| `std::unordered_map` | 16.6 ns | 175 | 1.18 |

Both tables replay AMZN and GOOG. The same generated feed, with and without price and side on its cancels, ends with identical hashes in the engine and in Python. On the LOBSTER files, where both are present, no message disagrees with the order it names.

### Damaged feeds

A feed can carry sequence numbers in a seventh column. A ring buffer holds messages that arrive early. A missing message is given up on once two messages have arrived beyond the ring: one alone may have a garbled number, and trusting it would discard everything up to that number. Each run of missing messages becomes one event in the log. With `--resync` the book is reloaded from the orderbook file at that point. Without it, every later record is flagged.

The check damages AMZN and GOOG: 0.1% lost in runs of five, 1% sent twice, arrival up to 300 places late, and 0.05% replaced by unreadable bytes.

| | Messages missing | Found missing | Gaps | Depth rows compared | Rows wrong after reloading |
|---|---|---|---|---|---|
| AMZN | 350 | 350 | 174 | 269,571 | 0 |
| GOOG | 179 | 179 | 87 | 147,823 | 0 |

A test also makes hundreds of random edits to a feed and replays each result under the address and undefined-behaviour sanitizers.

### Bounded memory

With `--stream` the files are read in batches, so memory does not grow with the feed. The feed here is a generated session that ends by deleting every order, repeated with new ids. The book must be empty at the end, and it is.

| Messages | File | Reading everything | Streaming | Streaming p99 |
|---|---|---|---|---|
| 1,035,018 | 39 MB | 67 MB | 16 MB | 303 ns |
| 4,025,070 | 153 MB | 249 MB | 16 MB | 271 ns |
| 16,042,779 | 618 MB | 501 MB | 16 MB | 271 ns |

Wide feeds stream on 4 threads. Memory follows the number of threads and not the number of instruments.

| Instruments | Messages | Messages/s | p99 | Peak memory |
|---|---|---|---|---|
| 1 | 287,505 | 2,843,605 | 231 ns | 16 MB |
| 8 | 2,300,540 | 3,586,245 | 303 ns | 53 MB |
| 64 | 18,404,320 | 3,275,591 | 319 ns | 54 MB |

The first check in a container with a hard limit failed, although the engine itself used 13 MB. Log pages waiting for the disk count against the limit too, and the engine writes records faster than the disk takes them. The streaming log now waits for earlier chunks to reach the disk. Three runs each at 32 and 64 MB, with and without a log, all finish 16,042,779 messages.

## Results against the baseline

AMZN and GOOG, 418,029 events including own fills. GitHub-hosted runner, AMD EPYC 9V74, Ubuntu 24.04, GCC 13.3.0, Python 3.12.3, commit `deb8736`.

| | Messages/s | p50 | p99 | Peak memory |
|---|---|---|---|---|
| pandas baseline | 159,765 | 5.4 µs | 8.0 µs | 204 MB |
| engine, 1 thread | 7,775,073 | 71 ns | 91 ns | 25 MB |
| engine, 2 threads | 12,031,325 | 71 ns | 91 ns | 30 MB |

Across runs the baseline ranged over 159,112 to 160,185 messages/s and p99 7.3 µs to 8.3 µs, and one engine thread over 7,767,345 to 7,833,821 messages/s and p99 91 ns to 103 ns. Engine latency includes about 20 ns for reading the clock.

The same measurement on a laptop, an Intel Core Ultra 7 155U with Windows 11, GCC 15.2.0, Python 3.12.11 and commit `090d84c`, while other programs kept its CPU at 100%:

| | Messages/s | Range | p50 | p99 | p99 range | Peak memory |
|---|---|---|---|---|---|---|
| pandas baseline | 20,264 | 9,422 to 27,602 | 19.5 µs | 157.9 µs | 92.8 µs to 171.3 µs | 165 MB |
| engine, 1 thread | 927,932 | 393,469 to 1,966,184 | 143 ns | 287 ns | 223 ns to 431 ns | 25 MB |
| engine, 2 threads | 1,513,205 | 401,443 to 3,334,227 | 167 ns | 271 ns | 231 ns to 303 ns | 30 MB |

## Reproducing

The `measure` and `memory-ceiling` workflows run everything on a GitHub runner. Locally:

```
uv run obr fetch AMZN GOOG
uv run obr fills --data data/lobster
uv run obr measure --data data/lobster --out out/lobster.json --source "LOBSTER samples"
uv run obr layouts --data data/lobster --out out/layouts.json --source "LOBSTER samples"
uv run obr disturb --data data/lobster --report out/damage.json --drop 0.001 --burst 5 --repeat 0.01 --late 300 --garble 0.0005
uv run obr load --out out/load.json
scripts/ceiling.sh 16000000 out/ceiling.json 32 64
```

| File | Contents |
|---|---|
| `results/lobster-linux.json` | engine against the baseline, on the runner |
| `results/lobster.json`, `results/small.json` | the same on the laptop, for AMZN and GOOG and for 1,004 generated events |
| `results/layouts.json` | book layouts and order tables |
| `results/damage.json` | the damaged feed |
| `results/load.json`, `results/ceiling.json` | long and wide feeds, and the hard memory limits |

## Definitions

- **VaR** is parametric at 99%, over a horizon of one message, from the last 1,000 mid-price returns.
- **Price window:** 131,072 ticks a side, $1,310 at one cent. A message outside it or off the tick grid is dropped, flagged in the log and counted.
- **Latency** is the time to apply one message, recompute risk and write its log record.
