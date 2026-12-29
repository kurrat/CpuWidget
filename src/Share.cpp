#include "Share.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <vector>

namespace {

const size_t kMaxClients = 8;

struct State {
  CRITICAL_SECTION lock;
  SOCKET listener = INVALID_SOCKET;
  HANDLE thread = nullptr;
  volatile LONG quitting = 0;
  std::vector<SOCKET> clients;
  std::string hello;
  std::string drives;  // the latest line of that kind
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
    const SOCKET client = accept(s.listener, nullptr, nullptr);
    if (s.quitting) {
      if (client != INVALID_SOCKET) closesocket(client);
      break;
    }
    if (client == INVALID_SOCKET) {
      Sleep(200);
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

bool startSharing(int port, const std::string& hello) {
  State& s = state();
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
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
