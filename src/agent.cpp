// CpuWidgetAgent — measures this PC and sends its CPU load, memory, drives and
// network activity to the CpuWidget of another PC. Meant to run as a Windows service on a PC nobody is
// logged on to; it installs and removes that service itself. No windows.

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

#include "Activity.h"
#include "Descriptions.h"
#include "Drives.h"
#include "Sampler.h"
#include "Share.h"
#include "Wire.h"
#include "version.h"

namespace {

const wchar_t kServiceName[] = L"CpuWidgetAgent";
const wchar_t kDisplayName[] = L"CpuWidget Agent";
const wchar_t kDescription[] =
    L"Sends the load, the state of the drives and the network activity of this PC to CpuWidget on other PCs.";
const wchar_t kAccount[] = L"NT AUTHORITY\\LocalService";  // it needs no rights
const wchar_t kRuleName[] = L"CpuWidget Agent";
const DWORD kIntervalMs = 1000;
const size_t kGroups = 12;  // the most rows a widget shows

int g_port = kWirePort;
std::wstring g_allow = L"LocalSubnet";     // who may connect, as given
std::wstring g_firewall = L"LocalSubnet";  // the same as a firewall rule takes it
HANDLE g_stop = nullptr;
SERVICE_STATUS_HANDLE g_statusHandle = nullptr;

// ---------------------------------------------------------------- console

void say(const std::wstring& text) {
  const std::wstring line = text + L"\r\n";
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0;
  DWORD written = 0;
  if (GetConsoleMode(out, &mode)) {
    WriteConsoleW(out, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
  } else {  // redirected into a file or a pipe
    const int size = static_cast<int>(line.size());
    std::string bytes(static_cast<size_t>(size) * 3, '\0');
    const int length = WideCharToMultiByte(CP_UTF8, 0, line.data(), size, bytes.data(),
                                           static_cast<int>(bytes.size()), nullptr, nullptr);
    WriteFile(out, bytes.data(), static_cast<DWORD>(std::max(length, 0)), &written, nullptr);
  }
}

// `what` and the text Windows has for the error; returns 1 for main to return.
int fail(const std::wstring& what, DWORD error = GetLastError()) {
  wchar_t text[400] = L"";
  FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text,
                 ARRAYSIZE(text), nullptr);
  std::wstring message = text;
  while (!message.empty() && message.back() <= L' ') message.pop_back();
  say(what + L": " + message + L" (" + std::to_wstring(error) + L")");
  if (error == ERROR_ACCESS_DENIED)
    say(L"Run this from a command prompt that was started with \"Run as administrator\".");
  return 1;
}

int usage() {
  say(L"CpuWidgetAgent " CPUWIDGET_VERSION
      L" - sends the load, the drives and the network activity of this PC to CpuWidget on other PCs.\n"
      L"\n"
      L"  CpuWidgetAgent install [--port N] [--allow ADDRESSES]\n"
      L"      Installs it as a service that starts with Windows, lets it through the\n"
      L"      firewall, and starts it. Needs a prompt run as administrator.\n"
      L"  CpuWidgetAgent uninstall\n"
      L"      Stops and removes the service and the firewall rule.\n"
      L"  CpuWidgetAgent run [--port N] [--allow ADDRESSES]\n"
      L"      Runs here until Ctrl+C, for a try without a service.\n"
      L"\n"
      L"  --port N           TCP port to listen on. Default " +
      std::to_wstring(kWirePort) +
      L".\n"
      L"  --allow ADDRESSES  Who may connect; everyone else is turned away, by the agent\n"
      L"                     and by the firewall rule. Entries separated by commas:\n"
      L"                     IP addresses, subnets (10.0.0.0/8), names of PCs,\n"
      L"                     LocalSubnet (the networks this PC is in) or any.\n"
      L"                     Default: LocalSubnet. Example: --allow 192.168.1.20,desk");
  return 2;
}

// ---------------------------------------------------------------- serving

// Called on the drive monitor's thread.
void drivesChanged() { shareDrives(wireDrives(currentDrives())); }

// The rows a widget can show, with the descriptions it cannot look up itself.
void prepare(std::vector<ProcGroup>& groups) {
  if (groups.size() > kGroups) groups.resize(kGroups);
  for (ProcGroup& group : groups) group.description = describeProcess(group.name, group.pid);
}

// Runs until g_stop is set. Nothing is measured while no widget is connected.
int serve() {
  wchar_t host[MAX_COMPUTERNAME_LENGTH + 1] = L"";
  DWORD length = ARRAYSIZE(host);
  if (!GetComputerNameW(host, &length)) wcscpy(host, L"?");
  if (!startSharing(g_port, wireHello(host), g_allow)) return 1;

  Sampler sampler;
  DiskActivity disks;
  NetActivity network;
  bool watched = false;
  while (WaitForSingleObject(g_stop, kIntervalMs) == WAIT_TIMEOUT) {
    Sample sample;
    if (sharingClients() == 0) {
      if (watched) stopDriveMonitor();
      watched = false;
      continue;
    }
    if (!watched) {  // the first widget has connected
      watched = true;
      sampler = Sampler();
      disks = DiskActivity();
      network = NetActivity();
      sampler.sample(sample);  // first snapshot: later ones are compared with it
      startDriveMonitor(drivesChanged);
      continue;
    }
    if (!sampler.sample(sample)) continue;
    prepare(sample.groups);
    prepare(sample.memory.groups);
    shareLine(wireMemory(sample.memory) + wireSample(sample) +
              wireDisks(disks.sample(localLetters(currentDrives()))) + wireNetwork(network.sample()));
  }

  stopDriveMonitor(true);
  stopSharing();
  return 0;
}

BOOL WINAPI onConsoleControl(DWORD) {
  SetEvent(g_stop);
  return TRUE;
}

int run() {
  SetConsoleCtrlHandler(onConsoleControl, TRUE);
  say(L"Listening on port " + std::to_wstring(g_port) + L" for " + g_allow + L". Ctrl+C ends it.");
  if (serve() != 0) {
    say(L"Cannot listen on port " + std::to_wstring(g_port) + L". Is the service running, or another program on that port?");
    return 1;
  }
  return 0;
}

// ---------------------------------------------------------------- service

void report(DWORD current, DWORD exitCode = NO_ERROR) {
  SERVICE_STATUS status{};
  status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  status.dwCurrentState = current;
  status.dwControlsAccepted = current == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
  status.dwWin32ExitCode = exitCode;
  status.dwWaitHint = current == SERVICE_STOP_PENDING ? 5000 : 0;
  SetServiceStatus(g_statusHandle, &status);
}

DWORD WINAPI onServiceControl(DWORD control, DWORD, void*, void*) {
  if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
    report(SERVICE_STOP_PENDING);
    SetEvent(g_stop);
  }
  return NO_ERROR;
}

void WINAPI serviceMain(DWORD, wchar_t**) {
  g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, onServiceControl, nullptr);
  if (!g_statusHandle) return;
  report(SERVICE_RUNNING);
  const int result = serve();
  report(SERVICE_STOPPED, result == 0 ? NO_ERROR : static_cast<DWORD>(ERROR_ADDRESS_ALREADY_ASSOCIATED));
}

// Started by the service manager.
int runService() {
  wchar_t name[ARRAYSIZE(kServiceName)];
  wcscpy(name, kServiceName);
  const SERVICE_TABLE_ENTRYW table[] = {{name, serviceMain}, {nullptr, nullptr}};
  if (StartServiceCtrlDispatcherW(table)) return 0;
  if (GetLastError() == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) return usage();  // started by hand
  return 1;
}

// ---------------------------------------------------------------- install

std::wstring exePath() {
  wchar_t path[MAX_PATH * 2];
  GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
  return path;
}

// Runs netsh with these arguments, without showing what it prints.
bool netsh(const std::wstring& arguments) {
  wchar_t system[MAX_PATH];
  GetSystemDirectoryW(system, ARRAYSIZE(system));
  std::wstring command = L"\"" + std::wstring(system) + L"\\netsh.exe\" " + arguments;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                      &startup, &process))
    return false;
  WaitForSingleObject(process.hProcess, 30000);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return code == 0;
}

bool removeFirewallRule() {
  return netsh(L"advfirewall firewall delete rule name=\"" + std::wstring(kRuleName) + L"\"");
}

bool addFirewallRule() {
  removeFirewallRule();  // one from an earlier install, with another port perhaps
  return netsh(L"advfirewall firewall add rule name=\"" + std::wstring(kRuleName) +
               L"\" dir=in action=allow protocol=TCP localport=" + std::to_wstring(g_port) +
               L" program=\"" + exePath() + L"\" remoteip=" + g_firewall + L" profile=any");
}

// Stops the service and waits until it has.
void stopService(SC_HANDLE service) {
  SERVICE_STATUS status{};
  ControlService(service, SERVICE_CONTROL_STOP, &status);
  for (int i = 0; i < 50; ++i) {
    if (!QueryServiceStatus(service, &status) || status.dwCurrentState == SERVICE_STOPPED) return;
    Sleep(200);
  }
}

int install() {
  const std::wstring command =
      L"\"" + exePath() + L"\" service --port " + std::to_wstring(g_port) + L" --allow " + g_allow;

  const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
  if (!manager) return fail(L"Cannot open the service manager");

  SC_HANDLE service =
      CreateServiceW(manager, kServiceName, kDisplayName, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                     SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, command.c_str(), nullptr, nullptr, nullptr,
                     kAccount, L"");
  if (!service && GetLastError() == ERROR_SERVICE_EXISTS) {  // installed before: bring it up to date
    service = OpenServiceW(manager, kServiceName, SERVICE_ALL_ACCESS);
    if (service) {
      stopService(service);
      if (!ChangeServiceConfigW(service, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                command.c_str(), nullptr, nullptr, nullptr, kAccount, L"", kDisplayName)) {
        const DWORD error = GetLastError();
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        return fail(L"Cannot change the service", error);
      }
    }
  }
  if (!service) {
    const DWORD error = GetLastError();
    CloseServiceHandle(manager);
    return fail(L"Cannot install the service", error);
  }

  wchar_t description[ARRAYSIZE(kDescription)];
  wcscpy(description, kDescription);
  SERVICE_DESCRIPTIONW describe{description};
  ChangeServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, &describe);

  // Should it ever crash: start again after a minute.
  SC_ACTION actions[] = {{SC_ACTION_RESTART, 60000}, {SC_ACTION_RESTART, 60000}, {SC_ACTION_RESTART, 60000}};
  SERVICE_FAILURE_ACTIONSW failure{};
  failure.dwResetPeriod = 24 * 60 * 60;
  failure.cActions = ARRAYSIZE(actions);
  failure.lpsaActions = actions;
  ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);
  say(L"Service \"" + std::wstring(kDisplayName) + L"\" installed. It starts with Windows.");
  say(L"It lets in: " + g_allow + L".");

  if (addFirewallRule())
    say(L"Firewall: TCP port " + std::to_wstring(g_port) + L" is open for " + g_firewall + L".");
  else
    say(L"The firewall rule could not be added. Allow incoming TCP port " + std::to_wstring(g_port) +
        L" for this program by hand.");

  int result = 0;
  if (StartServiceW(service, 0, nullptr)) {
    say(L"Service started. In CpuWidget on the other PC: menu > Remotes > Add, and enter this PC's name.");
  } else {
    const DWORD error = GetLastError();
    result = fail(L"The service is installed but does not start", error);
    if (error == ERROR_ACCESS_DENIED || error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
      say(L"It runs as \"Local Service\", which must be able to read this exe. A folder in a\n"
          L"user's profile will not do; C:\\Program Files\\CpuWidget will.");
  }
  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return result;
}

int uninstall() {
  const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) return fail(L"Cannot open the service manager");
  const SC_HANDLE service = OpenServiceW(manager, kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
  if (!service) {
    const DWORD error = GetLastError();
    CloseServiceHandle(manager);
    if (error != ERROR_SERVICE_DOES_NOT_EXIST) return fail(L"Cannot open the service", error);
    say(L"The service is not installed.");
    return 0;
  }

  stopService(service);
  int result = 0;
  if (DeleteService(service))
    say(L"Service removed.");
  else
    result = fail(L"Cannot remove the service");
  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  if (removeFirewallRule()) say(L"Firewall rule removed.");
  return result;
}

// Reads the options that follow the command. Returns false if one is wrong.
bool readOptions(int count, wchar_t** arguments) {
  for (int i = 2; i < count; ++i) {
    const std::wstring option = arguments[i];
    if (i + 1 >= count) return false;
    const std::wstring value = arguments[++i];
    if (option == L"--port") {
      g_port = _wtoi(value.c_str());
      if (g_port < 1 || g_port > 65535) return false;
    } else if (option == L"--allow") {
      if (!readAllowList(value, &g_firewall)) return false;
      g_allow = value;
    } else {
      return false;
    }
  }
  return true;
}

}  // namespace

int wmain(int count, wchar_t** arguments) {
  g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const std::wstring command = count > 1 ? arguments[1] : L"";
  if (!readOptions(count, arguments)) return usage();

  if (command == L"service") return runService();
  if (command == L"install") return install();
  if (command == L"uninstall") return uninstall();
  if (command == L"run") return run();
  return usage();
}
