# Linux build and test of the C++ engine. The final stage is a small image
# with only the replay binary.
FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake ninja-build git ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt CMakePresets.json ./
COPY cpp ./cpp
RUN cmake --preset default && cmake --build --preset default
RUN ctest --preset default

FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends libstdc++6 && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/obr-replay /usr/local/bin/obr-replay
ENTRYPOINT ["obr-replay"]
