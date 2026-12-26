# order-book-replay-and-risk-engine

A C++20 engine that rebuilds a limit order book from a public message feed and recomputes risk on every update. It answers one question: how fast can that be done, and what is the p99 per message?

## Build and run

Needs CMake 3.20+, Ninja and a C++20 compiler.

```
cmake --preset default        # on Windows with MSYS2 GCC: --preset mingw
cmake --build --preset default
ctest --preset default
./build/obr-replay --input AMZN_2012-06-21_34200000_57600000_message_10.csv --out out --verify
```

Or in Docker, which builds and tests on Ubuntu 24.04:

```
docker build -t obr .
docker run --rm -v "$PWD/data:/data" obr --input /data/<name>_message_10.csv
```

Input files use the [LOBSTER](https://php.lobsterdata.com/info/DataStructure.php) layout. `PLAN.md` has the design.
