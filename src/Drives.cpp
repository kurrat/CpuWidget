#include "Drives.h"

#include <windows.h>
#include <wbemidl.h>
#include <winioctl.h>
#include <winnetwk.h>

#include <algorithm>
#include <cwchar>
#include <unordered_map>

namespace {

const DWORD kLocalMs = 15 * 1000;         // free space of local drives
const DWORD kNetworkMs = 2 * 60 * 1000;   // network drives: do not keep a server awake
const DWORD kHealthMs = 30 * 60 * 1000;   // health changes slowly and the query is not free
const DWORD kDetailsMs = 60 * 1000;       // temperature, wear and error counts of SSDs
// The same of hard disks. Asking may wake one that sleeps, or keep one from falling
// asleep, so one that is not in use is asked rarely and one that sleeps never.
const DWORD kSpinningMs = 5 * 60 * 1000;
const DWORD kSpinningIdleMs = 30 * 60 * 1000;
const DWORD kHealthRetryMs = 60 * 1000;   // after a failed query (WMI not up yet at logon)
const long kWmiTimeoutMs = 10 * 1000;

struct Disk {
  DriveHealth reported = DriveHealth::Unknown;  // by Windows
  DriveHealth measured = DriveHealth::Unknown;  // from the disk's own values
  std::wstring name;
  std::wstring problem;
  int temperature = -1;
  DriveHeat heat = DriveHeat::Normal;
  int lifeUsed = -1;
  bool spinning = false;
  ULONGLONG readAt = 0;    // when its own values were read, 0: not yet
  uint64_t transfers = 0;  // the reads and writes it had done by then

  DriveHealth health() const { return std::max(reported, measured); }
};
using DiskMap = std::unordered_map<uint32_t, Disk>;  // by disk number

struct State {
  CRITICAL_SECTION lock;
  std::vector<DriveInfo> drives;
  HANDLE thread = nullptr;
  HANDLE wake = nullptr;
  HANDLE quit = nullptr;
  volatile LONG active = 0;
  void (*changed)() = nullptr;
};

// Never freed: at exit the thread may still wait for a network drive.
State& state() {
  static State* s = [] {
    State* fresh = new State;
    InitializeCriticalSection(&fresh->lock);
    fresh->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    fresh->quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return fresh;
  }();
  return *s;
}

// ---------------------------------------------------------------- health (WMI)

struct Bstr {
  BSTR text;
  explicit Bstr(const wchar_t* s) : text(SysAllocString(s)) {}
  ~Bstr() { SysFreeString(text); }
  Bstr(const Bstr&) = delete;
  Bstr& operator=(const Bstr&) = delete;
};

bool readNumber(IWbemClassObject* object, const wchar_t* property, long& out) {
  VARIANT value;
  VariantInit(&value);
  bool ok = false;
  if (SUCCEEDED(object->Get(property, 0, &value, nullptr, nullptr))) {
    if (value.vt == VT_BSTR && value.bstrVal) {
      wchar_t* end = nullptr;
      out = wcstol(value.bstrVal, &end, 10);
      ok = end != value.bstrVal;
    } else if (value.vt != VT_NULL && value.vt != VT_EMPTY &&
               SUCCEEDED(VariantChangeType(&value, &value, 0, VT_I4))) {
      out = value.lVal;
      ok = true;
    }
  }
  VariantClear(&value);
  return ok;
}

std::wstring readText(IWbemClassObject* object, const wchar_t* property) {
  VARIANT value;
  VariantInit(&value);
  std::wstring text;
  if (SUCCEEDED(object->Get(property, 0, &value, nullptr, nullptr)) && value.vt == VT_BSTR &&
      value.bstrVal)
    text = value.bstrVal;
  VariantClear(&value);
  while (!text.empty() && text.back() == L' ') text.pop_back();
  const size_t start = text.find_first_not_of(L' ');
  return start == std::wstring::npos ? std::wstring() : text.substr(start);
}

DriveHealth toHealth(long status) {
  switch (status) {
    case 0: return DriveHealth::Healthy;
    case 1: return DriveHealth::Warning;
    case 2: return DriveHealth::Unhealthy;
    default: return DriveHealth::Unknown;
  }
}

// Runs one query and merges HealthStatus into `disks`, keeping the worse value.
bool queryClass(IWbemServices* services, const wchar_t* query, const wchar_t* numberProperty,
                DiskMap& disks) {
  const Bstr language(L"WQL");
  const Bstr text(query);
  IEnumWbemClassObject* rows = nullptr;
  if (FAILED(services->ExecQuery(language.text, text.text,
                                 WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr,
                                 &rows)))
    return false;

  bool complete = false;
  for (;;) {
    IWbemClassObject* object = nullptr;
    ULONG returned = 0;
    const HRESULT result = rows->Next(kWmiTimeoutMs, 1, &object, &returned);
    if (result != S_OK || returned == 0) {
      complete = result == S_FALSE;  // the end of the list, not a timeout or an error
      break;
    }
    long number = 0;
    long status = 0;
    if (readNumber(object, numberProperty, number) && number >= 0 &&
        readNumber(object, L"HealthStatus", status)) {
      Disk& disk = disks[static_cast<uint32_t>(number)];
      disk.reported = std::max(disk.reported, toHealth(status));
      if (disk.name.empty()) disk.name = readText(object, L"FriendlyName");
    }
    object->Release();
  }
  rows->Release();
  return complete;
}

// Health as the Windows storage service reports it, the source of "Drive health"
// in Settings and of Get-PhysicalDisk. Needs no admin rights.
bool queryHealth(DiskMap& disks) {
  disks.clear();
  IWbemLocator* locator = nullptr;
  if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator,
                              reinterpret_cast<void**>(&locator))))
    return false;

  bool ok = false;
  IWbemServices* services = nullptr;
  const Bstr path(L"ROOT\\Microsoft\\Windows\\Storage");
  if (SUCCEEDED(locator->ConnectServer(path.text, nullptr, nullptr, nullptr, 0, nullptr, nullptr,
                                       &services))) {
    CoSetProxyBlanket(services, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    // MSFT_Disk: every disk Windows sees, also a Storage Spaces virtual disk.
    // MSFT_PhysicalDisk: the hardware, where a predicted failure shows up.
    ok = queryClass(services, L"SELECT Number, HealthStatus, FriendlyName FROM MSFT_Disk",
                    L"Number", disks);
    ok = queryClass(services,
                    L"SELECT DeviceId, HealthStatus, FriendlyName FROM MSFT_PhysicalDisk",
                    L"DeviceId", disks) &&
         ok;
    services->Release();
  }
  locator->Release();
  return ok;
}

// ---------------------------------------------------------------- the disk's own values

// These requests need no access rights on the disk, so no admin rights either.

void addProblem(Disk& disk, DriveHealth level, const wchar_t* text, unsigned long long count = 0) {
  disk.measured = std::max(disk.measured, level);
  if (!disk.problem.empty()) disk.problem += L", ";
  disk.problem += text;
  if (count) disk.problem += L": " + std::to_wstring(count);
}

// NVMe: the SMART / health log page, the same for every make.
bool readNvme(HANDLE device, Disk& disk) {
  const DWORD kLogSize = 512;
  unsigned char buffer[FIELD_OFFSET(STORAGE_PROPERTY_QUERY, AdditionalParameters) +
                       sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + kLogSize] = {};
  auto* query = reinterpret_cast<STORAGE_PROPERTY_QUERY*>(buffer);
  query->PropertyId = StorageDeviceProtocolSpecificProperty;
  query->QueryType = PropertyStandardQuery;
  auto* request = reinterpret_cast<STORAGE_PROTOCOL_SPECIFIC_DATA*>(query->AdditionalParameters);
  request->ProtocolType = ProtocolTypeNvme;
  request->DataType = NVMeDataTypeLogPage;
  request->ProtocolDataRequestValue = 2;  // SMART / health information
  request->ProtocolDataOffset = sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
  request->ProtocolDataLength = kLogSize;

  DWORD bytes = 0;
  if (!DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, buffer, sizeof(buffer), buffer,
                       sizeof(buffer), &bytes, nullptr))
    return false;
  const auto* answer = reinterpret_cast<const STORAGE_PROTOCOL_DATA_DESCRIPTOR*>(buffer);
  const STORAGE_PROTOCOL_SPECIFIC_DATA& data = answer->ProtocolSpecificData;
  const size_t start = FIELD_OFFSET(STORAGE_PROTOCOL_DATA_DESCRIPTOR, ProtocolSpecificData) +
                       static_cast<size_t>(data.ProtocolDataOffset);
  if (data.ProtocolDataLength < kLogSize || start + kLogSize > sizeof(buffer)) return false;
  const unsigned char* log = buffer + start;

  const unsigned critical = log[0];
  const int kelvin = log[1] | (log[2] << 8);
  const unsigned spare = log[3];
  const unsigned spareThreshold = log[4];
  const unsigned used = log[5];
  unsigned long long mediaErrors = 0;  // 16 bytes; anything above the lower 8 is just "many"
  for (int i = 15; i >= 0; --i) {
    if (i >= 8 && log[160 + i]) mediaErrors = ~0ull;
    if (i < 8 && mediaErrors != ~0ull) mediaErrors = (mediaErrors << 8) | log[160 + i];
  }

  disk.measured = DriveHealth::Healthy;
  if (kelvin > 0) disk.temperature = std::max(0, kelvin - 273);
  disk.lifeUsed = static_cast<int>(std::min(used, 100u));
  if (critical & 0x04) addProblem(disk, DriveHealth::Unhealthy, L"reliability degraded");
  if (critical & 0x08) addProblem(disk, DriveHealth::Unhealthy, L"read-only");
  if ((critical & 0x01) || spare < spareThreshold) addProblem(disk, DriveHealth::Warning, L"spare low");
  if (critical & 0x02) addProblem(disk, DriveHealth::Warning, L"too hot");
  if (critical & 0x10) addProblem(disk, DriveHealth::Warning, L"backup failed");
  if (mediaErrors) addProblem(disk, DriveHealth::Warning, L"media errors", mediaErrors);
  if (used >= 90) addProblem(disk, DriveHealth::Warning, L"worn out");
  return true;
}

// SATA: the SMART attributes, which come with the failure prediction.
bool readSmart(HANDLE device, Disk& disk) {
  STORAGE_PREDICT_FAILURE data{};
  DWORD bytes = 0;
  if (!DeviceIoControl(device, IOCTL_STORAGE_PREDICT_FAILURE, nullptr, 0, &data, sizeof(data),
                       &bytes, nullptr))
    return false;

  disk.measured = DriveHealth::Healthy;
  if (data.PredictFailure) addProblem(disk, DriveHealth::Unhealthy, L"failure predicted");

  unsigned long reallocated = 0, pending = 0, uncorrectable = 0;
  int temperature = -1, airflow = -1, lifeLeft = -1;
  for (int i = 0; i < 30; ++i) {
    // id, flags (2), current, worst, raw (6), reserved
    const unsigned char* attribute = data.VendorSpecific + 2 + i * 12;
    const unsigned char* raw = attribute + 5;
    const unsigned long count =
        raw[0] | (raw[1] << 8) | (raw[2] << 16) | (static_cast<unsigned long>(raw[3]) << 24);
    switch (attribute[0]) {
      case 5: reallocated = count; break;
      case 197: pending = count; break;
      case 198: uncorrectable = count; break;
      case 194: temperature = raw[0]; break;
      case 190: airflow = raw[0]; break;
      // Remaining life as the normalised value. Only the attributes whose meaning
      // the makers agree on; it is shown, but never a reason for a warning.
      case 177:  // Samsung: wear levelling count
      case 202:  // Micron, Crucial: percent lifetime remaining
      case 231:  // SSD life left
        if (lifeLeft < 0) lifeLeft = std::min<int>(attribute[3], 100);
        break;
    }
  }
  if (temperature <= 0) temperature = airflow;
  if (temperature > 0 && temperature < 125) disk.temperature = temperature;
  if (lifeLeft >= 0) disk.lifeUsed = 100 - lifeLeft;
  if (reallocated) addProblem(disk, DriveHealth::Warning, L"reallocated sectors", reallocated);
  if (pending) addProblem(disk, DriveHealth::Warning, L"pending sectors", pending);
  if (uncorrectable) addProblem(disk, DriveHealth::Warning, L"uncorrectable sectors", uncorrectable);
  return true;
}

// From which temperature on a disk is warm and hot, in degrees Celsius.
struct HeatLimits {
  int warm;
  int hot;
};

// `warning` and `critical` as the disk reports them; many report one or none. A
// disk whose two are the same would go straight to hot: warm starts below then.
HeatLimits heatLimits(int warning, int critical, HeatLimits usual) {
  auto sound = [](int value) { return value >= 40 && value <= 120; };
  HeatLimits limits = usual;
  if (sound(critical)) {
    limits.hot = critical;
    limits.warm = sound(warning) ? warning : critical - 10;
  } else if (sound(warning)) {
    limits.warm = warning;
    limits.hot = warning + 10;
  }
  limits.warm = std::min(limits.warm, limits.hot - 5);
  return limits;
}

bool isSpinning(HANDLE device) {
  STORAGE_PROPERTY_QUERY query{};
  query.PropertyId = StorageDeviceSeekPenaltyProperty;
  query.QueryType = PropertyStandardQuery;
  DEVICE_SEEK_PENALTY_DESCRIPTOR answer{};
  DWORD bytes = 0;
  return DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &answer, sizeof(answer),
                         &bytes, nullptr) &&
         answer.IncursSeekPenalty;
}

// The temperature, if it is not known yet, and what it means for this disk.
void readTemperature(HANDLE device, Disk& disk, HeatLimits usual) {
  STORAGE_PROPERTY_QUERY query{};
  query.PropertyId = StorageDeviceTemperatureProperty;
  query.QueryType = PropertyStandardQuery;
  union {
    STORAGE_TEMPERATURE_DATA_DESCRIPTOR descriptor;
    unsigned char raw[512];
  } answer{};
  DWORD bytes = 0;
  HeatLimits limits = usual;
  if (DeviceIoControl(device, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &answer,
                      sizeof(answer), &bytes, nullptr)) {
    const STORAGE_TEMPERATURE_DATA_DESCRIPTOR& data = answer.descriptor;
    if (disk.temperature < 0 && data.InfoCount > 0 && data.TemperatureInfo[0].Temperature > 0)
      disk.temperature = data.TemperatureInfo[0].Temperature;
    limits = heatLimits(data.WarningTemperature, data.CriticalTemperature, usual);
  }
  if (disk.temperature >= limits.hot)
    disk.heat = DriveHeat::Hot;
  else if (disk.temperature >= limits.warm)
    disk.heat = DriveHeat::Warm;
}

// Without access rights, which the requests here do not need.
HANDLE openDisk(uint32_t number) {
  wchar_t path[40];
  swprintf(path, 40, L"\\\\.\\PhysicalDrive%u", number);
  return CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
}

// Whether Windows has the disk switched on. This does not wake it.
bool isAwake(HANDLE device) {
  BOOL on = TRUE;
  return !GetDevicePowerState(device, &on) || on;
}

bool isAsleep(uint32_t number) {
  HANDLE device = openDisk(number);
  if (device == INVALID_HANDLE_VALUE) return false;
  const bool asleep = !isAwake(device);
  CloseHandle(device);
  return asleep;
}

// How many reads and writes there have been, from the counters of Windows.
uint64_t countTransfers(HANDLE device) {
  DISK_PERFORMANCE counters{};
  DWORD bytes = 0;
  if (!DeviceIoControl(device, IOCTL_DISK_PERFORMANCE, nullptr, 0, &counters, sizeof(counters), &bytes, nullptr))
    return 0;
  return static_cast<uint64_t>(counters.ReadCount) + counters.WriteCount;
}

// Is it time to read the values of this disk again?
bool detailsWanted(HANDLE device, const Disk& disk, bool asked) {
  if (!isAwake(device)) return false;
  if (asked || !disk.spinning || disk.readAt == 0) return true;
  const bool used = countTransfers(device) != disk.transfers;
  return GetTickCount64() - disk.readAt >= (used ? kSpinningMs : kSpinningIdleMs);
}

// Reads the disk's own values if it is time to; else those of the last time stay.
void readDetails(uint32_t number, Disk& disk, bool asked) {
  HANDLE device = openDisk(number);
  if (device == INVALID_HANDLE_VALUE) return;
  if (!detailsWanted(device, disk, asked)) {
    CloseHandle(device);
    return;
  }

  disk.measured = DriveHealth::Unknown;
  disk.problem.clear();
  disk.temperature = -1;
  disk.heat = DriveHeat::Normal;
  disk.lifeUsed = -1;
  disk.readAt = GetTickCount64();
  disk.transfers = countTransfers(device);
  disk.spinning = isSpinning(device);
  const bool nvme = readNvme(device, disk);
  if (!nvme) readSmart(device, disk);
  readTemperature(device, disk,
                  nvme ? HeatLimits{70, 80} : (disk.spinning ? HeatLimits{50, 60} : HeatLimits{60, 70}));
  CloseHandle(device);
}

// A new list from Windows: what is known of the same disks from their own values stays.
void takeOver(DiskMap& disks, DiskMap& fresh) {
  for (auto& [number, disk] : fresh) {
    const auto before = disks.find(number);
    if (before == disks.end() || before->second.name != disk.name) continue;
    const DriveHealth reported = disk.reported;
    disk = before->second;
    disk.reported = reported;
  }
  disks.swap(fresh);
}

// ---------------------------------------------------------------- drives

// Sets health and the rest from the disk the volume lies on; from the worst, if several.
void readDisks(DriveInfo& drive, const DiskMap& disks) {
  const wchar_t path[] = {L'\\', L'\\', L'.', L'\\', drive.letter, L':', 0};
  HANDLE volume = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
  if (volume == INVALID_HANDLE_VALUE) return;

  union {
    VOLUME_DISK_EXTENTS extents;
    unsigned char raw[sizeof(VOLUME_DISK_EXTENTS) + 15 * sizeof(DISK_EXTENT)];
  } buffer;
  DWORD bytes = 0;
  if (DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &buffer,
                      sizeof(buffer), &bytes, nullptr)) {
    for (DWORD i = 0; i < buffer.extents.NumberOfDiskExtents && i < 16; ++i) {
      const auto found = disks.find(buffer.extents.Extents[i].DiskNumber);
      if (found == disks.end()) continue;
      const Disk& disk = found->second;
      if (!drive.device.empty() && disk.health() <= drive.health) continue;
      drive.device = disk.name;
      drive.health = disk.health();
      drive.problem = disk.problem;
      drive.asleep = isAsleep(buffer.extents.Extents[i].DiskNumber);
      drive.temperature = drive.asleep ? -1 : disk.temperature;
      drive.heat = drive.asleep ? DriveHeat::Normal : disk.heat;
      drive.lifeUsed = disk.lifeUsed;
    }
  }
  CloseHandle(volume);
}

// False if the drive has no medium (an empty card reader).
bool readLocal(DriveInfo& drive, const DiskMap& disks) {
  const wchar_t root[] = {drive.letter, L':', L'\\', 0};
  ULARGE_INTEGER free{}, total{};
  if (!GetDiskFreeSpaceExW(root, &free, &total, nullptr)) return false;
  drive.free = free.QuadPart;
  drive.total = total.QuadPart;

  wchar_t label[MAX_PATH + 1] = L"";
  if (GetVolumeInformationW(root, label, ARRAYSIZE(label), nullptr, nullptr, nullptr, nullptr, 0))
    drive.label = label;
  readDisks(drive, disks);
  return true;
}

void readNetwork(DriveInfo& drive) {
  const wchar_t name[] = {drive.letter, L':', 0};
  wchar_t remote[1024] = L"";
  DWORD length = ARRAYSIZE(remote);
  if (WNetGetConnectionW(name, remote, &length) == NO_ERROR) {
    drive.device = remote;
    const size_t slash = drive.device.find_last_of(L'\\');
    drive.label = slash == std::wstring::npos ? drive.device : drive.device.substr(slash + 1);
  }

  const wchar_t root[] = {drive.letter, L':', L'\\', 0};
  ULARGE_INTEGER free{}, total{};
  drive.available = GetDiskFreeSpaceExW(root, &free, &total, nullptr) != 0;
  drive.free = drive.available ? free.QuadPart : 0;
  drive.total = drive.available ? total.QuadPart : 0;
}

void publish(const std::vector<DriveInfo>& list) {
  State& s = state();
  EnterCriticalSection(&s.lock);
  const bool differs = s.drives != list;
  if (differs) s.drives = list;
  void (*const changed)() = s.changed;
  LeaveCriticalSection(&s.lock);
  if (differs && changed && s.active) changed();
}

// `known` is the list of the scan before; network drives are taken from it
// unless they are due.
void scan(std::vector<DriveInfo>& known, const DiskMap& disks, bool networkDue) {
  std::vector<DriveInfo> list;
  std::vector<size_t> toAsk;   // network drives to ask, as indices into list
  std::vector<bool> isNew;     // per entry of list: a network drive not seen before

  const DWORD present = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    if (!(present & (1u << i))) continue;
    DriveInfo drive;
    drive.letter = static_cast<wchar_t>(L'A' + i);
    const wchar_t root[] = {drive.letter, L':', L'\\', 0};
    const UINT type = GetDriveTypeW(root);

    if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK) {
      if (!readLocal(drive, disks)) continue;
      list.push_back(std::move(drive));
      isNew.push_back(false);
    } else if (type == DRIVE_REMOTE) {
      drive.network = true;
      const auto before = std::find_if(known.begin(), known.end(), [&](const DriveInfo& d) {
        return d.letter == drive.letter && d.network;
      });
      const bool seen = before != known.end();
      if (seen) drive = *before;
      if (!seen || networkDue) toAsk.push_back(list.size());
      list.push_back(std::move(drive));
      isNew.push_back(!seen);
    }
  }

  if (!toAsk.empty()) {
    // The local drives first: the network may take its time.
    std::vector<DriveInfo> early;
    for (size_t i = 0; i < list.size(); ++i)
      if (!isNew[i]) early.push_back(list[i]);
    publish(early);
    for (size_t index : toAsk) readNetwork(list[index]);
  }
  publish(list);
  known = std::move(list);
}

DWORD WINAPI worker(void*) {
  State& s = state();
  SetThreadErrorMode(SEM_FAILCRITICALERRORS, nullptr);  // no "insert a disk" boxes
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  if (com)
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
                         RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);

  DiskMap disks;
  std::vector<DriveInfo> known;
  ULONGLONG healthDue = 0;
  ULONGLONG detailsDue = 0;
  ULONGLONG networkDue = 0;
  bool asked = true;  // the first round asks everything
  const HANDLE events[] = {s.quit, s.wake};

  for (;;) {
    if (!s.active) {
      const DWORD woke = WaitForMultipleObjects(2, events, FALSE, INFINITE);
      if (woke != WAIT_OBJECT_0 + 1) break;
      asked = true;
      continue;
    }

    ULONGLONG now = GetTickCount64();
    if (asked || now >= healthDue) {
      DiskMap fresh;
      const bool ok = com && queryHealth(fresh);
      if (ok) {
        takeOver(disks, fresh);
        detailsDue = 0;  // new entries have none yet
      }
      healthDue = GetTickCount64() + (ok ? kHealthMs : kHealthRetryMs);
    }
    if (asked || GetTickCount64() >= detailsDue) {
      for (auto& [number, disk] : disks) readDetails(number, disk, asked);
      detailsDue = GetTickCount64() + kDetailsMs;
    }
    now = GetTickCount64();
    const bool network = asked || now >= networkDue;
    if (network) networkDue = now + kNetworkMs;
    scan(known, disks, network);

    const DWORD woke = WaitForMultipleObjects(2, events, FALSE, kLocalMs);
    if (woke == WAIT_OBJECT_0) break;
    asked = woke == WAIT_OBJECT_0 + 1;
  }

  if (com) CoUninitialize();
  return 0;
}

}  // namespace

void startDriveMonitor(void (*changed)()) {
  State& s = state();
  EnterCriticalSection(&s.lock);
  s.changed = changed;
  LeaveCriticalSection(&s.lock);
  InterlockedExchange(&s.active, 1);
  if (!s.thread) s.thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
  SetEvent(s.wake);
}

void stopDriveMonitor(bool exiting) {
  State& s = state();
  InterlockedExchange(&s.active, 0);
  if (exiting && s.thread) {
    SetEvent(s.quit);
    WaitForSingleObject(s.thread, 300);  // not longer: it may hang in a network call
  }
}

void refreshDrives() {
  State& s = state();
  if (s.active) SetEvent(s.wake);
}

std::vector<DriveInfo> currentDrives() {
  State& s = state();
  EnterCriticalSection(&s.lock);
  std::vector<DriveInfo> copy = s.drives;
  LeaveCriticalSection(&s.lock);
  return copy;
}

std::wstring localLetters(const std::vector<DriveInfo>& drives) {
  std::wstring letters;
  for (const DriveInfo& drive : drives)
    if (!drive.network) letters += drive.letter;
  return letters;
}
