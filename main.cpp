#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>
#ifdef __linux__
#include <sched.h>
#endif

using Clock = std::chrono::steady_clock;
static uint64_t ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             Clock::now().time_since_epoch())
      .count();
}
static void check(bool ok, const std::string &s) {
  if (!ok)
    throw std::runtime_error(s);
}
static void check(bool ok, const char *s) {
  if (!ok)
    throw std::runtime_error(s);
}
struct Options {
  int id = -1, n = 2, port = 39001, bytes = 1024, cycles = 50000, cpu = -1;
  uint32_t run = 1;
  double timeout = 1000;
  std::string iface, group = "239.255.42.99", out = "results.csv";
};
Options options(int argc, char **argv) {
  Options o;
  for (int i = 1; i < argc; i++) {
    std::string k = argv[i];
    if (k == "--help") {
      std::cout << "--id N --nodes N --interface IPv4 [--cycles 50000 --bytes "
                   "1024 --port 39001 --group 239.255.42.99 --run 1 "
                   "--timeout-ms 1000 --cpu N --out results.csv]\n";
      std::exit(0);
    }
    check(i + 1 < argc, "Missing value: " + k);
    std::string v = argv[++i];
    if (k == "--id")
      o.id = std::stoi(v);
    else if (k == "--nodes")
      o.n = std::stoi(v);
    else if (k == "--interface")
      o.iface = v;
    else if (k == "--cycles")
      o.cycles = std::stoi(v);
    else if (k == "--bytes")
      o.bytes = std::stoi(v);
    else if (k == "--port")
      o.port = std::stoi(v);
    else if (k == "--run") {
      auto x = std::stoull(v);
      check(x > 0 && x <= UINT32_MAX, "Invalid run");
      o.run = x;
    } else if (k == "--timeout-ms")
      o.timeout = std::stod(v);
    else if (k == "--cpu")
      o.cpu = std::stoi(v);
    else if (k == "--group")
      o.group = v;
    else if (k == "--out")
      o.out = v;
    else
      throw std::runtime_error("Unknown option: " + k);
  }
  check(o.n >= 2 && o.n <= 10 && o.id >= 0 && o.id < o.n,
        "Need 2..10 nodes and unique id 0..nodes-1");
  check(o.bytes >= 1 && o.bytes <= 60000 && o.cycles > 0 &&
            o.cycles <= 10000000 && o.port > 0 && o.port < 65536 &&
            o.timeout > 0 && o.timeout <= 60000 && !o.iface.empty(),
        "Invalid parameters");
  return o;
}
constexpr size_t H = 40;
enum Type : uint32_t { READY = 1, DATA = 3 };
void put(uint8_t *p, uint32_t x) {
  x = htonl(x);
  std::memcpy(p, &x, 4);
}
uint32_t get(const uint8_t *p) {
  uint32_t x;
  std::memcpy(&x, p, 4);
  return ntohl(x);
}
uint8_t sample(uint32_t cycle, int sender, int offset) {
  return uint8_t((cycle * 17u + sender * 31u + offset * 13u) & 255);
}
struct Row {
  uint32_t cycle;
  uint64_t local = 0, global = 0, sum = 0;
  bool ok = false;
};
struct Net {
  int fd = -1;
  sockaddr_in dst{};
  Options o;
  std::vector<uint8_t> tx, rx;
  Net(Options v) : o(v), tx(H + o.bytes), rx(65536) {
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    check(fd >= 0, "socket failed");
    int one = 1, buf = 4 * 1024 * 1024;
    check(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0,
          "reuseaddr failed");
#ifdef __APPLE__
    check(setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one)) == 0,
          "reuseport failed");
#endif
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
    sockaddr_in bindaddr{};
    bindaddr.sin_family = AF_INET;
    bindaddr.sin_port = htons(o.port);
    bindaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    check(bind(fd, (sockaddr *)&bindaddr, sizeof(bindaddr)) == 0,
          "bind failed");
    in_addr iface{}, group{};
    check(inet_pton(AF_INET, o.iface.c_str(), &iface) == 1,
          "Interface must be an IPv4 address");
    check(inet_pton(AF_INET, o.group.c_str(), &group) == 1 &&
              IN_MULTICAST(ntohl(group.s_addr)),
          "Invalid multicast group");
    ip_mreq m{};
    m.imr_multiaddr = group;
    m.imr_interface = iface;
    check(setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) == 0,
          "multicast join failed");
    check(setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface)) ==
              0,
          "multicast interface failed");
    unsigned char ttl = 1, loop = 1;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
    check(fcntl(fd, F_SETFL, O_NONBLOCK) == 0, "nonblocking failed");
    dst.sin_family = AF_INET;
    dst.sin_port = htons(o.port);
    dst.sin_addr = group;
  }
  ~Net() {
    if (fd >= 0)
      close(fd);
  }
  void send(Type type, uint32_t cycle, const uint8_t *payload = nullptr) {
    put(tx.data(), 0x4c414231);
    put(tx.data() + 4, o.run);
    put(tx.data() + 8, type);
    put(tx.data() + 12, o.id);
    put(tx.data() + 16, cycle);
    put(tx.data() + 20, o.n);
    put(tx.data() + 24, o.bytes);
    put(tx.data() + 28, o.cycles);
    put(tx.data() + 32, 3);
    put(tx.data() + 36, 0);
    size_t len = H;
    if (type == DATA) {
      len += o.bytes;
      check(payload != nullptr, "DATA requires payload");
      std::memcpy(tx.data() + H, payload, o.bytes);
    }
    auto r = sendto(fd, tx.data(), len, 0, (sockaddr *)&dst, sizeof(dst));
    if (r != (ssize_t)len)
      throw std::runtime_error("sendto failed: " + std::string(strerror(errno)));
  }
  bool receive(uint32_t &type, uint32_t &sender, uint32_t &cycle) {
    auto r = recv(fd, rx.data(), rx.size(), 0);
    if (r < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        return false;
      throw std::runtime_error("recv failed");
    }
    if (r < (ssize_t)H || get(rx.data()) != 0x4c414231 ||
        get(rx.data() + 4) != o.run)
      return false;
    check(get(rx.data() + 20) == (uint32_t)o.n &&
              get(rx.data() + 24) == (uint32_t)o.bytes &&
              get(rx.data() + 28) == (uint32_t)o.cycles &&
              get(rx.data() + 32) == 3,
          "Nodes have different configuration");
    type = get(rx.data() + 8);
    sender = get(rx.data() + 12);
    cycle = get(rx.data() + 16);
    check(sender < (uint32_t)o.n, "Invalid sender");
    check(type == READY || type == DATA, "Invalid packet type");
    check(r == (ssize_t)(H + (type == DATA ? o.bytes : 0)),
          "Invalid packet length");
    return true;
  }
};
void save(const Options &o, const std::vector<Row> &rows, bool complete,
          const std::string &error) {
  std::vector<uint64_t> times;
  long double total = 0;
  size_t over = 0, failed = 0;
  for (const auto &r : rows) {
    if (!r.ok) {
      ++failed;
      continue;
    }
    const auto t = o.id == 0 ? r.global : r.local;
    times.push_back(t);
    total += t;
    if (t > 200000)
      ++over;
  }
  std::sort(times.begin(), times.end());
  const bool pass = complete && times.size() == size_t(o.cycles) &&
                    failed == 0 && over == 0;
  std::cout << std::fixed << std::setprecision(3)
            << "\nNode " << o.id << " | "
            << (o.id == 0 ? "RING full cycle" : "LOCAL forwarding (see node 0 for RING)")
            << " | payload=" << o.bytes << " B\n"
            << "Cycles: " << times.size() << "/" << o.cycles
            << " | failed=" << failed << " | >200 us=" << over << "\n";
  if (!times.empty()) {
    const size_t rank = times.size() - times.size() / 100;
    std::cout << "Time (us): min=" << times.front() / 1000.0
              << " | avg=" << double(total / times.size() / 1000.0L)
              << " | p99=" << times[rank - 1] / 1000.0
              << " | max=" << times.back() / 1000.0 << "\n";
  } else {
    std::cout << "Time (us): N/A (no completed cycles)\n";
  }
  std::cout << "Result: " << (pass ? "PASS" : "FAIL")
            << (o.id == 0 ? " (RING)" : " (LOCAL only)") << std::endl;
  if (!error.empty())
    std::cerr << error << '\n';

  std::ofstream f(o.out);
  check(bool(f), "Cannot write CSV: " + o.out);
  f << "cycle,node,status,local_us,global_us,checksum\n";
  f.setf(std::ios::fixed);
  f.precision(3);
  for (const auto &r : rows)
    f << r.cycle << ',' << o.id << ',' << (r.ok ? "ok" : "failed") << ','
      << r.local / 1000.0 << ','
      << (o.id == 0 ? std::to_string(r.global / 1000.0) : "") << ',' << r.sum
      << '\n';
  f.flush();
  check(bool(f), "CSV write failed");
  std::cout << "CSV: " << o.out << '\n';
}
int main(int argc, char **argv) {
  std::vector<Row> rows;
  Options o;
  bool configured = false;
  try {
    o = options(argc, argv);
    configured = true;
    rows.reserve(o.cycles);
#ifdef __linux__
    if (o.cpu >= 0) {
      check(o.cpu < CPU_SETSIZE, "CPU out of range");
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(o.cpu, &set);
      check(sched_setaffinity(0, sizeof(set), &set) == 0,
            "CPU affinity failed");
    }
#else
    check(o.cpu < 0, "--cpu is supported on Linux only");
#endif
    Net net(o);
    uint32_t type, sender, cycle;
    uint32_t all = (1u << o.n) - 1;
    uint32_t ready = 1;
    uint64_t deadline = ns() + 30000000000ULL, last = 0;
    std::cout << "Waiting for nodes (30 seconds), node " << o.id << std::endl;
    if (o.id == 0) {
      while (ready != all) {
        check(ns() < deadline, "Startup timeout");
        if (net.receive(type, sender, cycle) && type == READY)
          ready |= 1u << sender;
      }
    }
    const uint32_t previous = (o.id + o.n - 1) % o.n;
    std::vector<uint8_t> payload(o.bytes);
    for (uint32_t c = 0; c < (uint32_t)o.cycles; ++c) {
      rows.push_back({c});
      auto &r = rows.back();
      if (o.id == 0)
        for (int k = 0; k < o.bytes; ++k)
          payload[k] = sample(c, 0, k);
      uint64_t t0 = ns();
      if (o.id == 0) {
        for (auto &byte : payload)
          byte = uint8_t(byte + 1);
        net.send(DATA, c, payload.data());
      }
      const uint64_t waitLimit = o.id != 0 && c == 0
          ? 30000000000ULL : uint64_t(o.timeout * 1e6);
      while (true) {
        const auto now = ns();
        if (o.id != 0 && c == 0 && now - last > 100000000) {
          net.send(READY, 0);
          last = now;
        }
        if (now - t0 > waitLimit) {
          r.local = now - t0;
          r.global = o.id == 0 ? now - t0 : 0;
          throw std::runtime_error("Cycle timeout at " + std::to_string(c) +
                                   "; run aborted, incomplete cycle retained");
        }
        if (!net.receive(type, sender, cycle))
          continue;
        if (type != DATA || sender != previous)
          continue;
        if (cycle < c)
          continue;
        check(cycle == c, "Unexpected future ring cycle");
        const uint64_t receivedAt = ns();
        if (o.id == 0) {
          r.global = receivedAt - t0;
          r.local = r.global;
          for (int k = 0; k < o.bytes; ++k) {
            const auto byte = net.rx[H + k];
            check(byte == uint8_t(sample(c, 0, k) + o.n),
                  "Ring payload validation failed");
            r.sum += byte;
          }
        } else {
          std::memcpy(payload.data(), net.rx.data() + H, o.bytes);
          for (int k = 0; k < o.bytes; ++k) {
            check(payload[k] == uint8_t(sample(c, 0, k) + o.id),
                  "Incoming ring payload validation failed");
            payload[k] = uint8_t(payload[k] + 1);
            r.sum += payload[k];
          }
          net.send(DATA, c, payload.data());
          r.local = ns() - receivedAt;
        }
        r.ok = true;
        break;
      }
    }
    save(o, rows, true, "");
    return std::any_of(rows.begin(), rows.end(),
                       [&](auto &r) {
                         return (o.id == 0 ? r.global : r.local) > 200000;
                       })
               ? 2
               : 0;
  } catch (const std::exception &e) {
    if (configured) {
      try {
        save(o, rows, false, e.what());
      } catch (const std::exception &w) {
        std::cerr << w.what() << '\n';
      }
    } else
      std::cerr << e.what() << '\n';
    return 1;
  }
}
