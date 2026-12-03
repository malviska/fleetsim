# syntax=docker/dockerfile:1

# ---- build -----------------------------------------------------------------
FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake ninja-build ca-certificates \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY include include
COPY src src
COPY apps apps
COPY tests tests
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DFLEETSIM_BUILD_TESTS=OFF \
 && cmake --build build \
 && strip build/fleetsim build/fleetsink

# ---- runtime ---------------------------------------------------------------
FROM debian:bookworm-slim
COPY --from=build /src/build/fleetsim /src/build/fleetsink /usr/local/bin/
USER nobody
ENTRYPOINT ["fleetsim"]
CMD ["--help"]
