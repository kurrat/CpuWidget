#include "Activity.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <winioctl.h>

#include <algorithm>
#include <chrono>

namespace {

const int64_t kSearchUs = 5 * 1000 * 1000;  // the whole list of interfaces is slow to get
const size_t kMaxInterfaces = 16;

int64_t nowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

double perSecond(uint64_t now, uint64_t before, double seconds) {
  return now > before ? static_cast<double>(now - before) / seconds : 0.0;  // a counter may restart
}

// Needs no access rights on the volume, so no admin rights either. The handle
// is not kept: an open one could stand in the way of removing a stick.
bool readCounters(wchar_t letter, DISK_PERFORMANCE& out) {
  const wchar_t path[] = {L'\\', L'\\', L'.', L'\\', letter, L':', 0};
  HANDLE volume = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
  if (volume == INVALID_HANDLE_VALUE) return false;
  DWORD bytes = 0;
  const BOOL ok =
      DeviceIoControl(volume, IOCTL_DISK_PERFORMANCE, nullptr, 0, &out, sizeof(out), &bytes, nullptr);
  CloseHandle(volume);
  return ok != 0;
}

bool hasIp(const NET_LUID& luid) {
  for (const ADDRESS_FAMILY family : {AF_INET, AF_INET6}) {
    MIB_IPINTERFACE_ROW row;
    InitializeIpInterfaceEntry(&row);
    row.Family = family;
    row.InterfaceLuid = luid;
    if (GetIpInterfaceEntry(&row) == NO_ERROR) return true;
  }
  return false;
}

bool connected(const MIB_IF_ROW2& row) {
  // WAN miniports are always "up", but without a speed.
  return row.OperStatus == IfOperStatusUp && row.ReceiveLinkSpeed != 0;
}

// Windows lists each interface several times, once per filter driver on it, and
// also the inside of virtual switches. Those are told by having neither hardware
// nor an IP interface.
bool wanted(const MIB_IF_ROW2& row) {
  if (!connected(row) || row.InterfaceAndOperStatusFlags.FilterInterface ||
      row.Type == IF_TYPE_SOFTWARE_LOOPBACK)
    return false;
  return row.InterfaceAndOperStatusFlags.HardwareInterface || hasIp(row.InterfaceLuid);
}

}  // namespace

std::vector<DiskRate> DiskActivity::sample(const std::wstring& letters) {
  std::vector<DiskRate> rates;
  std::unordered_map<wchar_t, Seen> current;
  for (const wchar_t letter : letters) {
    DISK_PERFORMANCE counters{};
    if (!readCounters(letter, counters)) continue;
    const Seen now{counters.BytesRead.QuadPart, counters.BytesWritten.QuadPart, counters.IdleTime.QuadPart,
                   counters.QueryTime.QuadPart};
    current[letter] = now;

    const auto found = previous_.find(letter);
    if (found == previous_.end() || now.time <= found->second.time) continue;
    const Seen& before = found->second;
    const double elapsed = static_cast<double>(now.time - before.time);
    DiskRate rate;
    rate.letter = letter;
    rate.read = perSecond(static_cast<uint64_t>(now.read), static_cast<uint64_t>(before.read), elapsed / 1e7);
    rate.written =
        perSecond(static_cast<uint64_t>(now.written), static_cast<uint64_t>(before.written), elapsed / 1e7);
    rate.busy = std::clamp(100.0 - 100.0 * static_cast<double>(now.idle - before.idle) / elapsed, 0.0, 100.0);
    rates.push_back(rate);
  }
  previous_.swap(current);
  return rates;
}

void NetActivity::findInterfaces() {
  searched_ = nowUs();
  MIB_IF_TABLE2* table = nullptr;
  if (GetIfTable2(&table) != NO_ERROR) return;

  std::vector<Interface> found;
  for (ULONG i = 0; i < table->NumEntries; ++i) {
    const MIB_IF_ROW2& row = table->Table[i];
    if (!wanted(row)) continue;
    Interface one{row.InterfaceLuid.Value, row.InterfaceAndOperStatusFlags.HardwareInterface != 0,
                  row.Alias, row.Description, 0, 0, 0};
    for (const Interface& known : interfaces_) {
      if (known.luid != one.luid) continue;
      one.received = known.received;
      one.sent = known.sent;
      one.time = known.time;
    }
    found.push_back(std::move(one));
  }
  FreeMibTable(table);

  std::sort(found.begin(), found.end(), [](const Interface& a, const Interface& b) {
    if (a.hardware != b.hardware) return a.hardware;
    return a.name < b.name;
  });
  if (found.size() > kMaxInterfaces) found.resize(kMaxInterfaces);
  interfaces_ = std::move(found);
}

std::vector<NetRate> NetActivity::sample() {
  if (searched_ == 0 || nowUs() - searched_ >= kSearchUs) findInterfaces();

  std::vector<NetRate> rates;
  for (Interface& one : interfaces_) {
    MIB_IF_ROW2 row{};
    row.InterfaceLuid.Value = one.luid;
    if (GetIfEntry2(&row) != NO_ERROR || !connected(row)) {
      one.time = 0;
      continue;  // unplugged; findInterfaces drops it
    }
    const int64_t now = nowUs();
    NetRate rate;
    rate.name = one.name;
    rate.device = one.device;
    rate.speed = row.ReceiveLinkSpeed;
    if (one.time != 0 && now > one.time) {
      const double seconds = static_cast<double>(now - one.time) / 1e6;
      rate.received = perSecond(row.InOctets, one.received, seconds);
      rate.sent = perSecond(row.OutOctets, one.sent, seconds);
    }
    one.received = row.InOctets;
    one.sent = row.OutOctets;
    one.time = now;
    rates.push_back(std::move(rate));
  }
  return rates;
}
