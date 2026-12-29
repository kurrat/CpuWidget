// Sampler — measures total CPU load and per-process-name CPU use. No UI.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct ProcGroup {
  std::wstring name;   // image name without ".exe"
  int count = 0;       // running processes of that name
  uint32_t pid = 0;    // the busiest process of that name
  double percent = 0;  // share of the whole machine's CPU, 0..100
  // The exe's file description. Not filled by the Sampler: CpuWidgetAgent adds it
  // before it sends a sample, so only the groups of another PC have one.
  std::wstring description;
};

struct Sample {
  double total = 0;               // whole machine, 0..100
  int cpuCount = 1;               // logical processors
  std::vector<ProcGroup> groups;  // busiest first, only groups that used CPU
};

class Sampler {
 public:
  Sampler();

  // Takes a snapshot and reports the use since the previous call.
  // Returns false on the first call (nothing to compare with) or on failure.
  bool sample(Sample& out);

 private:
  struct Seen {
    int64_t createTime;
    int64_t cpuTime;
  };

  std::vector<unsigned char> buffer_;
  std::unordered_map<uint32_t, Seen> previous_;
  uint64_t prevIdle_ = 0;
  uint64_t prevBusyAndIdle_ = 0;
  int cpuCount_ = 1;
  bool primed_ = false;
};
