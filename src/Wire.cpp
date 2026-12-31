#include "Wire.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

const size_t kMaxText = 260;   // characters of a name, on both ends
const size_t kMaxGroups = 64;
const size_t kMaxDrives = 26;
const size_t kMaxInterfaces = 32;
const double kMaxRate = 1e15;  // bytes per second

// ---------------------------------------------------------------- writing

void addText(std::string& line, const std::wstring& text) {
  line += '\t';
  if (text.empty()) return;
  std::wstring clean = text.substr(0, kMaxText);
  for (wchar_t& c : clean)
    if (c < 0x20 || c == 0x7F) c = L' ';  // a tab or a line end would break the line
  const int size = static_cast<int>(clean.size());
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, clean.data(), size, nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) return;
  const size_t at = line.size();
  line.resize(at + static_cast<size_t>(bytes));
  WideCharToMultiByte(CP_UTF8, 0, clean.data(), size, &line[at], bytes, nullptr, nullptr);
}

void addNumber(std::string& line, long long value) {
  char text[32];
  snprintf(text, sizeof(text), "\t%lld", value);
  line += text;
}

void addSize(std::string& line, uint64_t bytes) {
  addNumber(line, static_cast<long long>(std::min<uint64_t>(bytes, INT64_MAX)));
}

void addReal(std::string& line, double value) {
  char text[32];
  snprintf(text, sizeof(text), "\t%.2f", value);
  line += text;
}

// ---------------------------------------------------------------- reading

struct Fields {
  std::vector<std::string_view> list;
  size_t next = 1;  // the first field is the kind of line
  bool ok = true;   // false once a field was missing or not what it should be

  explicit Fields(std::string_view line) {
    for (;;) {
      const size_t tab = line.find('\t');
      list.push_back(line.substr(0, tab));
      if (tab == std::string_view::npos) break;
      line.remove_prefix(tab + 1);
    }
  }

  size_t left() const { return list.size() - next; }

  std::string_view take() {
    if (next >= list.size()) {
      ok = false;
      return {};
    }
    return list[next++];
  }

  std::wstring text() {
    const std::string_view field = take();
    if (field.empty()) return {};
    const int size = static_cast<int>(field.size());
    const int length = MultiByteToWideChar(CP_UTF8, 0, field.data(), size, nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, field.data(), size, result.data(), length);
    if (result.size() > kMaxText) result.resize(kMaxText);
    for (wchar_t& c : result)
      if (c < 0x20 || c == 0x7F) c = L' ';
    return result;
  }

  long long integer(long long lowest, long long highest) {
    const std::string field(take().substr(0, 30));
    char* end = nullptr;
    const long long value = strtoll(field.c_str(), &end, 10);
    if (end == field.c_str() || *end) ok = false;
    return std::clamp(value, lowest, highest);
  }

  uint64_t size() {
    const std::string field(take().substr(0, 30));
    char* end = nullptr;
    const uint64_t value = strtoull(field.c_str(), &end, 10);
    if (end == field.c_str() || *end || field[0] == '-') ok = false;
    return value;
  }

  // The letter of a drive; '?' if it is none.
  wchar_t letter() {
    const std::wstring field = text();
    if (field.size() == 1 && field[0] >= L'A' && field[0] <= L'Z') return field[0];
    ok = false;
    return L'?';
  }

  double real(double lowest, double highest) {
    const std::string field(take().substr(0, 30));
    char* end = nullptr;
    const double value = strtod(field.c_str(), &end);
    if (end == field.c_str() || *end || !(value >= lowest)) {  // also catches "nan"
      ok = false;
      return lowest;
    }
    return std::min(value, highest);
  }
};

}  // namespace

std::string wireHello(const std::wstring& host) {
  std::string line = "CPUWIDGET";
  addNumber(line, kWireVersion);
  addText(line, host);
  line += '\n';
  return line;
}

std::string wireSample(const Sample& sample) {
  std::string line = "C";
  addReal(line, sample.total);
  addNumber(line, sample.cpuCount);
  const size_t count = std::min(sample.groups.size(), kMaxGroups);
  for (size_t i = 0; i < count; ++i) {
    const ProcGroup& group = sample.groups[i];
    addText(line, group.name);
    addText(line, group.description);
    addNumber(line, group.count);
    addReal(line, group.percent);
  }
  line += '\n';
  return line;
}

std::string wireMemory(const Memory& memory) {
  std::string line = "M";
  addSize(line, memory.used);
  addSize(line, memory.total);
  addSize(line, memory.commitUsed);
  addSize(line, memory.commitLimit);
  const size_t count = std::min(memory.groups.size(), kMaxGroups);
  for (size_t i = 0; i < count; ++i) {
    const ProcGroup& group = memory.groups[i];
    addText(line, group.name);
    addText(line, group.description);
    addNumber(line, group.count);
    addSize(line, group.bytes);
  }
  line += '\n';
  return line;
}

std::string wireDrives(const std::vector<DriveInfo>& drives) {
  // What came later has lines of its own: in the line D it would confuse older widgets.
  const size_t count = std::min(drives.size(), kMaxDrives);
  std::string line = "S";
  for (size_t i = 0; i < count; ++i)
    if (drives[i].asleep) addText(line, std::wstring(1, drives[i].letter));
  line += "\nT";
  for (size_t i = 0; i < count; ++i) {
    addText(line, std::wstring(1, drives[i].letter));
    addNumber(line, static_cast<int>(drives[i].heat));
  }
  line += "\nD";
  for (size_t i = 0; i < count; ++i) {
    const DriveInfo& drive = drives[i];
    addText(line, std::wstring(1, drive.letter));
    addNumber(line, drive.network);
    addNumber(line, drive.available);
    addText(line, drive.label);
    addText(line, drive.device);
    addSize(line, drive.total);
    addSize(line, drive.free);
    addNumber(line, static_cast<int>(drive.health));
    addText(line, drive.problem);
    addNumber(line, drive.temperature);
    addNumber(line, drive.lifeUsed);
  }
  line += '\n';
  return line;
}

std::string wireDisks(const std::vector<DiskRate>& disks) {
  std::string line = "A";
  const size_t count = std::min(disks.size(), kMaxDrives);
  for (size_t i = 0; i < count; ++i) {
    addText(line, std::wstring(1, disks[i].letter));
    addReal(line, disks[i].read);
    addReal(line, disks[i].written);
    addReal(line, disks[i].busy);
  }
  line += '\n';
  return line;
}

std::string wireNetwork(const std::vector<NetRate>& network) {
  std::string line = "N";
  const size_t count = std::min(network.size(), kMaxInterfaces);
  for (size_t i = 0; i < count; ++i) {
    addText(line, network[i].name);
    addText(line, network[i].device);
    addSize(line, network[i].speed);
    addReal(line, network[i].received);
    addReal(line, network[i].sent);
  }
  line += '\n';
  return line;
}

WireLine wireRead(const std::string& line, WireData& into) {
  Fields fields(line);
  const std::string_view kind = fields.list[0];

  if (kind == "CPUWIDGET") {
    fields.integer(1, 1000000);  // the version: every one so far is read the same way
    std::wstring host = fields.text();
    if (!fields.ok) return WireLine::Unknown;
    into.host = std::move(host);
    return WireLine::Hello;
  }

  if (kind == "C") {
    Sample sample;
    sample.total = fields.real(0, 100);
    sample.cpuCount = static_cast<int>(fields.integer(1, 4096));
    while (fields.ok && fields.left() >= 4 && sample.groups.size() < kMaxGroups) {
      ProcGroup group;
      group.name = fields.text();
      group.description = fields.text();
      group.count = static_cast<int>(fields.integer(0, 1000000));
      group.percent = fields.real(0, 100);
      sample.groups.push_back(std::move(group));
    }
    if (!fields.ok) return WireLine::Unknown;
    into.sample = std::move(sample);
    return WireLine::Sample;
  }

  if (kind == "M") {
    Memory memory;
    memory.used = fields.size();
    memory.total = fields.size();
    memory.used = std::min(memory.used, memory.total);
    memory.commitUsed = fields.size();
    memory.commitLimit = fields.size();
    memory.commitUsed = std::min(memory.commitUsed, memory.commitLimit);
    while (fields.ok && fields.left() >= 4 && memory.groups.size() < kMaxGroups) {
      ProcGroup group;
      group.name = fields.text();
      group.description = fields.text();
      group.count = static_cast<int>(fields.integer(0, 1000000));
      group.bytes = std::min(fields.size(), memory.total);
      memory.groups.push_back(std::move(group));
    }
    if (!fields.ok) return WireLine::Unknown;
    into.memory = std::move(memory);
    return WireLine::Memory;
  }

  if (kind == "A") {
    std::vector<DiskRate> disks;
    while (fields.ok && fields.left() >= 4 && disks.size() < kMaxDrives) {
      DiskRate disk;
      disk.letter = fields.letter();
      disk.read = fields.real(0, kMaxRate);
      disk.written = fields.real(0, kMaxRate);
      disk.busy = fields.real(0, 100);
      disks.push_back(disk);
    }
    if (!fields.ok) return WireLine::Unknown;
    into.disks = std::move(disks);
    return WireLine::Disks;
  }

  if (kind == "N") {
    std::vector<NetRate> network;
    while (fields.ok && fields.left() >= 5 && network.size() < kMaxInterfaces) {
      NetRate one;
      one.name = fields.text();
      one.device = fields.text();
      one.speed = fields.size();
      one.received = fields.real(0, kMaxRate);
      one.sent = fields.real(0, kMaxRate);
      network.push_back(std::move(one));
    }
    if (!fields.ok) return WireLine::Unknown;
    into.network = std::move(network);
    return WireLine::Network;
  }

  if (kind == "S") {
    std::wstring asleep;
    while (fields.ok && fields.left() >= 1 && asleep.size() < kMaxDrives) asleep += fields.letter();
    if (!fields.ok) return WireLine::Unknown;
    into.asleep = std::move(asleep);
    return WireLine::Asleep;
  }

  if (kind == "T") {
    std::vector<std::pair<wchar_t, DriveHeat>> heat;
    while (fields.ok && fields.left() >= 2 && heat.size() < kMaxDrives) {
      const wchar_t letter = fields.letter();
      heat.emplace_back(letter, static_cast<DriveHeat>(fields.integer(0, 2)));
    }
    if (!fields.ok) return WireLine::Unknown;
    into.heat = std::move(heat);
    return WireLine::Heat;
  }

  if (kind == "D") {
    std::vector<DriveInfo> drives;
    while (fields.ok && fields.left() >= 11 && drives.size() < kMaxDrives) {
      DriveInfo drive;
      drive.letter = fields.letter();
      drive.network = fields.integer(0, 1) != 0;
      drive.available = fields.integer(0, 1) != 0;
      drive.label = fields.text();
      drive.device = fields.text();
      drive.total = fields.size();
      drive.free = fields.size();
      drive.health = static_cast<DriveHealth>(fields.integer(0, 3));
      drive.problem = fields.text();
      drive.temperature = static_cast<int>(fields.integer(-1, 200));
      drive.lifeUsed = static_cast<int>(fields.integer(-1, 100));
      drives.push_back(std::move(drive));
    }
    if (!fields.ok) return WireLine::Unknown;
    into.drives = std::move(drives);
    return WireLine::Drives;
  }

  return WireLine::Unknown;
}
