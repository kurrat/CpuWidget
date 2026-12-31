// Ranking — the order of the CPU rows, made calm enough to read. No UI.
// The rows go by a running average of the load, not by the load of the moment, and
// a group that comes and goes in a rhythm keeps its row between two appearances.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "Sampler.h"

struct RankedGroup {
  ProcGroup group;       // with the load of the latest sample; without a pid while it uses no CPU
  bool overdue = false;  // has used no CPU for longer than is usual for it: probably finished
  double recent = 0;     // percent, average over a few seconds
  double usual = 0;      // percent, average over several of its appearances
  double average = 0;    // percent, what the order goes by: one of these two
};

class Ranking {
 public:
  // Takes the groups of a new sample. `now` in milliseconds.
  void update(const std::vector<ProcGroup>& groups, uint64_t now);
  void clear();

  const std::vector<RankedGroup>& rows() const { return rows_; }

 private:
  // When something happened last, and how long the pauses in between usually are.
  struct Rhythm {
    uint64_t last = 0;
    double pause = 0;  // milliseconds
    int returns = 0;

    void happened(uint64_t now, uint64_t before);
    bool known() const;
    uint64_t patience() const;  // how long a pause may last before it is overdue
  };
  struct Habit {
    Rhythm active;  // used any CPU
    Rhythm busy;    // used more than next to nothing
  };

  std::vector<RankedGroup> rows_;
  std::unordered_map<std::wstring, Habit> habits_;  // by name in lower case, also of groups without a row
  uint64_t updated_ = 0;
};
