# fleetsim

**A high-concurrency load generator that simulates fleets of GPS trackers speaking the GT06 binary protocol over TCP.**

Telematics platforms ingest data from tens of thousands of always-connected trackers. fleetsim lets you
point a realistic fleet at such a server (synthetic vehicles moving around a city, or replayed
production traffic) and measure what happens: connection rate, throughput, ACK latency, and whether the
server or the generator is the bottleneck.

```
$ fleetsim -n 100k -i 1s --bind 127.0.0.2,127.0.0.3,127.0.0.4,127.0.0.5 -r 20k
fleetsim 2.0.0 | 100000 devices -> 127.0.0.1:5023 | 6 threads (epoll) | synthetic GPS every 1.00s, heartbeat 30.00s, ramp-up 20.0k/s
         sources: 4 addresses, ports 32768-60999 per device

    time   online  connect     msg/s      out/s    ack/s   ack p50   ack p99   lag p99  errors
    1.0s    20071        0     30.1k   702.0 KB    20.3k     109us   40.49ms   14.42ms       0
    3.0s    60071        3     71.7k    2.09 MB    21.6k      80us     516us    1.87ms       0
    5.0s   100000        0    113.3k    3.49 MB    22.8k      92us     934us    2.00ms       0
    9.0s   100000        0    103.3k    3.48 MB     3.2k     336us    3.08ms    2.29ms       0
```

## Highlights

- **100,000 concurrent TCP connections from a single process**, ~100k msg/s sustained, zero errors.
- **Up to ~360k msg/s** on a 10-core laptop, with the target server running on the same machine.
- **Lock-free hot path**: one event loop per thread (epoll on Linux, kqueue on macOS), each owning its
  devices end to end. No shared mutable state, no mutexes, no atomic read-modify-writes.
- **Realistic devices**: GT06 login, GPS+LBS location and heartbeat frames with correct CRC-ITU, Luhn-valid
  IMEIs, and vehicles that random-walk through a configurable city area.
- **Production replay**: replays recorded `<imei> <hex>` traffic, and can amplify a small capture to
  thousands of devices under new IMEIs.
- **Measures what matters**: HdrHistogram-style latency percentiles for server ACKs and connect time,
  plus *schedule lag*, which shows when the generator itself can't keep up (so you never blame the server for
  the client's limits).
- **Resilient like real devices**: exponential backoff with jitter on reconnect, connect timeouts,
  bounded per-socket send queues under backpressure, graceful half-close.
- **Comes with its own target**: `fleetsink`, a multi-threaded GT06 server that validates every frame
  and ACKs like production servers do, so `docker compose up` gives you a working load test.
- **Tested**: 42 unit and end-to-end tests (real sockets over loopback), clean under ASan, UBSan and
  TSan, CI on Linux and macOS.

## Benchmarks

All runs on one Apple M4 laptop (10 cores) with `fleetsink` and `fleetsim` **on the same machine**, so
both sides compete for CPU. Linux numbers come from Docker Desktop's VM (kernel 6.11, 10 vCPU, 8 GB).

| Scenario | Command | Result |
|---|---|---|
| 100k connections (Linux) | `-n 100k -i 1s -r 20k --bind <4 loopback IPs> -t 6` | 100,000 online in 5.0 s, **~103k msg/s** for 30 s, 0 errors, connect p50 250 µs, ACK p50 160 µs / p99 17 ms |
| Throughput (Linux) | `-n 20k -i 50ms -r 20k -t 6` | **7.2M frames in 20 s (~360k msg/s)**, 0 errors, generator lag p99 19 ms |
| macOS native (kqueue) | `-n 15k -i 100ms -r 10k -t 6` | 15,000 online, **~150k msg/s** for 20 s, 0 errors, ACK p50 352 µs |

Every frame was counted and CRC-validated by `fleetsink`: frames sent == frames received, 0 invalid bytes.

## Architecture

```mermaid
flowchart LR
  subgraph fleetsim process
    CLI[CLI / config] --> SIM[Simulator]
    SIM -- "device shard 0" --> W0
    SIM -- "device shard N" --> WN
    subgraph W0 [Worker thread 0]
      direction TB
      P0["Poller<br/>epoll / kqueue"] --- T0["Timer heap<br/>lazy cancellation"]
      T0 --- D0["Devices<br/>state machine, GPS model,<br/>send queue, ACK tracker"]
    end
    subgraph WN [Worker thread N]
      direction TB
      PN[Poller] --- TN[Timer heap] --- DN[Devices]
    end
    W0 -. "single-writer counters<br/>+ histograms" .-> REP[Reporter]
    WN -.-> REP
  end
  D0 <== "TCP: GT06 frames / ACKs" ==> SRV[(GT06 server<br/>or fleetsink)]
  DN <==> SRV
```

**Sharding instead of sharing.** Devices are split round-robin across N worker threads. A worker owns its
devices' sockets, timers, buffers and RNG outright, so the data path never synchronises with another
thread. The only cross-thread traffic is metrics: single-writer counters (a relaxed load + store, not a
locked `fetch_add`) on cache-line-aligned structs that the reporter thread reads once per second.

**One event loop per worker.** Each loop alternates between `epoll_wait`/`kevent` and a binary min-heap of
deadlines. Rescheduling a device bumps its token instead of searching the heap; stale entries are dropped
when popped. Each pass runs at most 512 timers before polling sockets again, so a burst of connects
cannot starve handshakes and ACKs.

**Device lifecycle.**

```
Idle --(ramp-up slot)--> Connecting --(writable, SO_ERROR=0)--> Online --(replay done)--> Closing --> Done
  ^                          |  timeout / refused                 |  reset / EOF                |
  |                          v                                    v                             |
  +------------------------ Backoff <-----------------------------+      server FIN or 2s ------+
                 (exponential, "equal jitter")
```

- **Online** devices send a login, then location frames every `--interval` (± jitter, random initial
  phase so the fleet doesn't report in lockstep) and heartbeats every `--heartbeat`.
- **Writes** go straight to the kernel; only bytes it refuses are queued, and write-readiness is watched
  only while that queue is non-empty (no busy-looping on `EPOLLOUT`). A queue over 64 KB means the
  server has stopped reading; frames are then dropped and counted rather than buffered without limit.
- **ACK latency**: login/heartbeat frames are remembered (protocol + serial + send time) in an 8-slot
  ring per device; matching server ACKs are recorded in a log-linear histogram (16 sub-buckets per power of two,
  ≤6.25 % error, fixed 5 KB).
- **Closing** uses `shutdown(SHUT_WR)` and waits for the server's FIN. A plain `close()` with unread ACKs
  in the receive buffer makes the kernel send an RST, and the server can lose the last frames.

### Finding a kernel scalability cliff

The first 100k-connection run stalled at **~57k connections**: the connect rate collapsed from 20k/s to
~2k/s and schedule lag climbed to 20 s. Conntrack, socket memory and fd limits were all fine. The cliff
sat at exactly **14.1k connections per source IP, half of the 28,232-port ephemeral range**.

Linux's `connect()` picks source ports by scanning **even ports first** and moves to odd ones only after
the even half is exhausted. Past that point every new `connect()` walks ~14k taken ports before
succeeding, which costs about 1 ms of syscall time and stalls the event loop.

The fix is to choose source ports in userland: with `--bind`, device *i* gets IP `i mod N` and port
`lo + i / N`, so `bind()` is O(1) and the kernel never searches. If a port is taken, the device falls
back to kernel allocation for that attempt. Same hardware, same command:

| | kernel-chosen ports | per-device ports |
|---|---|---|
| peak online | 90,426 (cliff at ~57k) | **100,000** |
| sustained msg/s | ~8k after the cliff | **~103k** |
| ACK latency p99 | 2.32 s | **17 ms** |
| schedule lag p99 | 13 s | **23 ms** |

## Quick start

**Docker (no toolchain needed):**

```bash
docker compose up --build        # fleetsink + 10,000 trackers reporting every second
```

**Build from source** (C++20, CMake ≥ 3.20, Linux or macOS):

```bash
make            # or: cmake -S . -B build && cmake --build build -j
make test       # unit + end-to-end tests

./build/fleetsink &                               # GT06 server on :5023
./build/fleetsim -n 10k -i 1s -d 60s              # 10k devices for one minute
```

Point it at your own server:

```bash
fleetsim -H ingest.staging.example -p 5023 -n 50k -i 30s --heartbeat 3m -r 500 --json run.json
```

## Usage

```
Target
  -H, --host HOST           server address or DNS name           [127.0.0.1]
  -p, --port PORT           server port                          [5023]
      --bind IP[,IP...]     source addresses to spread connections over
      --source-ports LO-HI  source ports assigned per device with --bind,
                            or 'kernel' to let connect() pick  [OS ephemeral range]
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

`fleetsim --help` and `fleetsink --help` show everything. The exit code is non-zero if no device
connected, so a run can gate a CI pipeline; `--json` output is meant for dashboards and regression tracking.

### Replay format

One frame per line, device IMEI and the frame as hex ([`examples/sample_replay.log`](examples/sample_replay.log)):

```
001000000009000 78781f12180c010b0000c90286d5740500d2641e182502d4052a3b00c1d2000165080d0a
001000000009000 78780a134606040002000a34bc0d0a
```

Recorded login frames are dropped (fleetsim logs in on every connect). With `-n` larger than the number of
recorded devices, tracks are reused under freshly generated IMEIs, so a capture of 50 trackers can drive a
10,000-device test.

### Scaling past ~60k connections

Each `(source IP, destination IP, destination port)` tuple has one ephemeral port range (Linux default
32768–60999, macOS 49152–65535). To go beyond it:

1. Add source addresses with `--bind` (on Linux every `127.x.y.z` is a usable loopback source).
2. Raise the fd limit: fleetsim raises its own soft limit, but the hard limit may need `ulimit -Hn` or
   Docker's `--ulimit nofile=1048576:1048576`.
3. Optionally widen `net.ipv4.ip_local_port_range` or pass an explicit `--source-ports`.

## Testing

```bash
make test                         # 42 tests: protocol, parsing, histogram, timers, end-to-end
make asan                         # AddressSanitizer + UndefinedBehaviorSanitizer
make tsan                         # ThreadSanitizer
```

The end-to-end tests run real `Sink` and `Simulator` instances over loopback and check exact delivery
(replayed frames arrive exactly once, through the half-close path), reconnection after a server outage,
per-device source-port binding, and clean failure against an unreachable server. Protocol tests pin the
encoder to the GT06 specification's example packets and the CRC-16/X-25 check value.

## Project layout

```
apps/        fleetsim and fleetsink entry points
include/     public headers (fleetsim/*.hpp)
src/
  gt06.cpp       protocol: frame builders, parser, streaming decoder, CRC-ITU
  worker.cpp     per-thread event loop and device state machine
  simulator.cpp  sharding, live reporting, summaries
  sink.cpp       multi-threaded GT06 server
  poller.cpp     epoll / kqueue abstraction
  net.cpp        non-blocking sockets, send queue, source-port binding
  metrics.cpp    single-writer counters, log-linear latency histogram
  replay.cpp     replay file loader
  config.cpp     CLI parsing
tests/       GoogleTest suites (unit + end-to-end)
examples/    synthetic replay sample
```

## Roadmap

- Teltonika Codec 8 / 8E alongside GT06 (pluggable protocol interface)
- Prometheus `/metrics` endpoint for long soak tests
- Scripted scenarios: mass disconnects, server failover, alarm storms
- Distributed mode: one coordinator, many generator hosts

## License

[MIT](LICENSE)
