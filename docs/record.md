# Risk log format

`<name>.risk.bin` holds one 64-byte little-endian record per message, in replay order. There is no header. `obr.lobster.read_records` returns it as a NumPy structured array.

| Offset | Type | Field | Meaning |
|---|---|---|---|
| 0 | u64 | `seq` | event number; 1 is the first event after the seed row |
| 8 | i64 | `ts_ns` | nanoseconds after midnight |
| 16 | i32 | `bid` | best bid, 1e-4 dollars; 0 if that side is empty |
| 20 | i32 | `ask` | best ask, same units |
| 24 | i32 | `bid_sz` | shares at the best bid |
| 28 | i32 | `ask_sz` | shares at the best ask |
| 32 | i64 | `position` | signed shares after this event |
| 40 | f64 | `exposure` | position times mid, dollars |
| 48 | f64 | `var` | 99% VaR over a one-message horizon, dollars |
| 56 | u32 | `latency_ns` | engine time for this event, including the timer |
| 60 | u16 | `instrument` | index in input order |
| 62 | u8 | `type` | LOBSTER type 1 to 7, 8 for an own fill, 9 for missing messages, 10 for a book reloaded after them |
| 63 | u8 | `flags` | 1 clamped, 2 price outside the window, 4 own fill, 8 one side empty, 16 messages missing here, 32 book not reloaded since |

Every field except `latency_ns` is identical from run to run.
