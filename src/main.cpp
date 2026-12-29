// CpuWidget — tray icon + desktop widget showing CPU load and the busiest
// processes, grouped by name, and a second window with the drives and how full
// they are. The same two windows for each other PC that is watched.
// Windows, painting, tray, menu and settings.

#include <windows.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "Descriptions.h"
#include "Drives.h"
#include "Remote.h"
#include "Sampler.h"
#include "resource.h"
#include "version.h"

namespace {

const wchar_t kClassName[] = L"CpuWidgetWindow";
const wchar_t kRemoteClassName[] = L"CpuWidgetRemote";
const wchar_t kDrivesClassName[] = L"CpuWidgetDrives";
const wchar_t kAppName[] = L"CpuWidget";
const wchar_t kSection[] = L"CpuWidget";
const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const UINT kTrayMessage = WM_APP + 1;
const UINT kDrivesMessage = WM_APP + 2;  // the drive monitor has a new list
const UINT kRemoteMessage = WM_APP + 3;  // news of another PC; wParam: id, lParam: RemoteEvent
const UINT_PTR kTimerId = 1;
const size_t kHistory = 60;
const int kNoPosition = -100000;
const size_t kMaxRemotes = 8;

enum MenuId : UINT {
  IDM_SHOW = 100,
  IDM_DRIVES,
  IDM_DRIVEDETAILS,
  IDM_TOPMOST,
  IDM_CLICKTHROUGH,
  IDM_PERCORE,
  IDM_DESCRIPTIONS,
  IDM_NOTIFY,
  IDM_AUTOSTART,
  IDM_TASKMGR,
  IDM_RESETPOS,
  IDM_ADDREMOTE,
  IDM_EXIT,
  IDM_OPACITY = 200,     // + percent
  IDM_INTERVAL = 400,    // + index into kIntervals
  IDM_ROWS = 500,        // + row count
  IDM_REMOTEROWS = 600,  // + row count
  IDM_REMOTE = 1000,     // + 4 * index of the remote + RemoteAction
};

enum RemoteAction : UINT { kRemoteShow, kRemoteDrives, kRemoteRemove };

const int kIntervals[] = {500, 1000, 2000, 5000};
const wchar_t* const kIntervalNames[] = {L"0.5 s", L"1 s", L"2 s", L"5 s"};
const int kOpacities[] = {100, 90, 80, 70, 60, 50};
const int kRowChoices[] = {3, 5, 6, 8, 10, 12};
const int kRemoteRowChoices[] = {0, 3, 5, 6, 8, 10, 12};

// Colours (dark theme).
const COLORREF kBackground = RGB(28, 28, 30);
const COLORREF kPanel = RGB(38, 38, 42);
const COLORREF kFrame = RGB(62, 62, 68);
const COLORREF kText = RGB(232, 232, 236);
const COLORREF kTextDim = RGB(150, 150, 158);
const COLORREF kCalm = RGB(92, 200, 120);
const COLORREF kBusy = RGB(240, 190, 70);
const COLORREF kHot = RGB(245, 95, 95);

struct Settings {
  int x = kNoPosition;
  int y = kNoPosition;
  int visible = 1;
  int topmost = 1;
  int clickThrough = 0;
  int opacity = 92;       // percent
  int intervalMs = 1000;
  int rows = 6;
  int remoteRows = 3;     // rows of the CPU windows of other PCs
  int perCore = 0;        // show percentages with 100 % = one core
  int descriptions = 0;   // rows show the exe's file description instead of its name
  int notify = 0;         // tray notification on sustained load
  int alertPercent = 85;  // total load that counts as "high"
  int alertSeconds = 20;  // how long it must last
  int drives = 0;         // second window: drives and how full they are
  int driveDetails = 0;   // its rows show disk model, temperature and wear
  int drivesX = kNoPosition;
  int drivesY = kNoPosition;
};

struct Remote;

// A CPU window: the widget of this PC, or that of another one. Each can sit on
// its own monitor, so each has its DPI and its fonts.
struct CpuPanel {
  HWND hwnd = nullptr;
  Remote* remote = nullptr;  // null: this PC
  int* x = nullptr;          // where its position is kept
  int* y = nullptr;
  UINT dpi = 96;
  HFONT fontBig = nullptr;
  HFONT fontText = nullptr;

  Sample sample;
  bool haveSample = false;
  std::deque<double> history;

  ULONGLONG highSince = 0;  // tick when the load went over the threshold, 0 = not over
  bool alert = false;
  bool notified = false;

  bool pressed = false;  // left button went down on the window and has not moved far
  POINT pressPoint{};
};

// A drives window, of this PC or of another one.
struct DrivesPanel {
  HWND hwnd = nullptr;
  Remote* remote = nullptr;
  int* x = nullptr;
  int* y = nullptr;
  UINT dpi = 96;
  HFONT font = nullptr;

  std::vector<DriveInfo> drives;
  DriveHealth healthSeen[26] = {};  // per letter, what a notification last reported

  bool pressed = false;
  POINT pressPoint{};
};

// Another PC, on which CpuWidgetAgent runs.
struct Remote {
  std::wstring address;  // as entered: name or IP address, with ":port" if not the usual one
  std::wstring name;     // from the ini; shown instead of the name the PC gives itself
  int show = 1;          // its CPU window
  int drives = 1;        // its drives window
  int x = kNoPosition;
  int y = kNoPosition;
  int drivesX = kNoPosition;
  int drivesY = kNoPosition;

  int watch = 0;  // id of the connection, 0: not watched
  bool connected = false;
  std::wstring host;  // the name the PC gives itself, once it has answered

  CpuPanel cpu;
  DrivesPanel disks;
};

struct App {
  HINSTANCE instance = nullptr;
  HWND hwnd = nullptr;  // the main window: the CPU window of this PC
  HICON trayIcon = nullptr;
  UINT taskbarCreated = 0;
  std::wstring iniPath;
  std::wstring exePath;

  Settings settings;
  Sampler sampler;
  CpuPanel cpu;
  DrivesPanel disks;

  std::vector<std::unique_ptr<Remote>> remotes;
  size_t savedRemotes = 0;  // sections in the ini
  bool dialogOpen = false;
};

App g;

// ---------------------------------------------------------------- settings

int readInt(const wchar_t* key, int fallback, const wchar_t* section = kSection) {
  return static_cast<int>(GetPrivateProfileIntW(section, key, fallback, g.iniPath.c_str()));
}

void writeInt(const wchar_t* key, int value, const wchar_t* section = kSection) {
  wchar_t text[32];
  swprintf(text, 32, L"%d", value);
  WritePrivateProfileStringW(section, key, text, g.iniPath.c_str());
}

std::wstring readText(const wchar_t* key, const wchar_t* section) {
  wchar_t text[256];
  GetPrivateProfileStringW(section, key, L"", text, ARRAYSIZE(text), g.iniPath.c_str());
  return text;
}

// The other PCs have a section each: [Remote1], [Remote2], ...
std::wstring remoteSection(size_t index) { return L"Remote" + std::to_wstring(index + 1); }

void loadSettings() {
  Settings& s = g.settings;
  s.x = readInt(L"X", s.x);
  s.y = readInt(L"Y", s.y);
  s.visible = readInt(L"Visible", s.visible) != 0;
  s.topmost = readInt(L"AlwaysOnTop", s.topmost) != 0;
  s.clickThrough = readInt(L"ClickThrough", s.clickThrough) != 0;
  s.opacity = std::clamp(readInt(L"Opacity", s.opacity), 20, 100);
  s.intervalMs = std::clamp(readInt(L"IntervalMs", s.intervalMs), 250, 60000);
  s.rows = std::clamp(readInt(L"Rows", s.rows), 1, 20);
  s.remoteRows = std::clamp(readInt(L"RemoteRows", s.remoteRows), 0, 20);
  s.perCore = readInt(L"PercentOfOneCore", s.perCore) != 0;
  s.descriptions = readInt(L"ShowDescriptions", s.descriptions) != 0;
  s.notify = readInt(L"Notify", s.notify) != 0;
  s.alertPercent = std::clamp(readInt(L"AlertPercent", s.alertPercent), 1, 100);
  s.alertSeconds = std::clamp(readInt(L"AlertSeconds", s.alertSeconds), 1, 3600);
  s.drives = readInt(L"Drives", s.drives) != 0;
  s.driveDetails = readInt(L"DriveDetails", s.driveDetails) != 0;
  s.drivesX = readInt(L"DrivesX", s.drivesX);
  s.drivesY = readInt(L"DrivesY", s.drivesY);

  for (size_t i = 0; i < kMaxRemotes; ++i) {
    const std::wstring section = remoteSection(i);
    const std::wstring address = readText(L"Address", section.c_str());
    if (address.empty()) break;
    auto remote = std::make_unique<Remote>();
    remote->address = address;
    remote->name = readText(L"Name", section.c_str());
    remote->show = readInt(L"Show", 1, section.c_str()) != 0;
    remote->drives = readInt(L"Drives", 1, section.c_str()) != 0;
    remote->x = readInt(L"X", kNoPosition, section.c_str());
    remote->y = readInt(L"Y", kNoPosition, section.c_str());
    remote->drivesX = readInt(L"DrivesX", kNoPosition, section.c_str());
    remote->drivesY = readInt(L"DrivesY", kNoPosition, section.c_str());
    g.remotes.push_back(std::move(remote));
  }
  g.savedRemotes = g.remotes.size();
}

void saveSettings() {
  const Settings& s = g.settings;
  writeInt(L"X", s.x);
  writeInt(L"Y", s.y);
  writeInt(L"Visible", s.visible);
  writeInt(L"AlwaysOnTop", s.topmost);
  writeInt(L"ClickThrough", s.clickThrough);
  writeInt(L"Opacity", s.opacity);
  writeInt(L"IntervalMs", s.intervalMs);
  writeInt(L"Rows", s.rows);
  writeInt(L"RemoteRows", s.remoteRows);
  writeInt(L"PercentOfOneCore", s.perCore);
  writeInt(L"ShowDescriptions", s.descriptions);
  writeInt(L"Notify", s.notify);
  writeInt(L"AlertPercent", s.alertPercent);
  writeInt(L"AlertSeconds", s.alertSeconds);
  writeInt(L"Drives", s.drives);
  writeInt(L"DriveDetails", s.driveDetails);
  writeInt(L"DrivesX", s.drivesX);
  writeInt(L"DrivesY", s.drivesY);

  for (size_t i = 0; i < g.remotes.size(); ++i) {
    const Remote& remote = *g.remotes[i];
    const std::wstring section = remoteSection(i);
    WritePrivateProfileStringW(section.c_str(), L"Address", remote.address.c_str(), g.iniPath.c_str());
    WritePrivateProfileStringW(section.c_str(), L"Name", remote.name.c_str(), g.iniPath.c_str());
    writeInt(L"Show", remote.show, section.c_str());
    writeInt(L"Drives", remote.drives, section.c_str());
    writeInt(L"X", remote.x, section.c_str());
    writeInt(L"Y", remote.y, section.c_str());
    writeInt(L"DrivesX", remote.drivesX, section.c_str());
    writeInt(L"DrivesY", remote.drivesY, section.c_str());
  }
  for (size_t i = g.remotes.size(); i < g.savedRemotes; ++i)  // of remotes that were removed
    WritePrivateProfileStringW(remoteSection(i).c_str(), nullptr, nullptr, g.iniPath.c_str());
  g.savedRemotes = g.remotes.size();
}

bool autostartEnabled() {
  HKEY key;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
    return false;
  const bool found =
      RegQueryValueExW(key, kAppName, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
  RegCloseKey(key);
  return found;
}

void setAutostart(bool enable) {
  HKEY key;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
  if (enable) {
    const std::wstring command = L"\"" + g.exePath + L"\"";
    RegSetValueExW(key, kAppName, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                   static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteValueW(key, kAppName);
  }
  RegCloseKey(key);
}

// ---------------------------------------------------------------- helpers

int scale(UINT dpi, int dip) { return MulDiv(dip, static_cast<int>(dpi), 96); }

COLORREF blend(COLORREF a, COLORREF b, double amountOfA) {
  auto mix = [&](int ca, int cb) {
    return static_cast<int>(ca * amountOfA + cb * (1.0 - amountOfA) + 0.5);
  };
  return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)),
             mix(GetBValue(a), GetBValue(b)));
}

COLORREF loadColour(double percent) {
  if (percent >= 85) return kHot;
  if (percent >= 60) return kBusy;
  return kCalm;
}

void fillRect(HDC dc, const RECT& rc, COLORREF colour) {
  SetDCBrushColor(dc, colour);
  FillRect(dc, &rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// Formats a share of a whole machine with `cpuCount` processors, or of one core
// if that mode is on.
void formatPercent(wchar_t* out, size_t size, double percentOfMachine, int cpuCount) {
  double value = percentOfMachine;
  if (g.settings.perCore) value *= cpuCount;
  if (value < 9.95)
    swprintf(out, size, L"%.1f%%", value);
  else
    swprintf(out, size, L"%.0f%%", value);
}

// described: use the exe's file description where there is one (widget rows).
// remote: the group is of another PC, which has sent the description along.
std::wstring groupLabel(const ProcGroup& group, bool described = false, bool remote = false) {
  std::wstring label = group.name;
  if (described) {
    const std::wstring& description =
        remote ? group.description : describeProcess(group.name, group.pid);
    if (!description.empty()) label = description;
  }
  if (group.count > 1) {
    wchar_t count[24];
    swprintf(count, 24, L" \u00D7%d", group.count);
    label += count;
  }
  return label;
}

// What another PC is called in its windows, the menu and notifications.
std::wstring remoteTitle(const Remote& remote) {
  if (!remote.name.empty()) return remote.name;
  if (!remote.host.empty()) return remote.host;
  return remote.address;
}

// The line that names the PC in its windows.
std::wstring remoteHeading(const Remote& remote) {
  return remote.connected ? remoteTitle(remote) : remoteTitle(remote) + L" \u00B7 offline";
}

HFONT makeFont(int pixels, int weight) {
  return CreateFontW(-pixels, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                     L"Segoe UI");
}

void createFonts(CpuPanel& panel) {
  if (panel.fontBig) DeleteObject(panel.fontBig);
  if (panel.fontText) DeleteObject(panel.fontText);
  panel.fontBig = makeFont(scale(panel.dpi, 26), FW_SEMIBOLD);
  panel.fontText = makeFont(scale(panel.dpi, 13), FW_NORMAL);
}

void createFonts(DrivesPanel& panel) {
  if (panel.font) DeleteObject(panel.font);
  panel.font = makeFont(scale(panel.dpi, 13), FW_NORMAL);
}

void deleteFonts(CpuPanel& panel) {
  if (panel.fontBig) DeleteObject(panel.fontBig);
  if (panel.fontText) DeleteObject(panel.fontText);
  panel.fontBig = panel.fontText = nullptr;
}

void deleteFonts(DrivesPanel& panel) {
  if (panel.font) DeleteObject(panel.font);
  panel.font = nullptr;
}

int panelRows(const CpuPanel& panel) {
  return panel.remote ? g.settings.remoteRows : g.settings.rows;
}

int rowsTop(const CpuPanel& panel) { return scale(panel.dpi, 10) + scale(panel.dpi, 42); }

SIZE panelSize(const CpuPanel& panel) {
  const UINT dpi = panel.dpi;
  const int pad = scale(dpi, 10);
  const int rows = panelRows(panel);
  if (rows == 0) return SIZE{scale(dpi, 236), pad + scale(dpi, 34) + pad};  // number and graph only
  return SIZE{scale(dpi, 236), pad + scale(dpi, 42) + rows * scale(dpi, 20) + pad - scale(dpi, 2)};
}

// The drives window of another PC starts with a row that names the PC.
int titleRows(const DrivesPanel& panel) { return panel.remote ? 1 : 0; }

// Rows below the title: one per drive, or one that says the list is being read.
int driveRows(const DrivesPanel& panel) {
  if (!panel.drives.empty()) return static_cast<int>(panel.drives.size());
  return !panel.remote || panel.remote->connected ? 1 : 0;
}

// As wide as the widget.
SIZE panelSize(const DrivesPanel& panel) {
  const UINT dpi = panel.dpi;
  const int rows = titleRows(panel) + driveRows(panel);
  return SIZE{scale(dpi, 236), scale(dpi, 10) + rows * scale(dpi, 20) + scale(dpi, 10) - scale(dpi, 2)};
}

// The drive whose row is at this height of the drives window, or null.
const DriveInfo* driveAt(const DrivesPanel& panel, int y) {
  const int offset = y - scale(panel.dpi, 10) - titleRows(panel) * scale(panel.dpi, 20);
  if (offset < 0) return nullptr;
  const size_t index = static_cast<size_t>(offset / scale(panel.dpi, 20));
  return index < panel.drives.size() ? &panel.drives[index] : nullptr;
}

// Sizes as Explorer shows them: 1 GB is 1024 MB.
void formatBytes(wchar_t* out, size_t size, uint64_t bytes) {
  const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
  if (mb < 1000.0) {
    swprintf(out, size, L"%.0f MB", mb);
  } else if (mb < 1000.0 * 1024.0) {
    const double gb = mb / 1024.0;
    swprintf(out, size, gb < 9.95 ? L"%.1f GB" : L"%.0f GB", gb);
  } else {
    const double tb = mb / (1024.0 * 1024.0);
    swprintf(out, size, tb < 9.995 ? L"%.2f TB" : L"%.1f TB", tb);
  }
}

COLORREF fullColour(double percent) {
  if (percent >= 90) return kHot;  // where Explorer turns its bar red
  if (percent >= 75) return kBusy;
  return kCalm;
}

COLORREF healthColour(DriveHealth health) {
  switch (health) {
    case DriveHealth::Healthy: return kCalm;
    case DriveHealth::Warning: return kBusy;
    case DriveHealth::Unhealthy: return kHot;
    default: return kFrame;
  }
}

const wchar_t* healthName(DriveHealth health) {
  switch (health) {
    case DriveHealth::Healthy: return L"Healthy";
    case DriveHealth::Warning: return L"Warning";
    case DriveHealth::Unhealthy: return L"Unhealthy";
    default: return L"Unknown";
  }
}

// The right-hand text of a row while disk details are shown.
std::wstring driveDetailText(const DriveInfo& drive) {
  if (!drive.problem.empty()) return drive.problem;
  if (drive.health >= DriveHealth::Warning) return healthName(drive.health);
  std::wstring text;
  if (drive.temperature >= 0) text = std::to_wstring(drive.temperature) + L" \u00B0C";
  if (drive.lifeUsed >= 0) {
    if (!text.empty()) text += L" \u00B7 ";
    text += std::to_wstring(drive.lifeUsed) + L" % worn";
  }
  return text;
}

// Calls `action` with every window there is.
template <class Action>
void forEachWindow(Action action) {
  action(g.cpu.hwnd);
  action(g.disks.hwnd);
  for (const auto& remote : g.remotes) {
    action(remote->cpu.hwnd);
    action(remote->disks.hwnd);
  }
}

void repaintAll() {
  forEachWindow([](HWND hwnd) { InvalidateRect(hwnd, nullptr, FALSE); });
}

// ---------------------------------------------------------------- painting

void paintHistory(HDC dc, const RECT& area, COLORREF accent, const std::deque<double>& history) {
  fillRect(dc, area, kPanel);
  const int count = static_cast<int>(history.size());
  if (count < 2) return;

  const int width = area.right - area.left;
  const int height = area.bottom - area.top - 1;
  POINT points[kHistory + 2];
  const int first = static_cast<int>(kHistory) - count;  // newest value sits at the right edge
  for (int i = 0; i < count; ++i) {
    points[i].x = area.left + MulDiv(first + i, width - 1, static_cast<int>(kHistory) - 1);
    points[i].y = area.bottom - 1 - static_cast<int>(history[i] * height / 100.0 + 0.5);
  }
  points[count] = POINT{points[count - 1].x, area.bottom};
  points[count + 1] = POINT{points[0].x, area.bottom};

  HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
  SetDCBrushColor(dc, blend(accent, kPanel, 0.35));
  Polygon(dc, points, count + 2);

  SelectObject(dc, GetStockObject(DC_PEN));
  SetDCPenColor(dc, accent);
  Polyline(dc, points, count);
  SelectObject(dc, oldPen);
  SelectObject(dc, oldBrush);
}

void paint(const CpuPanel& panel, HDC target) {
  RECT client;
  GetClientRect(panel.hwnd, &client);
  const int width = client.right;
  const int height = client.bottom;
  const UINT dpi = panel.dpi;

  HDC dc = CreateCompatibleDC(target);
  HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
  HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
  SetBkMode(dc, TRANSPARENT);

  fillRect(dc, client, kBackground);
  SetDCBrushColor(dc, kFrame);
  FrameRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

  const int pad = scale(dpi, 10);
  const COLORREF accent = panel.alert ? kHot : loadColour(panel.sample.total);
  wchar_t text[64];

  // Total load, large.
  HGDIOBJ oldFont = SelectObject(dc, panel.fontBig);
  SetTextColor(dc, panel.haveSample ? accent : kTextDim);
  if (panel.haveSample)
    swprintf(text, 64, L"%.0f%%", panel.sample.total);
  else
    wcscpy(text, L"\u2013");
  RECT big{pad, pad - scale(dpi, 2), pad + scale(dpi, 76), pad + scale(dpi, 34)};
  DrawTextW(dc, text, -1, &big, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  // History graph. That of another PC has the PC's name in its top left corner.
  RECT graph{pad + scale(dpi, 80), pad, width - pad, pad + scale(dpi, 34)};
  paintHistory(dc, graph, accent, panel.history);
  SelectObject(dc, panel.fontText);
  if (panel.remote) {
    const std::wstring heading = remoteHeading(*panel.remote);
    RECT name{graph.left + scale(dpi, 5), graph.top + scale(dpi, 1), graph.right - scale(dpi, 4),
              graph.top + scale(dpi, 18)};
    SetTextColor(dc, panel.remote->connected ? kText : kTextDim);
    DrawTextW(dc, heading.c_str(), -1, &name,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }

  // Busiest groups.
  const int rowPitch = scale(dpi, 20);
  const int rowHeight = scale(dpi, 18);
  const int rows = panelRows(panel);
  int y = pad + scale(dpi, 42);
  for (int i = 0; i < rows; ++i, y += rowPitch) {
    if (!panel.haveSample || i >= static_cast<int>(panel.sample.groups.size())) continue;
    const ProcGroup& group = panel.sample.groups[i];
    RECT row{pad, y, width - pad, y + rowHeight};

    RECT bar = row;
    bar.right = row.left + static_cast<int>((row.right - row.left) * group.percent / 100.0 + 0.5);
    if (bar.right > bar.left) fillRect(dc, bar, blend(loadColour(group.percent), kBackground, 0.38));

    formatPercent(text, 64, group.percent, panel.sample.cpuCount);
    RECT value{row.right - scale(dpi, 56), row.top, row.right - scale(dpi, 5), row.bottom};
    SetTextColor(dc, kText);
    DrawTextW(dc, text, -1, &value, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    const std::wstring label = groupLabel(group, g.settings.descriptions != 0, panel.remote != nullptr);
    RECT name{row.left + scale(dpi, 5), row.top, value.left - scale(dpi, 4), row.bottom};
    DrawTextW(dc, label.c_str(), -1, &name,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }

  BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
  SelectObject(dc, oldFont);
  SelectObject(dc, oldBitmap);
  DeleteObject(bitmap);
  DeleteDC(dc);
}

void paint(const DrivesPanel& panel, HDC target) {
  RECT client;
  GetClientRect(panel.hwnd, &client);
  const int width = client.right;
  const int height = client.bottom;
  const UINT dpi = panel.dpi;

  HDC dc = CreateCompatibleDC(target);
  HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
  HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
  SetBkMode(dc, TRANSPARENT);

  fillRect(dc, client, kBackground);
  SetDCBrushColor(dc, kFrame);
  FrameRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

  HGDIOBJ oldFont = SelectObject(dc, panel.font);
  const int pad = scale(dpi, 10);
  const int rowPitch = scale(dpi, 20);
  const int rowHeight = scale(dpi, 18);
  const UINT format = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
  int y = pad;

  if (panel.remote) {  // which PC these drives are of
    const std::wstring heading = remoteHeading(*panel.remote);
    RECT row{pad + scale(dpi, 5), y, width - pad, y + rowHeight};
    SetTextColor(dc, panel.remote->connected ? kText : kTextDim);
    DrawTextW(dc, heading.c_str(), -1, &row, DT_LEFT | DT_END_ELLIPSIS | format);
    y += rowPitch;
  }

  if (panel.drives.empty() && driveRows(panel) > 0) {
    RECT row{pad, y, width - pad, y + rowHeight};
    SetTextColor(dc, kTextDim);
    DrawTextW(dc, L"Reading drives\u2026", -1, &row, DT_LEFT | format);
  }

  const bool details = g.settings.driveDetails != 0;
  for (const DriveInfo& drive : panel.drives) {
    RECT row{pad, y, width - pad, y + rowHeight};
    y += rowPitch;

    // Health: a strip at the left end of the row.
    RECT strip{row.left, row.top, row.left + scale(dpi, 3), row.bottom};
    fillRect(dc, strip, healthColour(drive.health));

    // A bar on a track: how full the drive is, or with details how worn the disk.
    RECT track{strip.right + scale(dpi, 2), row.top, row.right, row.bottom};
    fillRect(dc, track, kPanel);
    double level = -1;
    if (details)
      level = drive.lifeUsed;
    else if (drive.available && drive.total > 0)
      level = 100.0 * static_cast<double>(drive.total - std::min(drive.free, drive.total)) /
              static_cast<double>(drive.total);
    if (level >= 0) {
      RECT bar = track;
      bar.right = track.left + static_cast<int>((track.right - track.left) * level / 100.0 + 0.5);
      if (bar.right > bar.left) fillRect(dc, bar, blend(fullColour(level), kBackground, 0.38));
    }

    const bool unwell = drive.health >= DriveHealth::Warning;
    std::wstring text;
    if (!drive.available) {
      text = L"offline";
    } else if (details) {
      text = driveDetailText(drive);
    } else {
      wchar_t amount[32];
      formatBytes(amount, 32, drive.free);
      text = std::wstring(amount) + L" free";
    }
    SIZE extent{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
    const int widest = (track.right - track.left) * 6 / 10;  // leave room for the name
    RECT value{row.right - scale(dpi, 5) - std::min<int>(extent.cx, widest), row.top,
               row.right - scale(dpi, 5), row.bottom};
    SetTextColor(dc, !drive.available ? kTextDim
                                      : (details && unwell ? healthColour(drive.health) : kText));
    DrawTextW(dc, text.c_str(), -1, &value, DT_RIGHT | DT_END_ELLIPSIS | format);

    const std::wstring& what = details && !drive.device.empty() ? drive.device : drive.label;
    std::wstring label{drive.letter, L':'};
    if (!what.empty()) label += L"  " + what;
    SetTextColor(dc, unwell ? healthColour(drive.health)  // the name too: the strip is small
                            : (drive.available ? kText : kTextDim));
    RECT name{track.left + scale(dpi, 5), row.top, value.left - scale(dpi, 6), row.bottom};
    DrawTextW(dc, label.c_str(), -1, &name, DT_LEFT | DT_END_ELLIPSIS | format);
  }

  BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
  SelectObject(dc, oldFont);
  SelectObject(dc, oldBitmap);
  DeleteObject(bitmap);
  DeleteDC(dc);
}

// ---------------------------------------------------------------- tray

// Draws the tray icon: a dark tile with a bar as high as the load.
HICON makeTrayIcon(double percent, COLORREF colour) {
  const int size = GetSystemMetrics(SM_CXSMICON);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = size;
  info.bmiHeader.biHeight = -size;  // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  uint32_t* pixels = nullptr;
  HBITMAP colourBitmap =
      CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
  if (!colourBitmap || !pixels) return nullptr;

  auto argb = [](COLORREF c) {
    return 0xFF000000u | (static_cast<uint32_t>(GetRValue(c)) << 16) |
           (static_cast<uint32_t>(GetGValue(c)) << 8) | GetBValue(c);
  };
  const uint32_t frame = argb(RGB(120, 120, 128));
  const uint32_t back = argb(RGB(30, 30, 34));
  const uint32_t fill = argb(colour);
  const int inner = size - 2;
  int filled = static_cast<int>(percent * inner / 100.0 + 0.5);
  if (percent >= 1.0 && filled < 1) filled = 1;
  filled = std::clamp(filled, 0, inner);

  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      const bool edge = x == 0 || y == 0 || x == size - 1 || y == size - 1;
      const bool inBar = !edge && y >= size - 1 - filled;
      pixels[y * size + x] = edge ? frame : (inBar ? fill : back);
    }
  }

  std::string maskBits(static_cast<size_t>(((size + 15) / 16) * 2 * size), '\0');
  HBITMAP maskBitmap = CreateBitmap(size, size, 1, 1, maskBits.data());
  ICONINFO iconInfo{};
  iconInfo.fIcon = TRUE;
  iconInfo.hbmColor = colourBitmap;
  iconInfo.hbmMask = maskBitmap;
  HICON icon = CreateIconIndirect(&iconInfo);
  DeleteObject(colourBitmap);
  DeleteObject(maskBitmap);
  return icon;
}

// The tray icon and its tip are about this PC only.
void fillTrayData(NOTIFYICONDATAW& data) {
  data = NOTIFYICONDATAW{};
  data.cbSize = sizeof(data);
  data.hWnd = g.hwnd;
  data.uID = 1;
  data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  data.uCallbackMessage = kTrayMessage;
  data.hIcon = g.trayIcon;

  const Sample& sample = g.cpu.sample;
  std::wstring tip = kAppName;
  if (g.cpu.haveSample) {
    wchar_t line[96];
    swprintf(line, 96, L"CPU %.0f%%", sample.total);
    tip = line;
    for (size_t i = 0; i < sample.groups.size() && i < 3; ++i) {
      wchar_t value[24];
      formatPercent(value, 24, sample.groups[i].percent, sample.cpuCount);
      tip += L"\n" + groupLabel(sample.groups[i]) + L"  " + value;
    }
  }
  wcsncpy(data.szTip, tip.c_str(), ARRAYSIZE(data.szTip) - 1);
}

void updateTray(bool add) {
  HICON fresh = makeTrayIcon(g.cpu.haveSample ? g.cpu.sample.total : 0.0,
                             g.cpu.alert ? kHot : loadColour(g.cpu.sample.total));
  HICON stale = g.trayIcon;
  if (fresh) g.trayIcon = fresh;

  NOTIFYICONDATAW data;
  fillTrayData(data);
  if (add || !Shell_NotifyIconW(NIM_MODIFY, &data)) Shell_NotifyIconW(NIM_ADD, &data);
  if (fresh && stale) DestroyIcon(stale);
}

void removeTray() {
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = g.hwnd;
  data.uID = 1;
  Shell_NotifyIconW(NIM_DELETE, &data);
  if (g.trayIcon) DestroyIcon(g.trayIcon);
  g.trayIcon = nullptr;
}

// `remote`: the PC the news is about, null for this one.
void showBalloon(std::wstring title, const Remote* remote, const std::wstring& info) {
  if (remote) title += L" on " + remoteTitle(*remote);
  NOTIFYICONDATAW data;
  fillTrayData(data);
  data.uFlags |= NIF_INFO;
  data.dwInfoFlags = NIIF_WARNING;
  wcsncpy(data.szInfoTitle, title.c_str(), ARRAYSIZE(data.szInfoTitle) - 1);
  wcsncpy(data.szInfo, info.c_str(), ARRAYSIZE(data.szInfo) - 1);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

void showNotification(const CpuPanel& panel) {
  const Sample& sample = panel.sample;
  wchar_t message[200];
  swprintf(message, 200, L"CPU at %.0f%% for %d s.", sample.total, g.settings.alertSeconds);
  std::wstring info = message;
  if (!sample.groups.empty()) {
    wchar_t value[24];
    formatPercent(value, 24, sample.groups[0].percent, sample.cpuCount);
    info += L" Busiest: " + groupLabel(sample.groups[0]) + L" (" + value + L").";
  }
  showBalloon(L"High CPU load", panel.remote, info);
}

// ---------------------------------------------------------------- window state

void applyWindowStyle(HWND hwnd) {
  const Settings& s = g.settings;
  LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST;
  ex |= WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE;
  if (s.clickThrough) ex |= WS_EX_TRANSPARENT;
  SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
  SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(s.opacity * 255 / 100), LWA_ALPHA);
  SetWindowPos(hwnd, s.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

// All windows share always on top, click-through and opacity.
void applyWindowStyle() {
  forEachWindow([](HWND hwnd) { applyWindowStyle(hwnd); });
}

// This PC: the top right corner of the screen. Another PC: beside the widget, one
// column each, to the left as long as there is room.
void placeDefault(CpuPanel& panel) {
  if (!panel.remote) {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const SIZE size = panelSize(panel);
    *panel.x = work.right - size.cx - scale(panel.dpi, 16);
    *panel.y = work.top + scale(panel.dpi, 16);
    return;
  }

  int column = 1;
  for (const auto& remote : g.remotes) {
    if (remote.get() == panel.remote) break;
    ++column;
  }
  const int step = panelSize(g.cpu).cx + scale(g.cpu.dpi, 8);
  int toTheLeft = column;  // columns that fit between the widget and the edge of its monitor
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  const POINT corner{g.settings.x, g.settings.y};
  if (GetMonitorInfoW(MonitorFromPoint(corner, MONITOR_DEFAULTTONEAREST), &info))
    toTheLeft = std::max(0, static_cast<int>(g.settings.x - info.rcWork.left) / step);
  *panel.x = column <= toTheLeft ? g.settings.x - column * step
                                 : g.settings.x + (column - toTheLeft) * step;
  *panel.y = g.settings.y;
}

// Below the CPU window of the same PC, or above it where there is no room below.
void placeDefault(DrivesPanel& panel) {
  const CpuPanel& owner = panel.remote ? panel.remote->cpu : g.cpu;
  const SIZE above = panelSize(owner);
  const SIZE size = panelSize(panel);
  const int gap = scale(owner.dpi, 8);
  *panel.x = *owner.x;
  *panel.y = *owner.y + above.cy + gap;

  MONITORINFO info{};
  info.cbSize = sizeof(info);
  const POINT corner{*owner.x, *owner.y};
  if (GetMonitorInfoW(MonitorFromPoint(corner, MONITOR_DEFAULTTONEAREST), &info) &&
      *panel.y + size.cy > info.rcWork.bottom && *owner.y - size.cy - gap >= info.rcWork.top)
    *panel.y = *owner.y - size.cy - gap;
}

// Keeps the saved position if a monitor still shows it, else moves to the default.
template <class Panel>
void ensureOnScreen(Panel& panel) {
  const SIZE size = panelSize(panel);
  RECT rc{*panel.x, *panel.y, *panel.x + size.cx, *panel.y + size.cy};
  if (*panel.x == kNoPosition || !MonitorFromRect(&rc, MONITOR_DEFAULTTONULL)) placeDefault(panel);
}

template <class Panel>
void layout(Panel& panel) {
  const SIZE size = panelSize(panel);
  SetWindowPos(panel.hwnd, nullptr, *panel.x, *panel.y, size.cx, size.cy,
               SWP_NOZORDER | SWP_NOACTIVATE);
  InvalidateRect(panel.hwnd, nullptr, FALSE);
}

// A new window: finds its place, and the DPI and the fonts for the monitor there.
template <class Panel>
void setUp(Panel& panel) {
  ensureOnScreen(panel);  // needs a first guess of the DPI: 96
  SetWindowPos(panel.hwnd, nullptr, *panel.x, *panel.y, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  panel.dpi = GetDpiForWindow(panel.hwnd);  // now of the monitor the window is on
  createFonts(panel);
  ensureOnScreen(panel);
  layout(panel);
}

HWND createWindow(const wchar_t* className, const wchar_t* title, void* panel) {
  HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE, className, title,
                              WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, g.instance, nullptr);
  if (!hwnd) return nullptr;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(panel));
  // Rounded corners on Windows 11; ignored on Windows 10.
  const DWORD roundCorners = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &roundCorners,
                        sizeof(roundCorners));
  return hwnd;
}

// Shows or hides all windows as the settings say.
void showWindows() {
  const Settings& s = g.settings;
  auto show = [](HWND hwnd, bool on) { ShowWindow(hwnd, on ? SW_SHOWNOACTIVATE : SW_HIDE); };
  show(g.cpu.hwnd, s.visible);
  show(g.disks.hwnd, s.visible && s.drives);
  for (const auto& remote : g.remotes) {
    show(remote->cpu.hwnd, s.visible && remote->show);
    show(remote->disks.hwnd, s.visible && remote->drives);
  }
  if (s.visible) applyWindowStyle();
}

void setVisible(bool visible) {
  g.settings.visible = visible;
  showWindows();
}

void restartTimer() { SetTimer(g.hwnd, kTimerId, static_cast<UINT>(g.settings.intervalMs), nullptr); }

// ---------------------------------------------------------------- sampling

// The panel has a new sample: history, early warning, repaint.
void sampleArrived(CpuPanel& panel) {
  panel.haveSample = true;
  panel.history.push_back(panel.sample.total);
  while (panel.history.size() > kHistory) panel.history.pop_front();

  if (panel.sample.total >= g.settings.alertPercent) {
    const ULONGLONG now = GetTickCount64();
    if (panel.highSince == 0) panel.highSince = now;
    panel.alert = now - panel.highSince >= static_cast<ULONGLONG>(g.settings.alertSeconds) * 1000;
  } else {
    panel.highSince = 0;
    panel.alert = false;
    panel.notified = false;
  }

  if (!panel.remote) updateTray(false);
  if (panel.alert && g.settings.notify && !panel.notified) {
    panel.notified = true;
    showNotification(panel);
  }
  if (g.settings.visible) InvalidateRect(panel.hwnd, nullptr, FALSE);
}

void tick() {
  Sample fresh;
  if (!g.sampler.sample(fresh)) return;
  g.cpu.sample = std::move(fresh);
  sampleArrived(g.cpu);
}

// ---------------------------------------------------------------- drives

// Called on the monitor's thread.
void drivesChanged() { PostMessageW(g.hwnd, kDrivesMessage, 0, 0); }

// A notification when a drive starts to be reported as not healthy, also while
// the windows are hidden. Once per drive and state.
void checkDriveHealth(DrivesPanel& panel) {
  bool present[26] = {};
  std::wstring info;
  for (const DriveInfo& drive : panel.drives) {
    const int index = drive.letter - L'A';
    if (index < 0 || index >= 26) continue;
    present[index] = true;
    if (drive.health == DriveHealth::Unknown) continue;  // a query failed: keep what was seen
    if (drive.health >= DriveHealth::Warning && drive.health != panel.healthSeen[index]) {
      if (!info.empty()) info += L"\n";
      info += std::wstring{drive.letter, L':', L' '} + healthName(drive.health);
      if (!drive.problem.empty()) info += L", " + drive.problem;
      if (!drive.device.empty()) info += L" (" + drive.device + L")";
    }
    panel.healthSeen[index] = drive.health;
  }
  for (int i = 0; i < 26; ++i)
    if (!present[i]) panel.healthSeen[i] = DriveHealth::Unknown;
  if (!info.empty()) showBalloon(L"Drive health", panel.remote, info);
}

void onDrivesChanged() {
  if (!g.settings.drives) return;
  g.disks.drives = currentDrives();
  checkDriveHealth(g.disks);
  layout(g.disks);  // the number of rows may have changed
}

void setDrives(bool on) {
  g.settings.drives = on;
  if (on) {
    g.settings.visible = 1;
    startDriveMonitor(drivesChanged);
    onDrivesChanged();  // what it knew before it was paused
  } else {
    stopDriveMonitor();
  }
  showWindows();
}

// ---------------------------------------------------------------- other PCs

// Called on the thread that watches the PC.
void remoteChanged(int id, RemoteEvent what) {
  PostMessageW(g.hwnd, kRemoteMessage, static_cast<WPARAM>(id), static_cast<LPARAM>(what));
}

// The PC is not connected, or no longer: its windows show nothing but its name.
// What the drives' health was stays known, so that the same warning does not
// come again with every new connection.
void setOffline(Remote& remote) {
  remote.connected = false;
  CpuPanel& cpu = remote.cpu;
  cpu.sample = Sample{};
  cpu.haveSample = false;
  cpu.history.clear();
  cpu.highSince = 0;
  cpu.alert = false;
  cpu.notified = false;
  remote.disks.drives.clear();
  layout(remote.disks);
  InvalidateRect(cpu.hwnd, nullptr, FALSE);
}

void onRemoteChanged(int id, RemoteEvent what) {
  Remote* found = nullptr;
  for (const auto& remote : g.remotes)
    if (remote->watch == id) found = remote.get();
  RemoteData data;
  if (!found || !readRemote(id, data)) return;  // removed in the meantime
  Remote& remote = *found;

  switch (what) {
    case RemoteEvent::Connection:
      if (!data.host.empty()) remote.host = data.host;
      if (data.connected) {
        remote.connected = true;
        layout(remote.disks);  // room for "Reading drives"
        InvalidateRect(remote.cpu.hwnd, nullptr, FALSE);
      } else {
        setOffline(remote);
      }
      break;
    case RemoteEvent::Sample:
      if (!data.haveSample || !remote.connected) break;
      remote.cpu.sample = std::move(data.sample);
      sampleArrived(remote.cpu);
      break;
    case RemoteEvent::Drives:
      if (!data.haveDrives || !remote.connected) break;
      remote.disks.drives = std::move(data.drives);
      checkDriveHealth(remote.disks);
      layout(remote.disks);
      break;
  }
}

// A PC is watched as long as one of its windows is wanted, also while all
// windows are hidden: the notifications still come.
void syncRemote(Remote& remote) {
  const bool wanted = remote.show || remote.drives;
  if (wanted && !remote.watch) {
    remote.watch = watchRemote(remote.address, remoteChanged);
  } else if (!wanted && remote.watch) {
    unwatchRemote(remote.watch);
    remote.watch = 0;
    setOffline(remote);
  }
}

// Creates the two windows of a PC that is in the list, and starts watching it.
bool openRemote(Remote& remote) {
  remote.cpu.remote = remote.disks.remote = &remote;
  remote.cpu.x = &remote.x;
  remote.cpu.y = &remote.y;
  remote.disks.x = &remote.drivesX;
  remote.disks.y = &remote.drivesY;
  remote.cpu.hwnd = createWindow(kRemoteClassName, (L"CpuWidget " + remote.address).c_str(), &remote.cpu);
  remote.disks.hwnd =
      createWindow(kDrivesClassName, (L"CpuWidget drives " + remote.address).c_str(), &remote.disks);
  if (!remote.cpu.hwnd || !remote.disks.hwnd) return false;
  setUp(remote.cpu);
  setUp(remote.disks);  // after the CPU window: its default place is below that
  syncRemote(remote);
  return true;
}

void closeRemote(Remote& remote) {
  if (remote.watch) unwatchRemote(remote.watch);
  remote.watch = 0;
  if (remote.cpu.hwnd) DestroyWindow(remote.cpu.hwnd);
  if (remote.disks.hwnd) DestroyWindow(remote.disks.hwnd);
  deleteFonts(remote.cpu);
  deleteFonts(remote.disks);
}

void addRemote(std::wstring address) {
  const wchar_t* const blanks = L" \t";
  address.erase(0, address.find_first_not_of(blanks));
  address.erase(address.find_last_not_of(blanks) + 1);
  if (address.empty() || g.remotes.size() >= kMaxRemotes) return;
  for (const auto& remote : g.remotes)
    if (_wcsicmp(remote->address.c_str(), address.c_str()) == 0) return;  // is in the list

  g.remotes.push_back(std::make_unique<Remote>());
  g.remotes.back()->address = address;
  if (!openRemote(*g.remotes.back())) {
    closeRemote(*g.remotes.back());
    g.remotes.pop_back();
    return;
  }
  g.settings.visible = 1;
  showWindows();
}

INT_PTR CALLBACK addRemoteProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_INITDIALOG:
      SetWindowLongPtrW(dialog, DWLP_USER, lParam);
      SendDlgItemMessageW(dialog, IDC_ADDRESS, EM_LIMITTEXT, 200, 0);
      SetForegroundWindow(dialog);
      return TRUE;

    case WM_COMMAND:
      if (LOWORD(wParam) == IDOK) {
        wchar_t text[256] = L"";
        GetDlgItemTextW(dialog, IDC_ADDRESS, text, ARRAYSIZE(text));
        *reinterpret_cast<std::wstring*>(GetWindowLongPtrW(dialog, DWLP_USER)) = text;
        EndDialog(dialog, IDOK);
        return TRUE;
      }
      if (LOWORD(wParam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
      }
      break;
  }
  return FALSE;
}

// Asks for the name of a PC and adds it.
void askForRemote() {
  std::wstring address;
  g.dialogOpen = true;
  const INT_PTR answer = DialogBoxParamW(g.instance, MAKEINTRESOURCEW(IDD_ADDREMOTE), g.hwnd,
                                         addRemoteProc, reinterpret_cast<LPARAM>(&address));
  g.dialogOpen = false;
  if (answer == IDOK) addRemote(address);
}

void onRemoteCommand(size_t index, UINT action) {
  Remote& remote = *g.remotes[index];
  switch (action) {
    case kRemoteShow:
      remote.show = !remote.show;
      if (remote.show) g.settings.visible = 1;
      break;
    case kRemoteDrives:
      remote.drives = !remote.drives;
      if (remote.drives) g.settings.visible = 1;
      break;
    case kRemoteRemove:
      closeRemote(remote);
      g.remotes.erase(g.remotes.begin() + static_cast<ptrdiff_t>(index));
      return;
    default:
      return;
  }
  syncRemote(remote);
  showWindows();
}

// ---------------------------------------------------------------- menu

void onCommand(UINT id) {
  Settings& s = g.settings;
  if (id >= IDM_REMOTE && id < IDM_REMOTE + 4 * g.remotes.size()) {
    onRemoteCommand((id - IDM_REMOTE) / 4, (id - IDM_REMOTE) % 4);
  } else if (id >= IDM_REMOTEROWS && id <= IDM_REMOTEROWS + 20) {
    s.remoteRows = static_cast<int>(id - IDM_REMOTEROWS);
    for (const auto& remote : g.remotes) layout(remote->cpu);
  } else if (id >= IDM_ROWS && id < IDM_ROWS + 100) {
    s.rows = static_cast<int>(id - IDM_ROWS);
    layout(g.cpu);
  } else if (id >= IDM_INTERVAL && id < IDM_INTERVAL + ARRAYSIZE(kIntervals)) {
    s.intervalMs = kIntervals[id - IDM_INTERVAL];
    restartTimer();
  } else if (id >= IDM_OPACITY && id <= IDM_OPACITY + 100) {
    s.opacity = static_cast<int>(id - IDM_OPACITY);
    applyWindowStyle();
  } else {
    switch (id) {
      case IDM_SHOW:
        setVisible(!s.visible);
        break;
      case IDM_DRIVES:
        setDrives(!s.drives);
        break;
      case IDM_DRIVEDETAILS:
        s.driveDetails = !s.driveDetails;
        repaintAll();
        break;
      case IDM_TOPMOST:
        s.topmost = !s.topmost;
        applyWindowStyle();
        break;
      case IDM_CLICKTHROUGH:
        s.clickThrough = !s.clickThrough;
        applyWindowStyle();
        break;
      case IDM_PERCORE:
        s.perCore = !s.perCore;
        repaintAll();
        break;
      case IDM_DESCRIPTIONS:
        s.descriptions = !s.descriptions;
        repaintAll();
        break;
      case IDM_NOTIFY:
        s.notify = !s.notify;
        break;
      case IDM_AUTOSTART:
        setAutostart(!autostartEnabled());
        break;
      case IDM_TASKMGR:
        ShellExecuteW(nullptr, L"open", L"taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL);
        break;
      case IDM_RESETPOS:
        placeDefault(g.cpu);
        layout(g.cpu);
        placeDefault(g.disks);
        layout(g.disks);
        for (const auto& remote : g.remotes) {
          placeDefault(remote->cpu);
          layout(remote->cpu);
          placeDefault(remote->disks);
          layout(remote->disks);
        }
        if (!s.visible) setVisible(true);
        break;
      case IDM_ADDREMOTE:
        askForRemote();
        break;
      case IDM_EXIT:
        DestroyWindow(g.hwnd);
        return;
      default:
        return;
    }
  }
  saveSettings();
}

void showMenu() {
  if (g.dialogOpen) return;
  const Settings& s = g.settings;
  auto checked = [](bool on) { return static_cast<UINT>(MF_STRING | (on ? MF_CHECKED : 0)); };

  HMENU opacity = CreatePopupMenu();
  for (int value : kOpacities) {
    wchar_t label[16];
    swprintf(label, 16, L"%d %%", value);
    AppendMenuW(opacity, checked(s.opacity == value), IDM_OPACITY + value, label);
  }
  HMENU interval = CreatePopupMenu();
  for (UINT i = 0; i < ARRAYSIZE(kIntervals); ++i)
    AppendMenuW(interval, checked(s.intervalMs == kIntervals[i]), IDM_INTERVAL + i,
                kIntervalNames[i]);
  HMENU rows = CreatePopupMenu();
  for (int value : kRowChoices) {
    wchar_t label[16];
    swprintf(label, 16, L"%d", value);
    AppendMenuW(rows, checked(s.rows == value), IDM_ROWS + value, label);
  }

  // Other PCs: a submenu each, then what is common to them.
  HMENU remotes = CreatePopupMenu();
  for (size_t i = 0; i < g.remotes.size(); ++i) {
    const Remote& remote = *g.remotes[i];
    const UINT base = IDM_REMOTE + 4 * static_cast<UINT>(i);
    HMENU one = CreatePopupMenu();
    AppendMenuW(one, checked(remote.show), base + kRemoteShow, L"Show CPU");
    AppendMenuW(one, checked(remote.drives), base + kRemoteDrives, L"Show drives");
    AppendMenuW(one, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(one, MF_STRING, base + kRemoteRemove, L"Remove");
    std::wstring label = remoteTitle(remote);
    if (_wcsicmp(label.c_str(), remote.address.c_str()) != 0) label += L" (" + remote.address + L")";
    if (!remote.watch)
      label += L" \u2013 hidden";
    else if (!remote.connected)
      label += L" \u2013 offline";
    AppendMenuW(remotes, MF_POPUP, reinterpret_cast<UINT_PTR>(one), label.c_str());
  }
  if (!g.remotes.empty()) AppendMenuW(remotes, MF_SEPARATOR, 0, nullptr);
  HMENU remoteRows = CreatePopupMenu();
  for (int value : kRemoteRowChoices) {
    wchar_t label[16];
    swprintf(label, 16, L"%d", value);
    AppendMenuW(remoteRows, checked(s.remoteRows == value), IDM_REMOTEROWS + value, label);
  }
  AppendMenuW(remotes, MF_POPUP, reinterpret_cast<UINT_PTR>(remoteRows), L"Rows");
  AppendMenuW(remotes, MF_STRING | (g.remotes.size() >= kMaxRemotes ? MF_GRAYED : 0), IDM_ADDREMOTE,
              L"Add\u2026");

  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"CpuWidget " CPUWIDGET_VERSION);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, checked(s.visible), IDM_SHOW, L"Show widget");
  AppendMenuW(menu, checked(s.drives), IDM_DRIVES, L"Show drives");
  AppendMenuW(menu, checked(s.driveDetails), IDM_DRIVEDETAILS, L"Show disk details");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(remotes), L"Remotes");
  AppendMenuW(menu, checked(s.topmost), IDM_TOPMOST, L"Always on top");
  AppendMenuW(menu, checked(s.clickThrough), IDM_CLICKTHROUGH, L"Click-through");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opacity), L"Opacity");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(interval), L"Refresh every");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(rows), L"Rows");
  AppendMenuW(menu, checked(s.descriptions), IDM_DESCRIPTIONS, L"Show descriptions");
  AppendMenuW(menu, checked(s.perCore), IDM_PERCORE, L"Percent of one core");
  AppendMenuW(menu, checked(s.notify), IDM_NOTIFY, L"Notify on sustained high load");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, checked(autostartEnabled()), IDM_AUTOSTART, L"Start with Windows");
  AppendMenuW(menu, MF_STRING, IDM_TASKMGR, L"Open Task Manager");
  AppendMenuW(menu, MF_STRING, IDM_RESETPOS, L"Reset position");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit");

  POINT cursor;
  GetCursorPos(&cursor);
  SetForegroundWindow(g.hwnd);  // so the menu closes when the user clicks elsewhere
  const UINT id = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, cursor.x, cursor.y, 0, g.hwnd, nullptr));
  PostMessageW(g.hwnd, WM_NULL, 0, 0);
  DestroyMenu(menu);  // destroys the submenus too
  if (id) onCommand(id);
}

// ---------------------------------------------------------------- window procedures

// Remembers a press of the left button: whether it is a click or the start of
// a drag shows only once the mouse moves or the button comes up.
template <class Panel>
void press(Panel& panel, HWND hwnd, LPARAM lParam) {
  panel.pressed = true;
  panel.pressPoint = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
  SetCapture(hwnd);
}

// The mouse moved: if far enough from where it was pressed, Windows moves the window.
template <class Panel>
void drag(Panel& panel, HWND hwnd, LPARAM lParam) {
  if (!panel.pressed) return;
  const int dx = GET_X_LPARAM(lParam) - panel.pressPoint.x;
  const int dy = GET_Y_LPARAM(lParam) - panel.pressPoint.y;
  if (abs(dx) > GetSystemMetrics(SM_CXDRAG) || abs(dy) > GetSystemMetrics(SM_CYDRAG)) {
    panel.pressed = false;
    ReleaseCapture();
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
  }
}

// The window was moved by the user, or to a monitor with another DPI.
template <class Panel>
void moved(Panel& panel, HWND hwnd) {
  RECT rc;
  GetWindowRect(hwnd, &rc);
  *panel.x = rc.left;
  *panel.y = rc.top;
  saveSettings();
}

template <class Panel>
void dpiChanged(Panel& panel, WPARAM wParam, LPARAM lParam) {
  panel.dpi = HIWORD(wParam);
  createFonts(panel);
  const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
  *panel.x = suggested->left;
  *panel.y = suggested->top;
  layout(panel);
}

// A drives window: drag to move, click on a row for the disk details, double
// click on a row to open the drive (of this PC).
LRESULT CALLBACK drivesProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  DrivesPanel* const panel = reinterpret_cast<DrivesPanel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!panel) return DefWindowProcW(hwnd, message, wParam, lParam);

  switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      paint(*panel, dc);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    case WM_LBUTTONDOWN:
      press(*panel, hwnd, lParam);
      return 0;

    case WM_MOUSEMOVE:
      drag(*panel, hwnd, lParam);
      return 0;

    case WM_LBUTTONUP:
      if (panel->pressed) {
        panel->pressed = false;
        ReleaseCapture();
        if (driveAt(*panel, GET_Y_LPARAM(lParam))) onCommand(IDM_DRIVEDETAILS);
      }
      return 0;

    case WM_CAPTURECHANGED:
      panel->pressed = false;
      return 0;

    case WM_LBUTTONDBLCLK:
      if (panel->remote) {
        press(*panel, hwnd, lParam);  // nothing to open: it is just a second click
      } else if (const DriveInfo* drive = driveAt(*panel, GET_Y_LPARAM(lParam))) {
        onCommand(IDM_DRIVEDETAILS);  // undo what the first of the two clicks switched
        const wchar_t root[] = {drive->letter, L':', L'\\', 0};
        ShellExecuteW(nullptr, L"open", root, nullptr, nullptr, SW_SHOWNORMAL);
      }
      return 0;

    case WM_RBUTTONUP:
      showMenu();
      return 0;

    case WM_EXITSIZEMOVE:
      moved(*panel, hwnd);
      return 0;

    case WM_DPICHANGED:
      dpiChanged(*panel, wParam, lParam);
      return 0;

    case WM_CLOSE:
      return 0;  // it goes with the main window
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

// A CPU window, of this PC or another: drag to move, click on the rows to
// switch between names and descriptions.
LRESULT CALLBACK cpuProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  CpuPanel* const panel = reinterpret_cast<CpuPanel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (!panel) return DefWindowProcW(hwnd, message, wParam, lParam);

  switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      paint(*panel, dc);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    case WM_LBUTTONDOWN:
      press(*panel, hwnd, lParam);
      return 0;

    case WM_MOUSEMOVE:
      drag(*panel, hwnd, lParam);
      return 0;

    case WM_LBUTTONUP:
      if (panel->pressed) {
        panel->pressed = false;
        ReleaseCapture();
        if (GET_Y_LPARAM(lParam) >= rowsTop(*panel)) onCommand(IDM_DESCRIPTIONS);
      }
      return 0;

    case WM_CAPTURECHANGED:
      panel->pressed = false;
      return 0;

    case WM_LBUTTONDBLCLK:
      if (GET_Y_LPARAM(lParam) >= rowsTop(*panel))
        press(*panel, hwnd, lParam);  // on the rows it is just a second click
      else if (!panel->remote)
        onCommand(IDM_TASKMGR);  // double click on the header
      return 0;

    case WM_RBUTTONUP:
      showMenu();
      return 0;

    case WM_EXITSIZEMOVE:
      moved(*panel, hwnd);
      return 0;

    case WM_DPICHANGED:
      dpiChanged(*panel, wParam, lParam);
      return 0;

    case WM_CLOSE:
      if (panel->remote) return 0;  // it goes with the main window
      break;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

// The main window is the CPU window of this PC; it also has the timer and the tray icon.
LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == g.taskbarCreated && g.taskbarCreated != 0) {
    updateTray(true);  // Explorer restarted: the icon is gone
    return 0;
  }

  switch (message) {
    case WM_TIMER:
      if (wParam == kTimerId) tick();
      return 0;

    case WM_DISPLAYCHANGE:
      ensureOnScreen(g.cpu);
      layout(g.cpu);
      ensureOnScreen(g.disks);
      layout(g.disks);
      for (const auto& remote : g.remotes) {
        ensureOnScreen(remote->cpu);
        layout(remote->cpu);
        ensureOnScreen(remote->disks);
        layout(remote->disks);
      }
      return 0;

    case kDrivesMessage:
      onDrivesChanged();
      return 0;

    case kRemoteMessage:
      onRemoteChanged(static_cast<int>(wParam), static_cast<RemoteEvent>(lParam));
      return 0;

    case WM_DEVICECHANGE:  // a stick was plugged in, a network drive mapped, ...
      if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE) refreshDrives();
      return TRUE;

    case kTrayMessage:
      switch (LOWORD(lParam)) {
        case WM_LBUTTONUP:
          onCommand(IDM_SHOW);
          break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
          showMenu();
          break;
      }
      return 0;

    case WM_ENDSESSION:
      if (wParam) saveSettings();
      return 0;

    case WM_DESTROY:
      KillTimer(hwnd, kTimerId);
      stopDriveMonitor(true);
      saveSettings();
      for (const auto& remote : g.remotes) closeRemote(*remote);
      DestroyWindow(g.disks.hwnd);
      removeTray();
      PostQuitMessage(0);
      return 0;
  }
  return cpuProc(hwnd, message, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\CpuWidget.SingleInstance");
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

  g.instance = instance;
  wchar_t path[MAX_PATH * 2];
  GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
  g.exePath = path;
  g.iniPath = g.exePath;
  const size_t dot = g.iniPath.find_last_of(L'.');
  if (dot != std::wstring::npos) g.iniPath.resize(dot);
  g.iniPath += L".ini";
  loadSettings();

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = windowProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
  wc.lpszClassName = kClassName;
  if (!RegisterClassExW(&wc)) return 1;
  wc.lpfnWndProc = cpuProc;
  wc.lpszClassName = kRemoteClassName;
  if (!RegisterClassExW(&wc)) return 1;
  wc.lpfnWndProc = drivesProc;
  wc.lpszClassName = kDrivesClassName;
  if (!RegisterClassExW(&wc)) return 1;

  g.cpu.x = &g.settings.x;
  g.cpu.y = &g.settings.y;
  g.disks.x = &g.settings.drivesX;
  g.disks.y = &g.settings.drivesY;

  g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  g.hwnd = g.cpu.hwnd = createWindow(kClassName, kAppName, &g.cpu);
  g.disks.hwnd = createWindow(kDrivesClassName, L"CpuWidget drives", &g.disks);
  if (!g.hwnd || !g.disks.hwnd) return 1;

  setUp(g.cpu);
  setUp(g.disks);  // after the widget: its default place is below that
  for (size_t i = 0; i < g.remotes.size();) {
    if (openRemote(*g.remotes[i])) {
      ++i;
    } else {
      closeRemote(*g.remotes[i]);
      g.remotes.erase(g.remotes.begin() + static_cast<ptrdiff_t>(i));
    }
  }
  applyWindowStyle();

  Sample ignored;
  g.sampler.sample(ignored);  // first snapshot: later ones are compared with it
  updateTray(true);
  restartTimer();
  if (g.settings.drives) startDriveMonitor(drivesChanged);
  showWindows();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  deleteFonts(g.cpu);
  deleteFonts(g.disks);
  if (mutex) CloseHandle(mutex);
  return 0;
}
