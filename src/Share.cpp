#include "Share.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include <cstring>
#include <cwchar>
#include <vector>

namespace {

const size_t kMaxClients = 8;
const ULONGLONG kLookupMs = 60000;  // how long names and this PC's networks are taken as known

// An address with the number of leading bits that count. IPv4 is kept the way
// a socket for both families reports it: as ::ffff:a.b.c.d.
struct Net {
  unsigned char bytes[16] = {};
  int bits = 128;

  bool holds(const Net& address) const {
    const int whole = bits / 8;
    if (memcmp(bytes, address.bytes, static_cast<size_t>(whole)) != 0) return false;
    if (bits % 8 == 0) return true;
    const unsigned char mask = static_cast<unsigned char>(0xFF << (8 - bits % 8));
    return (bytes[whole] & mask) == (address.bytes[whole] & mask);
  }
};

Net toNet(const in_addr& address) {
  Net net;
  net.bytes[10] = net.bytes[11] = 0xFF;
  memcpy(net.bytes + 12, &address, 4);
  return net;
}

Net toNet(const in6_addr& address) {
  Net net;
  memcpy(net.bytes, &address, 16);
  return net;
}

bool toNet(const sockaddr* address, Net& out) {
  if (address->sa_family == AF_INET) {
    out = toNet(reinterpret_cast<const sockaddr_in*>(address)->sin_addr);
    return true;
  }
  if (address->sa_family == AF_INET6) {
    out = toNet(reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr);
    return true;
  }
  return false;
}

// "192.168.1.20", "192.168.1.0/24", "fd00::/8". False: not an address.
bool parseNet(std::wstring text, Net& out) {
  int length = -1;
  const size_t slash = text.find(L'/');
  if (slash != std::wstring::npos) {
    const std::wstring digits = text.substr(slash + 1);
    if (digits.empty() || digits.size() > 3 || digits.find_first_not_of(L"0123456789") != std::wstring::npos)
      return false;
    length = _wtoi(digits.c_str());
    text.resize(slash);
  }
  in_addr v4{};
  if (InetPtonW(AF_INET, text.c_str(), &v4) == 1) {
    if (length > 32) return false;
    out = toNet(v4);
    out.bits = 96 + (length < 0 ? 32 : length);
    return true;
  }
  in6_addr v6{};
  if (InetPtonW(AF_INET6, text.c_str(), &v6) == 1) {
    if (length > 128) return false;
    out = toNet(v6);
    out.bits = length < 0 ? 128 : length;
    return true;
  }
  return false;
}

struct AllowList {
  bool any = false;
  bool localSubnet = false;
  std::vector<Net> nets;
  std::vector<std::wstring> netTexts;  // the same as they were written
  std::vector<std::wstring> names;

  // What the names and "LocalSubnet" stand for at the moment.
  std::vector<Net> lookedUp;
  ULONGLONG lookedUpAt = 0;
  bool haveLookedUp = false;
};

bool parseAllowList(const std::wstring& list, AllowList& out) {
  out = AllowList{};
  size_t start = 0;
  for (;;) {
    const size_t comma = list.find(L',', start);
    const std::wstring entry = list.substr(start, comma == std::wstring::npos ? comma : comma - start);
    Net net;
    if (entry.empty()) {
      return false;
    } else if (_wcsicmp(entry.c_str(), L"any") == 0) {
      out.any = true;
    } else if (_wcsicmp(entry.c_str(), L"LocalSubnet") == 0) {
      out.localSubnet = true;
    } else if (parseNet(entry, net)) {
      out.nets.push_back(net);
      out.netTexts.push_back(entry);
    } else {
      // The name of a PC: letters, digits, dots, hyphens. Nothing else, as the
      // list also travels on the command line of the service.
      for (const wchar_t c : entry) {
        const bool fine = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
                          c == L'.' || c == L'-' || c == L'_';
        if (!fine) return false;
      }
      out.names.push_back(entry);
    }
    if (comma == std::wstring::npos) return true;
    start = comma + 1;
  }
}

// The networks this PC is in, from its adapters that are up.
void addLocalSubnets(std::vector<Net>& nets) {
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG size = 16 * 1024;
  std::vector<unsigned char> buffer;
  ULONG result;
  do {
    buffer.resize(size);
    result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                  reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
  } while (result == ERROR_BUFFER_OVERFLOW);
  if (result != NO_ERROR) return;

  for (const IP_ADAPTER_ADDRESSES* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data());
       adapter; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp) continue;
    for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress; unicast;
         unicast = unicast->Next) {
      Net net;
      if (!toNet(unicast->Address.lpSockaddr, net)) continue;
      const bool v4 = unicast->Address.lpSockaddr->sa_family == AF_INET;
      const int length = unicast->OnLinkPrefixLength;
      if (length > (v4 ? 32 : 128)) continue;
      net.bits = (v4 ? 96 : 0) + length;
      nets.push_back(net);
    }
  }
}

// The addresses a name stands for now. They are asked from the name, never the
// name from the address of the one who connects: that answer would be his.
void addAddressesOf(const std::wstring& name, std::vector<Net>& nets) {
  ADDRINFOW hints{};
  hints.ai_socktype = SOCK_STREAM;
  ADDRINFOW* list = nullptr;
  if (GetAddrInfoW(name.c_str(), nullptr, &hints, &list) != 0) return;
  for (const ADDRINFOW* a = list; a; a = a->ai_next) {
    Net net;
    if (toNet(a->ai_addr, net)) nets.push_back(net);
  }
  FreeAddrInfoW(list);
}

// Called on the accepting thread only.
bool allowed(AllowList& allow, const sockaddr* peer) {
  Net address;
  if (!toNet(peer, address)) return false;
  if (allow.any) return true;

  Net loopback4, loopback6;  // this PC itself
  parseNet(L"127.0.0.0/8", loopback4);
  parseNet(L"::1", loopback6);
  if (loopback4.holds(address) || loopback6.holds(address)) return true;

  for (const Net& net : allow.nets)
    if (net.holds(address)) return true;

  if (!allow.localSubnet && allow.names.empty()) return false;
  const ULONGLONG now = GetTickCount64();
  if (!allow.haveLookedUp || now - allow.lookedUpAt >= kLookupMs) {
    allow.lookedUp.clear();
    if (allow.localSubnet) addLocalSubnets(allow.lookedUp);
    for (const std::wstring& name : allow.names) addAddressesOf(name, allow.lookedUp);
    allow.lookedUpAt = GetTickCount64();
    allow.haveLookedUp = true;
  }
  for (const Net& net : allow.lookedUp)
    if (net.holds(address)) return true;
  return false;
}

struct State {
  CRITICAL_SECTION lock;
  SOCKET listener = INVALID_SOCKET;
  HANDLE thread = nullptr;
  volatile LONG quitting = 0;
  std::vector<SOCKET> clients;
  std::string hello;
  std::string drives;  // the latest line of that kind
  AllowList allow;     // used by the accepting thread only
};

State& state() {
  static State* s = [] {
    State* fresh = new State;
    InitializeCriticalSection(&fresh->lock);
    return fresh;
  }();
  return *s;
}

// The sockets do not block. A line is far smaller than a socket's buffer, so a
// client that cannot take all of it at once has stopped reading.
bool sendWhole(SOCKET client, const std::string& line) {
  return send(client, line.data(), static_cast<int>(line.size()), 0) == static_cast<int>(line.size());
}

void sendToAll(State& s, const std::string& line) {
  for (size_t i = 0; i < s.clients.size();) {
    if (sendWhole(s.clients[i], line)) {
      ++i;
    } else {
      closesocket(s.clients[i]);
      s.clients.erase(s.clients.begin() + static_cast<ptrdiff_t>(i));
    }
  }
}

// One socket for IPv4 and IPv6; IPv4 alone where the PC has no IPv6.
SOCKET openListener(int port) {
  SOCKET listener = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
  const BOOL on = TRUE;
  if (listener != INVALID_SOCKET) {
    const DWORD off = 0;
    setsockopt(listener, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof(off));
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_port = htons(static_cast<u_short>(port));
    if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
        listen(listener, 8) == 0)
      return listener;
    closesocket(listener);
  }

  listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) return INVALID_SOCKET;
  setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<u_short>(port));
  if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
      listen(listener, 8) == 0)
    return listener;
  closesocket(listener);
  return INVALID_SOCKET;
}

DWORD WINAPI acceptor(void*) {
  State& s = state();
  for (;;) {
    sockaddr_storage peer{};
    int peerSize = sizeof(peer);
    const SOCKET client = accept(s.listener, reinterpret_cast<sockaddr*>(&peer), &peerSize);
    if (s.quitting) {
      if (client != INVALID_SOCKET) closesocket(client);
      break;
    }
    if (client == INVALID_SOCKET) {
      Sleep(200);
      continue;
    }
    if (!allowed(s.allow, reinterpret_cast<const sockaddr*>(&peer))) {
      closesocket(client);
      continue;
    }
    u_long nonBlocking = 1;
    ioctlsocket(client, FIONBIO, &nonBlocking);

    EnterCriticalSection(&s.lock);
    if (s.clients.size() < kMaxClients && sendWhole(client, s.hello) &&
        (s.drives.empty() || sendWhole(client, s.drives)))
      s.clients.push_back(client);
    else
      closesocket(client);
    LeaveCriticalSection(&s.lock);
  }
  return 0;
}

}  // namespace

bool readAllowList(const std::wstring& list, std::wstring* firewall) {
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
  AllowList allow;
  const bool good = parseAllowList(list, allow);
  WSACleanup();
  if (!good) return false;
  if (!firewall) return true;

  if (allow.any) {
    *firewall = L"any";
    return true;
  }
  firewall->clear();
  for (const std::wstring& text : allow.netTexts) *firewall += (firewall->empty() ? L"" : L",") + text;
  if (allow.localSubnet || !allow.names.empty()) *firewall += firewall->empty() ? L"LocalSubnet" : L",LocalSubnet";
  return true;
}

bool startSharing(int port, const std::string& hello, const std::wstring& allow) {
  State& s = state();
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
  if (!parseAllowList(allow, s.allow)) {
    WSACleanup();
    return false;
  }
  s.listener = openListener(port);
  if (s.listener == INVALID_SOCKET) {
    WSACleanup();
    return false;
  }
  s.hello = hello;
  s.quitting = 0;
  s.thread = CreateThread(nullptr, 0, acceptor, nullptr, 0, nullptr);
  return true;
}

void stopSharing() {
  State& s = state();
  if (s.listener == INVALID_SOCKET) return;
  InterlockedExchange(&s.quitting, 1);
  closesocket(s.listener);  // ends the accept the thread waits in
  s.listener = INVALID_SOCKET;
  if (s.thread) {
    WaitForSingleObject(s.thread, 2000);
    CloseHandle(s.thread);
    s.thread = nullptr;
  }
  EnterCriticalSection(&s.lock);
  for (SOCKET client : s.clients) closesocket(client);
  s.clients.clear();
  LeaveCriticalSection(&s.lock);
  WSACleanup();
}

int sharingClients() {
  State& s = state();
  EnterCriticalSection(&s.lock);
  const int count = static_cast<int>(s.clients.size());
  LeaveCriticalSection(&s.lock);
  return count;
}

void shareLine(const std::string& line) {
  State& s = state();
  EnterCriticalSection(&s.lock);
  sendToAll(s, line);
  LeaveCriticalSection(&s.lock);
}

void shareDrives(const std::string& line) {
  State& s = state();
  EnterCriticalSection(&s.lock);
  s.drives = line;
  sendToAll(s, line);
  LeaveCriticalSection(&s.lock);
}
