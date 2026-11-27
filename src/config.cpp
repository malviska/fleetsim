#include "fleetsim/config.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>

namespace fleetsim {

namespace {

/// Minimal argv walker supporting "--name value", "--name=value" and "-n value".
class ArgReader {
 public:
  ArgReader(int argc, const char* const* argv) : argc_(argc), argv_(argv) {}

  bool next() {
    if (failed() || ++index_ >= argc_) return false;
    std::string_view arg = argv_[index_];
    inlineValue_.reset();
    if (arg.size() > 2 && arg.substr(0, 2) == "--") {
      if (const auto eq = arg.find('='); eq != std::string_view::npos) {
        inlineValue_ = arg.substr(eq + 1);
        arg = arg.substr(0, eq);
      }
    }
    name_ = arg;
    return true;
  }

  bool is(std::string_view longName, std::string_view shortName = {}) const {
    return name_ == longName || (!shortName.empty() && name_ == shortName);
  }

  bool flag() {
    if (inlineValue_) return fail("option " + std::string(name_) + " takes no value");
    return true;
  }

  bool text(std::string& out) {
    const auto v = value();
    if (!v) return false;
    out = std::string(*v);
    return true;
  }

  bool duration(Nanos& out, bool allowZero = false) {
    const auto v = value();
    if (!v) return false;
    const auto parsed = parseDuration(*v);
    if (!parsed || *parsed < 0 || (*parsed == 0 && !allowZero)) {
      return fail("invalid duration for " + std::string(name_) + ": '" + std::string(*v) +
                  "' (examples: 500ms, 10s, 2m)");
    }
    out = *parsed;
    return true;
  }

  template <typename Int>
  bool count(Int& out, std::uint64_t min, std::uint64_t max) {
    const auto v = value();
    if (!v) return false;
    const auto parsed = parseCount(*v);
    if (!parsed || *parsed < min || *parsed > max) {
      return fail("invalid value for " + std::string(name_) + ": '" + std::string(*v) + "'");
    }
    out = static_cast<Int>(*parsed);
    return true;
  }

  /// `allowSuffix` accepts k/M multipliers ("2.5k" = 2500) for rates.
  bool number(double& out, double min, double max, bool allowSuffix = false) {
    auto v = value();
    if (!v) return false;
    double scale = 1;
    if (allowSuffix && !v->empty() && (v->back() == 'k' || v->back() == 'K' || v->back() == 'M')) {
      scale = v->back() == 'M' ? 1e6 : 1e3;
      v->remove_suffix(1);
    }
    auto parsed = parseNumber(*v);
    if (parsed) *parsed *= scale;
    if (!parsed || *parsed < min || *parsed > max) {
      return fail("invalid value for " + std::string(name_) + ": '" + std::string(*v) + "'");
    }
    out = *parsed;
    return true;
  }

  bool unknown() { return fail("unknown option '" + std::string(name_) + "' (see --help)"); }

  bool fail(std::string message) {
    error_ = std::move(message);
    return false;
  }

  bool failed() const { return !error_.empty(); }
  const std::string& error() const { return error_; }

 private:
  std::optional<std::string_view> value() {
    if (inlineValue_) return inlineValue_;
    if (index_ + 1 >= argc_) {
      fail("option " + std::string(name_) + " needs a value");
      return std::nullopt;
    }
    return std::string_view(argv_[++index_]);
  }

  int argc_;
  const char* const* argv_;
  int index_ = 0;
  std::string_view name_;
  std::optional<std::string_view> inlineValue_;
  std::string error_;
};

std::vector<std::string> splitList(std::string_view text) {
  std::vector<std::string> items;
  while (!text.empty()) {
    const auto comma = text.find(',');
    const auto item = text.substr(0, comma);
    if (!item.empty()) items.emplace_back(item);
    if (comma == std::string_view::npos) break;
    text.remove_prefix(comma + 1);
  }
  return items;
}

}  // namespace

std::optional<double> parseNumber(std::string_view text) {
  if (text.empty()) return std::nullopt;
  const std::string copy(text);  // strtod needs a terminated string
  char* end = nullptr;
  const double value = std::strtod(copy.c_str(), &end);
  if (end != copy.c_str() + copy.size() || !std::isfinite(value)) return std::nullopt;
  return value;
}

std::optional<Nanos> parseDuration(std::string_view text) {
  struct Unit {
    std::string_view suffix;
    double nanos;
  };
  static constexpr Unit kUnits[] = {{"ns", 1},         {"us", 1e3},      {"ms", 1e6},
                                    {"s", 1e9},        {"m", 60e9},      {"h", 3600e9}};
  double scale = 1e9;  // bare numbers are seconds
  for (const Unit& unit : kUnits) {
    if (text.size() > unit.suffix.size() && text.substr(text.size() - unit.suffix.size()) == unit.suffix) {
      // "ms" must not be read as "m" + garbage, so require a digit or '.' before the suffix.
      const char before = text[text.size() - unit.suffix.size() - 1];
      if ((before >= '0' && before <= '9') || before == '.') {
        scale = unit.nanos;
        text.remove_suffix(unit.suffix.size());
        break;
      }
    }
  }
  const auto value = parseNumber(text);
  if (!value || *value < 0 || *value * scale > 9.2e18) return std::nullopt;
  return static_cast<Nanos>(std::llround(*value * scale));
}

std::optional<std::uint64_t> parseCount(std::string_view text) {
  double scale = 1;
  if (!text.empty()) {
    switch (text.back()) {
      case 'k':
      case 'K':
        scale = 1e3;
        text.remove_suffix(1);
        break;
      case 'M':
        scale = 1e6;
        text.remove_suffix(1);
        break;
      default:
        break;
    }
  }
  const auto value = parseNumber(text);
  if (!value || *value < 0 || *value * scale > 1.8e19) return std::nullopt;
  const double scaled = *value * scale;
  if (scaled != std::floor(scaled)) return std::nullopt;
  return static_cast<std::uint64_t>(scaled);
}

unsigned resolveThreads(unsigned requested) {
  if (requested > 0) return requested;
  const unsigned hw = std::thread::hardware_concurrency();
  return hw > 0 ? hw : 4;
}

std::string simUsage() {
  return R"(fleetsim )" FLEETSIM_VERSION R"( - simulate thousands of GT06 GPS trackers over TCP

Usage: fleetsim [options]

Target
  -H, --host HOST           server address or DNS name           [127.0.0.1]
  -p, --port PORT           server port                          [5023]
      --bind IP[,IP...]     source addresses to spread connections over
                            (each IP gives another ~28k-64k ephemeral ports)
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
                            instead of synthetic GPS; with -n larger than the
                            number of recorded devices, tracks are reused under
                            new IMEIs
      --replay-loop         restart each track when it ends

Run
  -d, --duration DUR        stop after DUR                       [until Ctrl-C]
      --connect-timeout DUR                                      [5s]
      --backoff-min DUR     first reconnect delay                [500ms]
      --backoff-max DUR     reconnect delay ceiling              [30s]
      --stats-interval DUR  live stats period                    [1s]
      --json FILE           write a JSON summary when done
  -q, --quiet               only print the final summary
  -h, --help
      --version

Durations accept ns, us, ms, s, m, h (a bare number means seconds).

Examples
  fleetsim -n 10k -i 1s                       # 10,000 devices, 1 report/s each
  fleetsim -H 10.0.0.5 -n 100k --bind 10.0.1.1,10.0.1.2 -r 5000
  fleetsim --replay records.log -n 5000 -i 200ms --replay-loop -d 10m
)";
}

std::string sinkUsage() {
  return R"(fleetsink )" FLEETSIM_VERSION R"( - minimal GT06 server for local load tests

Usage: fleetsink [options]

  -b, --bind ADDR           listen address                       [0.0.0.0]
  -p, --port PORT           listen port (0 = pick a free one)    [5023]
  -t, --threads N           event-loop threads                   [CPU count]
      --no-ack              never acknowledge login/heartbeat frames
      --stats-interval DUR  live stats period                    [1s]
  -q, --quiet               only print the final summary
  -h, --help
      --version

Validates every frame (framing + CRC-ITU), counts frames by type and answers
login, heartbeat and alarm frames the way a real GT06 server does.
)";
}

ParseResult<SimConfig> parseSimArgs(int argc, const char* const* argv) {
  SimConfig c;
  ArgReader args(argc, argv);
  while (args.next()) {
    if (args.is("--help", "-h")) return {std::nullopt, 0, simUsage()};
    if (args.is("--version")) return {std::nullopt, 0, "fleetsim " FLEETSIM_VERSION};

    if (args.is("--host", "-H")) {
      args.text(c.host);
    } else if (args.is("--port", "-p")) {
      args.count(c.port, 1, 65535);
    } else if (args.is("--bind")) {
      std::string list;
      if (args.text(list)) c.bindAddresses = splitList(list);
    } else if (args.is("--source-ports")) {
      std::string text;
      if (args.text(text)) {
        const auto dash = text.find('-');
        std::uint64_t lo = 0;
        std::uint64_t hi = 0;
        if (dash != std::string::npos) {
          lo = parseCount(text.substr(0, dash)).value_or(0);
          hi = parseCount(text.substr(dash + 1)).value_or(0);
        }
        if (text == "kernel") {
          c.kernelPorts = true;
        } else if (lo < 1 || hi > 65535 || lo > hi) {
          args.fail("invalid --source-ports '" + text + "' (expected LO-HI or 'kernel')");
        } else {
          c.sourcePortLo = static_cast<std::uint16_t>(lo);
          c.sourcePortHi = static_cast<std::uint16_t>(hi);
        }
      }
    } else if (args.is("--devices", "-n")) {
      if (args.count(c.devices, 1, 10'000'000)) c.devicesSet = true;
    } else if (args.is("--threads", "-t")) {
      args.count(c.threads, 1, 1024);
    } else if (args.is("--interval", "-i")) {
      args.duration(c.interval);
    } else if (args.is("--heartbeat")) {
      if (args.duration(c.heartbeat, true)) c.heartbeatSet = true;
    } else if (args.is("--jitter")) {
      args.number(c.jitter, 0.0, 0.9);
    } else if (args.is("--ramp-up", "-r")) {
      args.number(c.rampUp, 0.0, 1e9, true);
    } else if (args.is("--imei-base")) {
      args.count(c.imeiBase, 0, kImeiBodyLimit - 1);
    } else if (args.is("--center")) {
      std::string text;
      if (args.text(text)) {
        const auto parts = splitList(text);
        const auto lat = parts.size() == 2 ? parseNumber(parts[0]) : std::nullopt;
        const auto lon = parts.size() == 2 ? parseNumber(parts[1]) : std::nullopt;
        if (!lat || !lon || std::fabs(*lat) > 85 || std::fabs(*lon) > 180) {
          args.fail("invalid --center '" + text + "' (expected LAT,LON)");
        } else {
          c.centerLat = *lat;
          c.centerLon = *lon;
        }
      }
    } else if (args.is("--radius")) {
      args.number(c.radiusKm, 0.1, 5000);
    } else if (args.is("--seed")) {
      if (args.count(c.seed, 0, UINT64_MAX)) c.seedSet = true;
    } else if (args.is("--replay")) {
      args.text(c.replayFile);
    } else if (args.is("--replay-loop")) {
      if (args.flag()) c.replayLoop = true;
    } else if (args.is("--duration", "-d")) {
      args.duration(c.duration);
    } else if (args.is("--connect-timeout")) {
      args.duration(c.connectTimeout);
    } else if (args.is("--backoff-min")) {
      args.duration(c.backoffMin);
    } else if (args.is("--backoff-max")) {
      args.duration(c.backoffMax);
    } else if (args.is("--stats-interval")) {
      args.duration(c.statsInterval);
    } else if (args.is("--json")) {
      args.text(c.jsonPath);
    } else if (args.is("--quiet", "-q")) {
      if (args.flag()) c.quiet = true;
    } else {
      args.unknown();
    }
  }
  if (args.failed()) return {std::nullopt, 2, "fleetsim: " + args.error()};

  if (c.interval < kMillisecond) return {std::nullopt, 2, "fleetsim: --interval must be >= 1ms"};
  if (c.backoffMin > c.backoffMax) {
    return {std::nullopt, 2, "fleetsim: --backoff-min must not exceed --backoff-max"};
  }
  if (c.imeiBase + c.devices > kImeiBodyLimit) {
    return {std::nullopt, 2, "fleetsim: --imei-base + --devices exceeds 14 IMEI digits"};
  }
  return {c, 0, {}};
}

ParseResult<SinkConfig> parseSinkArgs(int argc, const char* const* argv) {
  SinkConfig c;
  ArgReader args(argc, argv);
  while (args.next()) {
    if (args.is("--help", "-h")) return {std::nullopt, 0, sinkUsage()};
    if (args.is("--version")) return {std::nullopt, 0, "fleetsink " FLEETSIM_VERSION};

    if (args.is("--bind", "-b")) {
      args.text(c.bind);
    } else if (args.is("--port", "-p")) {
      args.count(c.port, 0, 65535);
    } else if (args.is("--threads", "-t")) {
      args.count(c.threads, 1, 1024);
    } else if (args.is("--no-ack")) {
      if (args.flag()) c.ack = false;
    } else if (args.is("--stats-interval")) {
      args.duration(c.statsInterval);
    } else if (args.is("--quiet", "-q")) {
      if (args.flag()) c.quiet = true;
    } else {
      args.unknown();
    }
  }
  if (args.failed()) return {std::nullopt, 2, "fleetsink: " + args.error()};
  return {c, 0, {}};
}

}  // namespace fleetsim
