# fleetsim

A load generator that simulates fleets of GPS trackers speaking the GT06 binary protocol over TCP.

Telematics servers have to hold tens of thousands of always-connected trackers. fleetsim points a
fleet at such a server (synthetic vehicles driving around a city, or replayed recorded traffic) and
measures connection rate, throughput and ACK latency, so you can see what breaks first.

```
$ fleetsim -n 20k -i 1s -r 5k
fleetsim 1.0.0 | 20000 devices -> 127.0.0.1:5023 | 8 threads (epoll) | synthetic GPS every 1.00s, heartbeat 60.00s, ramp-up 5.0k/s
```

## Features

- One epoll event loop per thread, each owning a shard of devices end to end: no locks on the
  hot path, metrics are single-writer counters.
- GT06 login, GPS+LBS location and heartbeat frames with CRC-ITU, Luhn-valid IMEIs.
- Synthetic vehicles that random-walk inside a configurable area.
- Replay of recorded `<imei> <hex>` traffic; a small capture can drive many more devices under
  generated IMEIs.
- Ramp-up rate, connect timeouts, reconnect with exponential backoff and jitter, bounded send
  queues.
- Percentiles for ACK latency, connect time and schedule lag (how late the generator itself is).
  Live stats every second and an optional JSON summary.
- `fleetsink`: a small multi-threaded GT06 server that validates and ACKs every frame, to test
  against.

## Build

Linux, a C++20 compiler and CMake >= 3.20. GoogleTest is used if installed, otherwise fetched.

```bash
make            # or: cmake -S . -B build && cmake --build build -j
make test
```

## Usage

```bash
./build/fleetsink &                               # GT06 server on :5023
./build/fleetsim -n 10k -i 1s -d 60s              # 10k devices for one minute
fleetsim -H 10.0.0.5 -n 50k -i 30s --heartbeat 3m -r 500 --json run.json
```

```
Target
  -H, --host HOST           server address or DNS name           [127.0.0.1]
  -p, --port PORT           server port                          [5023]
      --bind IP[,IP...]     source addresses to spread connections over
Fleet
  -n, --devices N           number of devices (accepts 10k, 1M)  [1000]
  -t, --threads N           worker threads                       [CPU count]
  -i, --interval DUR        location report period per device    [10s]
      --heartbeat DUR       heartbeat period, 0 = off            [60s, replay: off]
      --jitter FRAC         +/- random fraction on each period   [0.1]
  -r, --ramp-up RATE        new connections per second, 0 = all  [1000]
      --imei-base N         14-digit IMEI body of device #0      [00100000000000]
      --center LAT,LON      center of the simulated fleet        [-23.5505,-46.6333]
      --radius KM           roaming radius around the center     [25]
      --seed N              PRNG seed for reproducible runs
Replay
      --replay FILE         replay recorded frames ("<imei> <hex>" per line)
      --replay-loop         restart each track when it ends
Run
  -d, --duration DUR        stop after DUR                       [until Ctrl-C]
      --connect-timeout DUR / --backoff-min DUR / --backoff-max DUR
      --stats-interval DUR  live stats period                    [1s]
      --json FILE           write a JSON summary when done
  -q, --quiet               only print the final summary
```

The exit code is non-zero if no device ever connected.

### Replay format

One frame per line, IMEI then the frame in hex (see [`examples/sample_replay.log`](examples/sample_replay.log)):

```
001000000009000 78781f12180c010b0000c90286d5740500d2641e182502d4052a3b00c1d2000165080d0a
001000000009000 78780a134606040002000a34bc0d0a
```

Recorded login frames are dropped, since fleetsim logs in on every connect. With `-n` larger than
the number of recorded devices, tracks are reused under new IMEIs.

### Lots of connections

Each source address only has the ephemeral port range (~28k ports on Linux) per destination. For
more connections, pass several addresses with `--bind` (any `127.x.y.z` works on loopback) and make
sure the hard fd limit is high enough (`ulimit -Hn`); fleetsim raises its own soft limit.

## How it works

- Devices are split round-robin across worker threads. A worker owns its devices' sockets, timers
  and buffers, so the data path never touches another thread. The main thread only reads metrics.
- Each worker loops over `epoll_wait` and a min-heap of deadlines. Rescheduling a device bumps a
  token instead of searching the heap; stale entries are skipped when popped.
- Device states: idle (waiting for its ramp-up slot) -> connecting -> online -> backoff on any
  error. Replayed devices half-close with `shutdown(SHUT_WR)` when their track ends and wait for
  the server's FIN, so the last frames are not lost to an RST.
- Writes go straight to the socket; only what the kernel refuses is queued. Over 64 KB queued, the
  server is not reading and new frames are dropped (and counted) instead of buffered forever.
- ACK latency: login and heartbeat frames are remembered per device and matched against the
  server's ACKs, recorded in a log-linear histogram (16 sub-buckets per power of two).

## Layout

```
apps/        fleetsim and fleetsink entry points
include/     headers
src/         protocol, event loop, simulator, sink, sockets, metrics, CLI
tests/       GoogleTest unit and end-to-end tests
examples/    sample replay file
```

## License

MIT
