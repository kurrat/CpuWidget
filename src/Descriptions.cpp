#include "Descriptions.h"

#include <windows.h>
#include <winternl.h>

#include <cwchar>
#include <unordered_map>
#include <vector>

namespace {

struct Entry {
  std::wstring text;
  int failures = 0;
  bool final = false;
};

// A process can exit before its path is read (short compiler runs), so a
// failed lookup is tried again a few times before the name is given up.
const int kMaxFailures = 3;

std::unordered_map<std::wstring, Entry> cache;

std::wstring imagePath(uint32_t pid) {
  wchar_t buffer[1024];
  if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    DWORD length = ARRAYSIZE(buffer);
    const BOOL ok = QueryFullProcessImageNameW(process, 0, buffer, &length);
    CloseHandle(process);
    if (ok && length) return std::wstring(buffer, length);
  }

  // Processes that refuse a handle: ask the system for the path by PID instead.
  // It comes as a device path (\Device\HarddiskVolume3\...).
  struct {
    HANDLE ProcessId;
    UNICODE_STRING ImageName;
  } info{};
  info.ProcessId = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(pid));
  info.ImageName.Buffer = buffer;
  info.ImageName.MaximumLength = sizeof(buffer);
  const NTSTATUS status =
      NtQuerySystemInformation(static_cast<SYSTEM_INFORMATION_CLASS>(88) /* SystemProcessIdInformation */,
                               &info, sizeof(info), nullptr);
  if (status >= 0 && info.ImageName.Length)
    return L"\\\\?\\GLOBALROOT" + std::wstring(buffer, info.ImageName.Length / sizeof(wchar_t));
  return {};
}

std::wstring fileDescription(const std::wstring& path) {
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
  if (!size) return {};
  std::vector<unsigned char> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};

  struct Translation {
    WORD language;
    WORD codePage;
  };
  Translation fallback{0x0409, 1200};
  Translation* translations = nullptr;
  UINT bytes = 0;
  if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation",
                      reinterpret_cast<void**>(&translations), &bytes) ||
      bytes < sizeof(Translation)) {
    translations = &fallback;
  }

  wchar_t query[80];
  swprintf(query, 80, L"\\StringFileInfo\\%04x%04x\\FileDescription", translations[0].language,
           translations[0].codePage);
  wchar_t* value = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(data.data(), query, reinterpret_cast<void**>(&value), &length) || !value)
    return {};

  std::wstring text(value);
  while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.pop_back();
  size_t start = 0;
  while (start < text.size() && text[start] == L' ') ++start;
  return text.substr(start);
}

}  // namespace

const std::wstring& describeProcess(const std::wstring& name, uint32_t pid) {
  if (cache.size() > 4000) cache.clear();
  Entry& entry = cache[name];
  if (entry.final || pid == 0) return entry.text;

  const std::wstring path = imagePath(pid);
  if (path.empty()) {
    if (++entry.failures >= kMaxFailures) entry.final = true;
    return entry.text;
  }
  entry.text = fileDescription(path);
  entry.final = true;
  return entry.text;
}
