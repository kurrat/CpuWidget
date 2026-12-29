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

std::string wireDrives(const std::vector<DriveInfo>& drives) {
  std::string line = "D";
  const size_t count = std::min(drives.size(), kMaxDrives);
  for (size_t i = 0; i < count; ++i) {
    const DriveInfo& drive = drives[i];
    addText(line, std::wstring(1, drive.letter));
    addNumber(line, drive.network);
    addNumber(line, drive.available);
    addText(line, drive.label);
    addText(line, drive.device);
    addNumber(line, static_cast<long long>(std::min<uint64_t>(drive.total, INT64_MAX)));
    addNumber(line, static_cast<long long>(std::min<uint64_t>(drive.free, INT64_MAX)));
    addNumber(line, static_cast<int>(drive.health));
    addText(line, drive.problem);
    addNumber(line, drive.temperature);
    addNumber(line, drive.lifeUsed);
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

  if (kind == "D") {
    std::vector<DriveInfo> drives;
    while (fields.ok && fields.left() >= 11 && drives.size() < kMaxDrives) {
      DriveInfo drive;
      const std::wstring letter = fields.text();
      if (letter.size() != 1 || letter[0] < L'A' || letter[0] > L'Z') fields.ok = false;
      drive.letter = letter.empty() ? L'?' : letter[0];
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
