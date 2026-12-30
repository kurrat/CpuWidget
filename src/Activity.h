// Activity — how much the drives and the network interfaces of this PC transfer. No UI.
// Both compare the system's counters with those of the call before. None of the
// calls touches a medium or the network, so they do not wait for either.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct DiskRate {
  wchar_t letter = 0;
  double read = 0;     // bytes per second
  double written = 0;
  double busy = 0;     // percent of the time in which a request was under way
};

struct NetRate {
  std::wstring name;    // "Ethernet 2", as in the network settings
  std::wstring device;  // the name of the hardware or the driver
  uint64_t speed = 0;   // of the link, bits per second
  double received = 0;  // bytes per second
  double sent = 0;
};

class DiskActivity {
 public:
  // The local drives with these letters. One that has no counters (a RAM disk),
  // or that was not there in the call before, is left out.
  std::vector<DiskRate> sample(const std::wstring& letters);

 private:
  struct Seen {
    int64_t read;
    int64_t written;
    int64_t idle;  // 100 ns
    int64_t time;
  };
  std::unordered_map<wchar_t, Seen> previous_;
};

class NetActivity {
 public:
  // The interfaces that are connected: network cards first, then virtual ones.
  std::vector<NetRate> sample();

 private:
  struct Interface {
    uint64_t luid;
    bool hardware;
    std::wstring name;
    std::wstring device;
    uint64_t received;
    uint64_t sent;
    int64_t time;  // when these were read, in microseconds; 0: not yet
  };
  void findInterfaces();

  std::vector<Interface> interfaces_;
  int64_t searched_ = 0;  // when findInterfaces last ran, 0: never
};
