#include "Ranking.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace {

const double kNextToNothing = 0.05;  // percent
const double kRecentMs = 10000;      // how far back the average reaches
// A load so far above the average is not a wobble: it counts sooner.
const double kJumpPoints = 5;        // percent
const double kJumpMs = 4000;

// Groups that come and go. A pause may last twice as long as is usual for the group.
const int kReturns = 3;               // so many make a rhythm
const uint64_t kPatienceMs = 3000;    // without a rhythm, and at least
const uint64_t kMaxPatienceMs = 27000;
const uint64_t kFarewellMs = 3000;    // how long an overdue group still keeps its row
const uint64_t kForgetMs = 5 * 60 * 1000;
const double kUsualPauses = 3;        // the longer average reaches back so many pauses
const double kMaxUsualMs = 25000;

// A group moves up past another only if its average is higher by both of these.
const double kLeadFactor = 1.5;
const double kLeadPoints = 0.1;  // percent

bool leads(const RankedGroup& a, const RankedGroup& b) {
  return a.average >= b.average * kLeadFactor && a.average - b.average >= kLeadPoints;
}

std::wstring keyOf(std::wstring name) {
  for (wchar_t& c : name) c = static_cast<wchar_t>(towlower(c));
  return name;
}

// Moves an average that reaches `span` back towards `value`.
void follow(double& average, double value, double elapsed, double span) {
  average += (1.0 - std::exp(-elapsed / span)) * (value - average);
}

}  // namespace

// `before`: the time of the sample before. If it happened then too, there was no pause.
void Ranking::Rhythm::happened(uint64_t now, uint64_t before) {
  const uint64_t since = now - last;
  if (last != 0 && last < before && since <= kMaxPatienceMs) {
    const double length = static_cast<double>(since);
    // Long pauses count more: the row should last through them.
    pause = returns == 0 ? length : pause + (length > pause ? 0.5 : 0.2) * (length - pause);
    returns = std::min(returns + 1, kReturns);
  }
  last = now;
}

bool Ranking::Rhythm::known() const { return returns >= kReturns; }

uint64_t Ranking::Rhythm::patience() const {
  return known() ? std::clamp(static_cast<uint64_t>(2 * pause), kPatienceMs, kMaxPatienceMs) : kPatienceMs;
}

void Ranking::clear() {
  rows_.clear();
  habits_.clear();
  updated_ = 0;
}

void Ranking::update(const std::vector<ProcGroup>& groups, uint64_t now) {
  const bool first = rows_.empty();
  const double elapsed = static_cast<double>(now - updated_);

  for (RankedGroup& row : rows_) {
    row.group.percent = 0;
    row.group.pid = 0;  // the process may be gone and its number in use by another
  }
  for (const ProcGroup& group : groups) {
    const std::wstring key = keyOf(group.name);
    Habit& habit = habits_[key];
    habit.active.happened(now, updated_);
    if (group.percent >= kNextToNothing || habit.busy.last == 0) habit.busy.happened(now, updated_);

    auto row = std::find_if(rows_.begin(), rows_.end(),
                            [&](const RankedGroup& r) { return keyOf(r.group.name) == key; });
    if (row == rows_.end()) {
      row = rows_.insert(rows_.end(), RankedGroup{});
      if (first) row->recent = row->usual = group.percent;
    }
    row->group = group;
  }
  updated_ = now;

  std::erase_if(rows_, [&](RankedGroup& row) {
    const Habit& habit = habits_[keyOf(row.group.name)];
    const uint64_t patience = habit.active.patience();
    const uint64_t pause = now - habit.active.last;
    row.overdue = pause >= patience;

    const double load = row.group.percent;
    follow(row.recent, load, elapsed, load - row.recent >= kJumpPoints ? kJumpMs : kRecentMs);
    follow(row.usual, load, elapsed, std::clamp(kUsualPauses * habit.busy.pause, kRecentMs, kMaxUsualMs));
    // One that has finished does not stay on top until its average is down, also if it still ticks over.
    if (now - habit.busy.last >= habit.busy.patience()) row.recent = row.usual = load;
    row.average = habit.busy.known() ? std::max(row.recent, row.usual) : row.recent;
    return pause >= patience + kFarewellMs;
  });
  std::erase_if(habits_, [&](const auto& entry) { return now - entry.second.active.last >= kForgetMs; });

  // Each moves up to above the first one it leads, and otherwise keeps its place.
  for (size_t i = 1; i < rows_.size(); ++i) {
    const auto row = rows_.begin() + static_cast<std::ptrdiff_t>(i);
    const auto above = std::find_if(rows_.begin(), row, [&](const RankedGroup& r) { return leads(*row, r); });
    std::rotate(above, row, row + 1);
  }
}
