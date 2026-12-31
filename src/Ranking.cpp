#include "Ranking.h"

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace {

const double kAverageMs = 5000;    // how far back the average reaches
const uint64_t kGraceMs = 3000;    // how long an idle group keeps its row
const double kNextToNothing = 0.05;  // percent
// A group moves up past another only if its average is higher by both of these.
const double kLeadFactor = 1.2;
const double kLeadPoints = 0.1;    // percent

bool leads(const RankedGroup& a, const RankedGroup& b) {
  return a.average >= b.average * kLeadFactor && a.average - b.average >= kLeadPoints;
}

}  // namespace

void Ranking::clear() {
  rows_.clear();
  updated_ = 0;
}

void Ranking::update(const std::vector<ProcGroup>& groups, uint64_t now) {
  const bool first = rows_.empty();
  const double weight = first ? 1.0 : 1.0 - std::exp(-static_cast<double>(now - updated_) / kAverageMs);
  updated_ = now;

  for (RankedGroup& row : rows_) {
    row.idle = true;
    row.group.percent = 0;
    row.group.pid = 0;  // the process may be gone and its number in use by another
  }
  for (const ProcGroup& group : groups) {
    auto row = std::find_if(rows_.begin(), rows_.end(), [&](const RankedGroup& r) {
      return _wcsicmp(r.group.name.c_str(), group.name.c_str()) == 0;
    });
    if (row == rows_.end()) {
      row = rows_.insert(rows_.end(), RankedGroup{});
      row->busyAt = now;
    }
    row->group = group;
    row->idle = false;
    row->activeAt = now;
    if (group.percent >= kNextToNothing) row->busyAt = now;
  }

  std::erase_if(rows_, [&](const RankedGroup& row) { return now - row.activeAt >= kGraceMs; });
  for (RankedGroup& row : rows_) {
    row.average += weight * (row.group.percent - row.average);
    // One that has finished but still ticks over does not stay on top until its average is down.
    if (now - row.busyAt >= kGraceMs) row.average = row.group.percent;
  }

  // Each moves up to above the first one it leads, and otherwise keeps its place.
  for (size_t i = 1; i < rows_.size(); ++i) {
    const auto row = rows_.begin() + static_cast<std::ptrdiff_t>(i);
    const auto above = std::find_if(rows_.begin(), row, [&](const RankedGroup& r) { return leads(*row, r); });
    std::rotate(above, row, row + 1);
  }
}
