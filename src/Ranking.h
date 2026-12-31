// Ranking — the order of the CPU rows, made calm enough to read. No UI.
// The rows go by a running average of the load, not by the load of the moment.
#pragma once

#include <cstdint>
#include <vector>

#include "Sampler.h"

struct RankedGroup {
  ProcGroup group;       // with the load of the latest sample; without a pid while it is idle
  bool idle = false;     // used no CPU in the latest sample
  double average = 0;    // percent, what the order goes by
  uint64_t activeAt = 0;  // when it last used any CPU, in milliseconds
  uint64_t busyAt = 0;    // when it last used more than next to nothing
};

class Ranking {
 public:
  // Takes the groups of a new sample. `now` in milliseconds.
  void update(const std::vector<ProcGroup>& groups, uint64_t now);
  void clear();

  const std::vector<RankedGroup>& rows() const { return rows_; }

 private:
  std::vector<RankedGroup> rows_;
  uint64_t updated_ = 0;
};
