#include "Remote.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <map>
#include <memory>

#include "Wire.h"

namespace {

const DWORD kRetryMs = 5000;     // between two attempts to connect
const DWORD kSilenceMs = 15000;  // an agent sends every second: after this long it is gone

struct Watch {
  int id = 0;
  std::wstring host;
  std::wstring port;
  void (*changed)(int, RemoteEvent) = nullptr;
  HANDLE quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  CRITICAL_SECTION lock;  // guards what follows
  RemoteData data;
  SOCKET socket = INVALID_SOCKET;

  Watch() { InitializeCriticalSection(&lock); }
  ~Watch() {
    DeleteCriticalSection(&lock);
    CloseHandle(quit);
  }
  Watch(const Watch&) = delete;
  Watch& operator=(const Watch&) = delete;

  bool quitting() const { return WaitForSingleObject(quit, 0) == WAIT_OBJECT_0; }
};

struct State {
  CRITICAL_SECTION lock;
  std::map<int, std::shared_ptr<Watch>> watches;
  int lastId = 0;
  bool started = false;  // Winsock
};

State& state() {
  static State* s = [] {
    State* fresh = new State;
    InitializeCriticalSection(&fresh->lock);
    return fresh;
  }();
  return *s;
}

// "host", "host:port", "[ipv6]:port"; an IPv6 address without brackets has no port.
void splitAddress(std::wstring address, std::wstring& host, std::wstring& port) {
  port = std::to_wstring(kWirePort);
  if (!address.empty() && address[0] == L'[') {
    const size_t close = address.find(L']');
    if (close != std::wstring::npos) {
      if (close + 2 < address.size() && address[close + 1] == L':') port = address.substr(close + 2);
      address = address.substr(1, close - 1);
    }
  } else {
    const size_t colon = address.find(L':');
    if (colon != std::wstring::npos && address.find(L':', colon + 1) == std::wstring::npos) {
      if (colon + 1 < address.size()) port = address.substr(colon + 1);
      address.resize(colon);
    }
  }
  host = std::move(address);
}

// The socket is kept in the Watch so that unwatchRemote can close it, which
// ends the connect or the recv the thread waits in.
void closeSocket(Watch& w) {
  EnterCriticalSection(&w.lock);
  if (w.socket != INVALID_SOCKET) closesocket(w.socket);
  w.socket = INVALID_SOCKET;
  LeaveCriticalSection(&w.lock);
}

SOCKET connectTo(Watch& w) {
  ADDRINFOW hints{};
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  ADDRINFOW* list = nullptr;
  if (GetAddrInfoW(w.host.c_str(), w.port.c_str(), &hints, &list) != 0) return INVALID_SOCKET;

  SOCKET connected = INVALID_SOCKET;
  for (const ADDRINFOW* a = list; a && !w.quitting(); a = a->ai_next) {
    const SOCKET s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s == INVALID_SOCKET) continue;
    EnterCriticalSection(&w.lock);
    w.socket = s;
    LeaveCriticalSection(&w.lock);
    if (!w.quitting() && connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) == 0) {
      connected = s;
      break;
    }
    closeSocket(w);
  }
  FreeAddrInfoW(list);
  return connected;
}

// Returns false if the other end is not an agent.
bool handleLine(Watch& w, std::string& line, bool& greeted) {
  if (!line.empty() && line.back() == '\r') line.pop_back();
  WireData read;
  const WireLine kind = wireRead(line, read);
  if (!greeted && kind != WireLine::Hello) return false;

  RemoteEvent what;
  EnterCriticalSection(&w.lock);
  switch (kind) {
    case WireLine::Hello:
      greeted = true;
      w.data.connected = true;
      w.data.host = std::move(read.host);
      what = RemoteEvent::Connection;
      break;
    case WireLine::Memory:  // the sample it belongs to follows
      w.data.sample.memory = std::move(read.memory);
      LeaveCriticalSection(&w.lock);
      return true;
    case WireLine::Sample:
      read.sample.memory = std::move(w.data.sample.memory);
      w.data.sample = std::move(read.sample);
      w.data.haveSample = true;
      what = RemoteEvent::Sample;
      break;
    case WireLine::Asleep:  // the drives it belongs to follow
      w.data.asleep = std::move(read.asleep);
      LeaveCriticalSection(&w.lock);
      return true;
    case WireLine::Heat:  // the same
      w.data.heat = std::move(read.heat);
      LeaveCriticalSection(&w.lock);
      return true;
    case WireLine::Drives:
      for (DriveInfo& drive : read.drives) {
        drive.asleep = w.data.asleep.find(drive.letter) != std::wstring::npos;
        for (const auto& [letter, heat] : w.data.heat)
          if (letter == drive.letter) drive.heat = heat;
      }
      w.data.drives = std::move(read.drives);
      w.data.haveDrives = true;
      what = RemoteEvent::Drives;
      break;
    case WireLine::Disks:
      w.data.disks = std::move(read.disks);
      what = RemoteEvent::Disks;
      break;
    case WireLine::Network:
      w.data.network = std::move(read.network);
      w.data.haveNetwork = true;
      what = RemoteEvent::Network;
      break;
    default:  // a kind of line a later agent sends
      LeaveCriticalSection(&w.lock);
      return true;
  }
  LeaveCriticalSection(&w.lock);
  w.changed(w.id, what);
  return true;
}

void readFrom(Watch& w, SOCKET s) {
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&kSilenceMs), sizeof(kSilenceMs));
  std::string pending;
  char buffer[4096];
  bool greeted = false;
  bool good = true;
  while (good) {
    const int got = recv(s, buffer, sizeof(buffer), 0);
    if (got <= 0) break;
    pending.append(buffer, static_cast<size_t>(got));

    size_t start = 0;
    for (;;) {
      const size_t end = pending.find('\n', start);
      if (end == std::string::npos) break;
      std::string line = pending.substr(start, end - start);
      start = end + 1;
      if (!handleLine(w, line, greeted)) {
        good = false;
        break;
      }
    }
    pending.erase(0, start);
    if (pending.size() > kWireMaxLine) good = false;
  }
}

DWORD WINAPI watcher(void* parameter) {
  // The thread's own reference: the Watch lives until the thread has left it.
  const std::unique_ptr<std::shared_ptr<Watch>> holder(static_cast<std::shared_ptr<Watch>*>(parameter));
  Watch& w = **holder;

  while (!w.quitting()) {
    const SOCKET s = connectTo(w);
    if (s != INVALID_SOCKET) {
      readFrom(w, s);
      closeSocket(w);

      EnterCriticalSection(&w.lock);
      const bool was = w.data.connected;
      const std::wstring host = std::move(w.data.host);
      w.data = RemoteData{};
      w.data.host = host;  // the name stays known
      LeaveCriticalSection(&w.lock);
      if (was) w.changed(w.id, RemoteEvent::Connection);
    }
    WaitForSingleObject(w.quit, kRetryMs);
  }
  return 0;
}

}  // namespace

int watchRemote(const std::wstring& address, void (*changed)(int id, RemoteEvent what)) {
  State& s = state();
  auto watch = std::make_shared<Watch>();
  splitAddress(address, watch->host, watch->port);
  watch->changed = changed;

  EnterCriticalSection(&s.lock);
  if (!s.started) {
    WSADATA data;
    s.started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }
  watch->id = ++s.lastId;
  s.watches[watch->id] = watch;
  LeaveCriticalSection(&s.lock);

  auto* forThread = new std::shared_ptr<Watch>(watch);
  if (HANDLE thread = CreateThread(nullptr, 0, watcher, forThread, 0, nullptr))
    CloseHandle(thread);
  else
    delete forThread;  // stays listed, and offline
  return watch->id;
}

void unwatchRemote(int id) {
  State& s = state();
  std::shared_ptr<Watch> watch;
  EnterCriticalSection(&s.lock);
  const auto found = s.watches.find(id);
  if (found != s.watches.end()) {
    watch = found->second;
    s.watches.erase(found);
  }
  LeaveCriticalSection(&s.lock);
  if (!watch) return;
  SetEvent(watch->quit);
  closeSocket(*watch);
}

bool readRemote(int id, RemoteData& out) {
  State& s = state();
  std::shared_ptr<Watch> watch;
  EnterCriticalSection(&s.lock);
  const auto found = s.watches.find(id);
  if (found != s.watches.end()) watch = found->second;
  LeaveCriticalSection(&s.lock);
  if (!watch) return false;

  EnterCriticalSection(&watch->lock);
  out = watch->data;
  LeaveCriticalSection(&watch->lock);
  return true;
}
