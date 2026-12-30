#include "Sampler.h"

#include <windows.h>
#include <winternl.h>

#include <algorithm>
#include <cwctype>

namespace {

const NTSTATUS kStatusInfoLengthMismatch = static_cast<NTSTATUS>(0xC0000004L);

// The start of SYSTEM_PROCESS_INFORMATION as ntdll fills it (x64). The SDK
// header hides most of these fields as "Reserved", so it is spelled out here.
struct ProcessInfo {
  ULONG NextEntryOffset;
  ULONG NumberOfThreads;
  LARGE_INTEGER WorkingSetPrivateSize;
  ULONG HardFaultCount;
  ULONG NumberOfThreadsHighWatermark;
  ULONGLONG CycleTime;
  LARGE_INTEGER CreateTime;
  LARGE_INTEGER UserTime;
  LARGE_INTEGER KernelTime;
  UNICODE_STRING ImageName;
  LONG BasePriority;
  HANDLE UniqueProcessId;
  HANDLE InheritedFromUniqueProcessId;
};

uint64_t toU64(const FILETIME& ft) {
  return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

bool endsWithExe(const std::wstring& s) {
  if (s.size() < 5) return false;
  const wchar_t* tail = s.c_str() + s.size() - 4;
  return tail[0] == L'.' && towlower(tail[1]) == L'e' && towlower(tail[2]) == L'x' &&
         towlower(tail[3]) == L'e';
}

const size_t kMaxGroups = 32;

struct Accum {
  std::wstring name;
  int count = 0;
  int64_t cpu = 0;
  uint32_t pid = 0;
  int64_t pidCpu = -1;
  uint64_t memory = 0;
  uint32_t memoryPid = 0;
  uint64_t memoryPidBytes = 0;
};

}  // namespace

Sampler::Sampler() {
  cpuCount_ = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
  if (cpuCount_ < 1) cpuCount_ = 1;
  buffer_.resize(512 * 1024);
}

bool Sampler::sample(Sample& out) {
  FILETIME idleFt, kernelFt, userFt;
  if (!GetSystemTimes(&idleFt, &kernelFt, &userFt)) return false;
  const uint64_t idle = toU64(idleFt);
  const uint64_t all = toU64(kernelFt) + toU64(userFt);  // kernel time includes idle

  ULONG needed = 0;
  NTSTATUS status;
  for (;;) {
    status = NtQuerySystemInformation(SystemProcessInformation, buffer_.data(),
                                      static_cast<ULONG>(buffer_.size()), &needed);
    if (status != kStatusInfoLengthMismatch) break;
    buffer_.resize(std::max<size_t>(needed, buffer_.size()) + 128 * 1024);
  }
  if (status < 0) return false;

  const uint64_t allDelta = all - prevBusyAndIdle_;
  const uint64_t idleDelta = idle - prevIdle_;

  std::unordered_map<uint32_t, Seen> current;
  current.reserve(previous_.size() + 64);
  std::unordered_map<std::wstring, Accum> byName;

  const unsigned char* p = buffer_.data();
  for (;;) {
    const ProcessInfo* pi = reinterpret_cast<const ProcessInfo*>(p);
    const uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pi->UniqueProcessId));
    if (pid != 0) {  // 0 is the idle process
      const int64_t cpu = pi->UserTime.QuadPart + pi->KernelTime.QuadPart;
      const int64_t created = pi->CreateTime.QuadPart;
      current[pid] = Seen{created, cpu};

      int64_t delta = 0;
      auto it = previous_.find(pid);
      if (it != previous_.end() && it->second.createTime == created) {
        delta = cpu - it->second.cpuTime;
      } else if (primed_) {
        delta = cpu;  // started since the last sample: all of its time is new
      }
      if (delta < 0) delta = 0;

      std::wstring name;
      if (pi->ImageName.Buffer && pi->ImageName.Length) {
        name.assign(pi->ImageName.Buffer, pi->ImageName.Length / sizeof(wchar_t));
        if (endsWithExe(name)) name.resize(name.size() - 4);
      } else {
        name = (pid == 4) ? L"System" : L"(unnamed)";
      }
      std::wstring key = name;
      for (wchar_t& c : key) c = static_cast<wchar_t>(towlower(c));

      Accum& a = byName[key];
      if (a.count == 0) a.name = std::move(name);
      a.count++;
      a.cpu += delta;
      if (delta > a.pidCpu) {
        a.pidCpu = delta;
        a.pid = pid;
      }
      const uint64_t bytes = static_cast<uint64_t>(std::max<int64_t>(pi->WorkingSetPrivateSize.QuadPart, 0));
      a.memory += bytes;
      if (bytes >= a.memoryPidBytes) {
        a.memoryPidBytes = bytes;
        a.memoryPid = pid;
      }
    }
    if (pi->NextEntryOffset == 0) break;
    p += pi->NextEntryOffset;
  }

  previous_.swap(current);
  prevIdle_ = idle;
  prevBusyAndIdle_ = all;

  if (!primed_) {
    primed_ = true;
    return false;
  }
  if (allDelta == 0) return false;

  out.cpuCount = cpuCount_;
  out.total = std::clamp(100.0 * static_cast<double>(allDelta - std::min(idleDelta, allDelta)) /
                             static_cast<double>(allDelta),
                         0.0, 100.0);
  out.groups.clear();
  out.memory = Memory{};
  MEMORYSTATUSEX ram{};
  ram.dwLength = sizeof(ram);
  if (GlobalMemoryStatusEx(&ram)) {
    out.memory.total = ram.ullTotalPhys;
    out.memory.used = ram.ullTotalPhys - std::min(ram.ullAvailPhys, ram.ullTotalPhys);
    out.memory.commitLimit = ram.ullTotalPageFile;
    out.memory.commitUsed = ram.ullTotalPageFile - std::min(ram.ullAvailPageFile, ram.ullTotalPageFile);
  }
  for (auto& [key, a] : byName) {
    if (a.memory > 0) {
      ProcGroup g;
      g.name = a.name;
      g.count = a.count;
      g.pid = a.memoryPid;
      g.bytes = a.memory;
      out.memory.groups.push_back(std::move(g));
    }
    if (a.cpu <= 0) continue;
    ProcGroup g;
    g.name = std::move(a.name);
    g.count = a.count;
    g.pid = a.pid;
    g.percent = std::min(100.0, 100.0 * static_cast<double>(a.cpu) / static_cast<double>(allDelta));
    out.groups.push_back(std::move(g));
  }
  std::sort(out.groups.begin(), out.groups.end(), [](const ProcGroup& a, const ProcGroup& b) {
    if (a.percent != b.percent) return a.percent > b.percent;
    return a.name < b.name;
  });
  if (out.groups.size() > kMaxGroups) out.groups.resize(kMaxGroups);
  std::vector<ProcGroup>& largest = out.memory.groups;
  std::sort(largest.begin(), largest.end(), [](const ProcGroup& a, const ProcGroup& b) {
    if (a.bytes != b.bytes) return a.bytes > b.bytes;
    return a.name < b.name;
  });
  if (largest.size() > kMaxGroups) largest.resize(kMaxGroups);
  return true;
}
