// CpuWidget — tray icon + desktop widget showing CPU load and the busiest
// processes, grouped by name, and a second window with the drives and how full
// they are. Windows, painting, tray, menu and settings.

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
#include <string>
#include <vector>

#include "Descriptions.h"
#include "Drives.h"
#include "Sampler.h"
#include "resource.h"
#include "version.h"

namespace {

const wchar_t kClassName[] = L"CpuWidgetWindow";
const wchar_t kDrivesClassName[] = L"CpuWidgetDrives";
const wchar_t kAppName[] = L"CpuWidget";
const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const UINT kTrayMessage = WM_APP + 1;
const UINT kDrivesMessage = WM_APP + 2;  // the drive monitor has a new list
const UINT_PTR kTimerId = 1;
const size_t kHistory = 60;
const int kNoPosition = -100000;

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
  IDM_EXIT,
  IDM_OPACITY = 200,   // + percent
  IDM_INTERVAL = 400,  // + index into kIntervals
  IDM_ROWS = 500,      // + row count
};

const int kIntervals[] = {500, 1000, 2000, 5000};
const wchar_t* const kIntervalNames[] = {L"0.5 s", L"1 s", L"2 s", L"5 s"};
const int kOpacities[] = {100, 90, 80, 70, 60, 50};
const int kRowChoices[] = {3, 5, 6, 8, 10, 12};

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

struct App {
  HINSTANCE instance = nullptr;
  HWND hwnd = nullptr;
  UINT dpi = 96;
  HFONT fontBig = nullptr;
  HFONT fontText = nullptr;
  HICON trayIcon = nullptr;
  UINT taskbarCreated = 0;
  std::wstring iniPath;
  std::wstring exePath;

  Settings settings;
  Sampler sampler;
  Sample sample;
  bool haveSample = false;
  std::deque<double> history;

  ULONGLONG highSince = 0;  // tick when the load went over the threshold, 0 = not over
  bool alert = false;
  bool notified = false;

  bool pressed = false;  // left button went down on the widget and has not moved far
  POINT pressPoint{};

  // The drives window. It can sit on another monitor, so it has its own DPI and font.
  HWND hwndDrives = nullptr;
  UINT drivesDpi = 96;
  HFONT fontDrives = nullptr;
  std::vector<DriveInfo> drives;
  DriveHealth healthSeen[26] = {};  // per letter, what a notification last reported
  bool drivesPressed = false;
  POINT drivesPressPoint{};
};

App g;

// ---------------------------------------------------------------- settings

int readInt(const wchar_t* key, int fallback) {
  return static_cast<int>(GetPrivateProfileIntW(L"CpuWidget", key, fallback, g.iniPath.c_str()));
}

void writeInt(const wchar_t* key, int value) {
  wchar_t text[32];
  swprintf(text, 32, L"%d", value);
  WritePrivateProfileStringW(L"CpuWidget", key, text, g.iniPath.c_str());
}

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
  s.perCore = readInt(L"PercentOfOneCore", s.perCore) != 0;
  s.descriptions = readInt(L"ShowDescriptions", s.descriptions) != 0;
  s.notify = readInt(L"Notify", s.notify) != 0;
  s.alertPercent = std::clamp(readInt(L"AlertPercent", s.alertPercent), 1, 100);
  s.alertSeconds = std::clamp(readInt(L"AlertSeconds", s.alertSeconds), 1, 3600);
  s.drives = readInt(L"Drives", s.drives) != 0;
  s.driveDetails = readInt(L"DriveDetails", s.driveDetails) != 0;
  s.drivesX = readInt(L"DrivesX", s.drivesX);
  s.drivesY = readInt(L"DrivesY", s.drivesY);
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
  writeInt(L"PercentOfOneCore", s.perCore);
  writeInt(L"ShowDescriptions", s.descriptions);
  writeInt(L"Notify", s.notify);
  writeInt(L"AlertPercent", s.alertPercent);
  writeInt(L"AlertSeconds", s.alertSeconds);
  writeInt(L"Drives", s.drives);
  writeInt(L"DriveDetails", s.driveDetails);
  writeInt(L"DrivesX", s.drivesX);
  writeInt(L"DrivesY", s.drivesY);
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

int scale(int dip) { return MulDiv(dip, static_cast<int>(g.dpi), 96); }

// The same for the drives window.
int dscale(int dip) { return MulDiv(dip, static_cast<int>(g.drivesDpi), 96); }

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

// Formats a share of the whole machine, or of one core if that mode is on.
void formatPercent(wchar_t* out, size_t size, double percentOfMachine) {
  double value = percentOfMachine;
  if (g.settings.perCore) value *= g.sample.cpuCount;
  if (value < 9.95)
    swprintf(out, size, L"%.1f%%", value);
  else
    swprintf(out, size, L"%.0f%%", value);
}

// described: use the exe's file description where there is one (widget rows).
std::wstring groupLabel(const ProcGroup& group, bool described = false) {
  std::wstring label = group.name;
  if (described) {
    const std::wstring& description = describeProcess(group.name, group.pid);
    if (!description.empty()) label = description;
  }
  if (group.count > 1) {
    wchar_t count[24];
    swprintf(count, 24, L" \u00D7%d", group.count);
    label += count;
  }
  return label;
}

HFONT makeFont(int pixels, int weight) {
  return CreateFontW(-pixels, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                     L"Segoe UI");
}

void createFonts() {
  if (g.fontBig) DeleteObject(g.fontBig);
  if (g.fontText) DeleteObject(g.fontText);
  g.fontBig = makeFont(scale(26), FW_SEMIBOLD);
  g.fontText = makeFont(scale(13), FW_NORMAL);
}

void createDrivesFont() {
  if (g.fontDrives) DeleteObject(g.fontDrives);
  g.fontDrives = makeFont(dscale(13), FW_NORMAL);
}

int rowsTop() { return scale(10) + scale(42); }

SIZE widgetSize() {
  const int pad = scale(10);
  return SIZE{scale(236), pad + scale(42) + g.settings.rows * scale(20) + pad - scale(2)};
}

// The drives window: as wide as the widget, one row per drive.
SIZE drivesSize() {
  const int rows = std::max<int>(1, static_cast<int>(g.drives.size()));
  return SIZE{dscale(236), dscale(10) + rows * dscale(20) + dscale(10) - dscale(2)};
}

// The drive whose row is at this height of the drives window, or null.
const DriveInfo* driveAt(int y) {
  const int offset = y - dscale(10);
  if (offset < 0) return nullptr;
  const size_t index = static_cast<size_t>(offset / dscale(20));
  return index < g.drives.size() ? &g.drives[index] : nullptr;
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

// ---------------------------------------------------------------- painting

void paintHistory(HDC dc, const RECT& area, COLORREF accent) {
  fillRect(dc, area, kPanel);
  const int count = static_cast<int>(g.history.size());
  if (count < 2) return;

  const int width = area.right - area.left;
  const int height = area.bottom - area.top - 1;
  POINT points[kHistory + 2];
  const int first = static_cast<int>(kHistory) - count;  // newest value sits at the right edge
  for (int i = 0; i < count; ++i) {
    points[i].x = area.left + MulDiv(first + i, width - 1, static_cast<int>(kHistory) - 1);
    points[i].y = area.bottom - 1 - static_cast<int>(g.history[i] * height / 100.0 + 0.5);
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

void paint(HDC target) {
  RECT client;
  GetClientRect(g.hwnd, &client);
  const int width = client.right;
  const int height = client.bottom;

  HDC dc = CreateCompatibleDC(target);
  HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
  HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
  SetBkMode(dc, TRANSPARENT);

  fillRect(dc, client, kBackground);
  SetDCBrushColor(dc, kFrame);
  FrameRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

  const int pad = scale(10);
  const COLORREF accent = g.alert ? kHot : loadColour(g.sample.total);
  wchar_t text[64];

  // Total load, large.
  HGDIOBJ oldFont = SelectObject(dc, g.fontBig);
  SetTextColor(dc, g.haveSample ? accent : kTextDim);
  if (g.haveSample)
    swprintf(text, 64, L"%.0f%%", g.sample.total);
  else
    wcscpy(text, L"\u2013");
  RECT big{pad, pad - scale(2), pad + scale(76), pad + scale(34)};
  DrawTextW(dc, text, -1, &big, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  // History graph.
  RECT graph{pad + scale(80), pad, width - pad, pad + scale(34)};
  paintHistory(dc, graph, accent);

  // Busiest groups.
  SelectObject(dc, g.fontText);
  const int rowPitch = scale(20);
  const int rowHeight = scale(18);
  int y = pad + scale(42);
  for (int i = 0; i < g.settings.rows; ++i, y += rowPitch) {
    if (!g.haveSample || i >= static_cast<int>(g.sample.groups.size())) continue;
    const ProcGroup& group = g.sample.groups[i];
    RECT row{pad, y, width - pad, y + rowHeight};

    RECT bar = row;
    bar.right = row.left + static_cast<int>((row.right - row.left) * group.percent / 100.0 + 0.5);
    if (bar.right > bar.left) fillRect(dc, bar, blend(loadColour(group.percent), kBackground, 0.38));

    formatPercent(text, 64, group.percent);
    RECT value{row.right - scale(56), row.top, row.right - scale(5), row.bottom};
    SetTextColor(dc, kText);
    DrawTextW(dc, text, -1, &value, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    const std::wstring label = groupLabel(group, g.settings.descriptions != 0);
    RECT name{row.left + scale(5), row.top, value.left - scale(4), row.bottom};
    DrawTextW(dc, label.c_str(), -1, &name,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }

  BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
  SelectObject(dc, oldFont);
  SelectObject(dc, oldBitmap);
  DeleteObject(bitmap);
  DeleteDC(dc);
}

void paintDrives(HDC target) {
  RECT client;
  GetClientRect(g.hwndDrives, &client);
  const int width = client.right;
  const int height = client.bottom;

  HDC dc = CreateCompatibleDC(target);
  HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
  HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
  SetBkMode(dc, TRANSPARENT);

  fillRect(dc, client, kBackground);
  SetDCBrushColor(dc, kFrame);
  FrameRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

  HGDIOBJ oldFont = SelectObject(dc, g.fontDrives);
  const int pad = dscale(10);
  const int rowPitch = dscale(20);
  const int rowHeight = dscale(18);
  const UINT format = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
  int y = pad;

  if (g.drives.empty()) {
    RECT row{pad, y, width - pad, y + rowHeight};
    SetTextColor(dc, kTextDim);
    DrawTextW(dc, L"Reading drives\u2026", -1, &row, DT_LEFT | format);
  }

  const bool details = g.settings.driveDetails != 0;
  for (const DriveInfo& drive : g.drives) {
    RECT row{pad, y, width - pad, y + rowHeight};
    y += rowPitch;

    // Health: a strip at the left end of the row.
    RECT strip{row.left, row.top, row.left + dscale(3), row.bottom};
    fillRect(dc, strip, healthColour(drive.health));

    // A bar on a track: how full the drive is, or with details how worn the disk.
    RECT track{strip.right + dscale(2), row.top, row.right, row.bottom};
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
    RECT value{row.right - dscale(5) - std::min<int>(extent.cx, widest), row.top,
               row.right - dscale(5), row.bottom};
    SetTextColor(dc, !drive.available ? kTextDim
                                      : (details && unwell ? healthColour(drive.health) : kText));
    DrawTextW(dc, text.c_str(), -1, &value, DT_RIGHT | DT_END_ELLIPSIS | format);

    const std::wstring& what = details && !drive.device.empty() ? drive.device : drive.label;
    std::wstring label{drive.letter, L':'};
    if (!what.empty()) label += L"  " + what;
    SetTextColor(dc, unwell ? healthColour(drive.health)  // the name too: the strip is small
                            : (drive.available ? kText : kTextDim));
    RECT name{track.left + dscale(5), row.top, value.left - dscale(6), row.bottom};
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

void fillTrayData(NOTIFYICONDATAW& data) {
  data = NOTIFYICONDATAW{};
  data.cbSize = sizeof(data);
  data.hWnd = g.hwnd;
  data.uID = 1;
  data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  data.uCallbackMessage = kTrayMessage;
  data.hIcon = g.trayIcon;

  std::wstring tip = kAppName;
  if (g.haveSample) {
    wchar_t line[96];
    swprintf(line, 96, L"CPU %.0f%%", g.sample.total);
    tip = line;
    for (size_t i = 0; i < g.sample.groups.size() && i < 3; ++i) {
      wchar_t value[24];
      formatPercent(value, 24, g.sample.groups[i].percent);
      tip += L"\n" + groupLabel(g.sample.groups[i]) + L"  " + value;
    }
  }
  wcsncpy(data.szTip, tip.c_str(), ARRAYSIZE(data.szTip) - 1);
}

void updateTray(bool add) {
  HICON fresh = makeTrayIcon(g.haveSample ? g.sample.total : 0.0,
                             g.alert ? kHot : loadColour(g.sample.total));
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

void showBalloon(const wchar_t* title, const std::wstring& info) {
  NOTIFYICONDATAW data;
  fillTrayData(data);
  data.uFlags |= NIF_INFO;
  data.dwInfoFlags = NIIF_WARNING;
  wcsncpy(data.szInfoTitle, title, ARRAYSIZE(data.szInfoTitle) - 1);
  wcsncpy(data.szInfo, info.c_str(), ARRAYSIZE(data.szInfo) - 1);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

void showNotification() {
  wchar_t message[200];
  swprintf(message, 200, L"CPU at %.0f%% for %d s.", g.sample.total, g.settings.alertSeconds);
  std::wstring info = message;
  if (!g.sample.groups.empty()) {
    wchar_t value[24];
    formatPercent(value, 24, g.sample.groups[0].percent);
    info += L" Busiest: " + groupLabel(g.sample.groups[0]) + L" (" + value + L").";
  }
  showBalloon(L"High CPU load", info);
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

// Both windows share always on top, click-through and opacity.
void applyWindowStyle() {
  applyWindowStyle(g.hwnd);
  applyWindowStyle(g.hwndDrives);
}

void placeDefault() {
  RECT work{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const SIZE size = widgetSize();
  g.settings.x = work.right - size.cx - scale(16);
  g.settings.y = work.top + scale(16);
}

// Keeps the saved position if a monitor still shows it, else moves to the default.
void ensureOnScreen() {
  const SIZE size = widgetSize();
  RECT rc{g.settings.x, g.settings.y, g.settings.x + size.cx, g.settings.y + size.cy};
  if (g.settings.x == kNoPosition || !MonitorFromRect(&rc, MONITOR_DEFAULTTONULL)) placeDefault();
}

void layoutWindow() {
  const SIZE size = widgetSize();
  SetWindowPos(g.hwnd, nullptr, g.settings.x, g.settings.y, size.cx, size.cy,
               SWP_NOZORDER | SWP_NOACTIVATE);
  InvalidateRect(g.hwnd, nullptr, FALSE);
}

// Below the widget, or above it where there is no room below.
void placeDrivesDefault() {
  const SIZE widget = widgetSize();
  const SIZE size = drivesSize();
  g.settings.drivesX = g.settings.x;
  g.settings.drivesY = g.settings.y + widget.cy + scale(8);

  MONITORINFO info{};
  info.cbSize = sizeof(info);
  const POINT corner{g.settings.x, g.settings.y};
  if (GetMonitorInfoW(MonitorFromPoint(corner, MONITOR_DEFAULTTONEAREST), &info) &&
      g.settings.drivesY + size.cy > info.rcWork.bottom &&
      g.settings.y - size.cy - scale(8) >= info.rcWork.top)
    g.settings.drivesY = g.settings.y - size.cy - scale(8);
}

void ensureDrivesOnScreen() {
  const SIZE size = drivesSize();
  RECT rc{g.settings.drivesX, g.settings.drivesY, g.settings.drivesX + size.cx,
          g.settings.drivesY + size.cy};
  if (g.settings.drivesX == kNoPosition || !MonitorFromRect(&rc, MONITOR_DEFAULTTONULL))
    placeDrivesDefault();
}

void layoutDrives() {
  const SIZE size = drivesSize();
  SetWindowPos(g.hwndDrives, nullptr, g.settings.drivesX, g.settings.drivesY, size.cx, size.cy,
               SWP_NOZORDER | SWP_NOACTIVATE);
  InvalidateRect(g.hwndDrives, nullptr, FALSE);
}

// Shows or hides both windows as the settings say.
void showWindows() {
  const Settings& s = g.settings;
  ShowWindow(g.hwnd, s.visible ? SW_SHOWNOACTIVATE : SW_HIDE);
  ShowWindow(g.hwndDrives, s.visible && s.drives ? SW_SHOWNOACTIVATE : SW_HIDE);
  if (s.visible) applyWindowStyle();
}

void setVisible(bool visible) {
  g.settings.visible = visible;
  showWindows();
}

void restartTimer() { SetTimer(g.hwnd, kTimerId, static_cast<UINT>(g.settings.intervalMs), nullptr); }

// ---------------------------------------------------------------- sampling

void tick() {
  Sample fresh;
  if (!g.sampler.sample(fresh)) return;
  g.sample = std::move(fresh);
  g.haveSample = true;

  g.history.push_back(g.sample.total);
  while (g.history.size() > kHistory) g.history.pop_front();

  if (g.sample.total >= g.settings.alertPercent) {
    const ULONGLONG now = GetTickCount64();
    if (g.highSince == 0) g.highSince = now;
    g.alert = now - g.highSince >= static_cast<ULONGLONG>(g.settings.alertSeconds) * 1000;
  } else {
    g.highSince = 0;
    g.alert = false;
    g.notified = false;
  }

  updateTray(false);
  if (g.alert && g.settings.notify && !g.notified) {
    g.notified = true;
    showNotification();
  }
  if (g.settings.visible) InvalidateRect(g.hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- drives

// Called on the monitor's thread.
void drivesChanged() { PostMessageW(g.hwnd, kDrivesMessage, 0, 0); }

// A notification when Windows starts to report a drive as not healthy, also
// while the windows are hidden. Once per drive and state.
void checkDriveHealth() {
  bool present[26] = {};
  std::wstring info;
  for (const DriveInfo& drive : g.drives) {
    const int index = drive.letter - L'A';
    if (index < 0 || index >= 26) continue;
    present[index] = true;
    if (drive.health == DriveHealth::Unknown) continue;  // a query failed: keep what was seen
    if (drive.health >= DriveHealth::Warning && drive.health != g.healthSeen[index]) {
      if (!info.empty()) info += L"\n";
      info += std::wstring{drive.letter, L':', L' '} + healthName(drive.health);
      if (!drive.problem.empty()) info += L", " + drive.problem;
      if (!drive.device.empty()) info += L" (" + drive.device + L")";
    }
    g.healthSeen[index] = drive.health;
  }
  for (int i = 0; i < 26; ++i)
    if (!present[i]) g.healthSeen[i] = DriveHealth::Unknown;
  if (!info.empty()) showBalloon(L"Drive health", info);
}

void onDrivesChanged() {
  if (!g.settings.drives) return;
  g.drives = currentDrives();
  checkDriveHealth();
  layoutDrives();  // the number of rows may have changed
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

// ---------------------------------------------------------------- menu

void onCommand(UINT id) {
  Settings& s = g.settings;
  if (id >= IDM_ROWS && id < IDM_ROWS + 100) {
    s.rows = static_cast<int>(id - IDM_ROWS);
    layoutWindow();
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
        InvalidateRect(g.hwndDrives, nullptr, FALSE);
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
        InvalidateRect(g.hwnd, nullptr, FALSE);
        break;
      case IDM_DESCRIPTIONS:
        s.descriptions = !s.descriptions;
        InvalidateRect(g.hwnd, nullptr, FALSE);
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
        placeDefault();
        layoutWindow();
        placeDrivesDefault();
        layoutDrives();
        if (!s.visible) setVisible(true);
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

  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"CpuWidget " CPUWIDGET_VERSION);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, checked(s.visible), IDM_SHOW, L"Show widget");
  AppendMenuW(menu, checked(s.drives), IDM_DRIVES, L"Show drives");
  AppendMenuW(menu, checked(s.driveDetails), IDM_DRIVEDETAILS, L"Show disk details");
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

// The drives window: drag to move, click on a row for the disk details,
// double click on a row to open the drive.
LRESULT CALLBACK drivesProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      paintDrives(dc);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    case WM_LBUTTONDOWN:
      g.drivesPressed = true;
      g.drivesPressPoint = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      SetCapture(hwnd);
      return 0;

    case WM_MOUSEMOVE:
      if (g.drivesPressed) {
        const int dx = GET_X_LPARAM(lParam) - g.drivesPressPoint.x;
        const int dy = GET_Y_LPARAM(lParam) - g.drivesPressPoint.y;
        if (abs(dx) > GetSystemMetrics(SM_CXDRAG) || abs(dy) > GetSystemMetrics(SM_CYDRAG)) {
          g.drivesPressed = false;
          ReleaseCapture();
          SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
      }
      return 0;

    case WM_LBUTTONUP:
      if (g.drivesPressed) {
        g.drivesPressed = false;
        ReleaseCapture();
        if (driveAt(GET_Y_LPARAM(lParam))) onCommand(IDM_DRIVEDETAILS);
      }
      return 0;

    case WM_CAPTURECHANGED:
      g.drivesPressed = false;
      return 0;

    case WM_LBUTTONDBLCLK:
      if (const DriveInfo* drive = driveAt(GET_Y_LPARAM(lParam))) {
        onCommand(IDM_DRIVEDETAILS);  // undo what the first of the two clicks switched
        const wchar_t root[] = {drive->letter, L':', L'\\', 0};
        ShellExecuteW(nullptr, L"open", root, nullptr, nullptr, SW_SHOWNORMAL);
      }
      return 0;

    case WM_RBUTTONUP:
      showMenu();
      return 0;

    case WM_EXITSIZEMOVE: {
      RECT rc;
      GetWindowRect(hwnd, &rc);
      g.settings.drivesX = rc.left;
      g.settings.drivesY = rc.top;
      saveSettings();
      return 0;
    }

    case WM_DPICHANGED: {
      g.drivesDpi = HIWORD(wParam);
      createDrivesFont();
      const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
      g.settings.drivesX = suggested->left;
      g.settings.drivesY = suggested->top;
      layoutDrives();
      return 0;
    }

    case WM_CLOSE:
      return 0;  // it goes with the main window
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == g.taskbarCreated && g.taskbarCreated != 0) {
    updateTray(true);  // Explorer restarted: the icon is gone
    return 0;
  }

  switch (message) {
    case WM_TIMER:
      if (wParam == kTimerId) tick();
      return 0;

    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      paint(dc);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    // Left button: a click on the rows switches between names and descriptions,
    // a drag anywhere moves the widget. Which one it is shows only once the
    // mouse moves or the button comes up, so the press is remembered here.
    case WM_LBUTTONDOWN:
      g.pressed = true;
      g.pressPoint = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      SetCapture(hwnd);
      return 0;

    case WM_MOUSEMOVE:
      if (g.pressed) {
        const int dx = GET_X_LPARAM(lParam) - g.pressPoint.x;
        const int dy = GET_Y_LPARAM(lParam) - g.pressPoint.y;
        if (abs(dx) > GetSystemMetrics(SM_CXDRAG) || abs(dy) > GetSystemMetrics(SM_CYDRAG)) {
          g.pressed = false;
          ReleaseCapture();
          SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);  // let Windows move the window
        }
      }
      return 0;

    case WM_LBUTTONUP:
      if (g.pressed) {
        g.pressed = false;
        ReleaseCapture();
        if (GET_Y_LPARAM(lParam) >= rowsTop()) onCommand(IDM_DESCRIPTIONS);
      }
      return 0;

    case WM_CAPTURECHANGED:
      g.pressed = false;
      return 0;

    case WM_LBUTTONDBLCLK:
      if (GET_Y_LPARAM(lParam) < rowsTop()) {
        onCommand(IDM_TASKMGR);  // double click on the header
      } else {
        g.pressed = true;  // on the rows it is just a second click
        g.pressPoint = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        SetCapture(hwnd);
      }
      return 0;

    case WM_RBUTTONUP:
      showMenu();
      return 0;

    case WM_EXITSIZEMOVE: {
      RECT rc;
      GetWindowRect(hwnd, &rc);
      g.settings.x = rc.left;
      g.settings.y = rc.top;
      saveSettings();
      return 0;
    }

    case WM_DPICHANGED: {
      g.dpi = HIWORD(wParam);
      createFonts();
      const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
      g.settings.x = suggested->left;
      g.settings.y = suggested->top;
      layoutWindow();
      return 0;
    }

    case WM_DISPLAYCHANGE:
      ensureOnScreen();
      layoutWindow();
      ensureDrivesOnScreen();
      layoutDrives();
      return 0;

    case kDrivesMessage:
      onDrivesChanged();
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
      DestroyWindow(g.hwndDrives);
      saveSettings();
      removeTray();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, message, wParam, lParam);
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
  wc.lpfnWndProc = drivesProc;
  wc.lpszClassName = kDrivesClassName;
  if (!RegisterClassExW(&wc)) return 1;

  g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  g.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE, kClassName,
                           kAppName, WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
  g.hwndDrives = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
                                 kDrivesClassName, L"CpuWidget drives", WS_POPUP, 0, 0, 100, 100,
                                 nullptr, nullptr, instance, nullptr);
  if (!g.hwnd || !g.hwndDrives) return 1;

  // Rounded corners on Windows 11; ignored on Windows 10.
  const DWORD roundCorners = 2;  // DWMWCP_ROUND
  for (HWND hwnd : {g.hwnd, g.hwndDrives})
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &roundCorners,
                          sizeof(roundCorners));

  ensureOnScreen();  // needs a first guess of the DPI: 96
  SetWindowPos(g.hwnd, nullptr, g.settings.x, g.settings.y, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  g.dpi = GetDpiForWindow(g.hwnd);  // now of the monitor the widget is on
  createFonts();
  ensureOnScreen();
  layoutWindow();

  ensureDrivesOnScreen();  // the same steps for the drives window
  SetWindowPos(g.hwndDrives, nullptr, g.settings.drivesX, g.settings.drivesY, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  g.drivesDpi = GetDpiForWindow(g.hwndDrives);
  createDrivesFont();
  ensureDrivesOnScreen();
  layoutDrives();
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

  if (g.fontBig) DeleteObject(g.fontBig);
  if (g.fontText) DeleteObject(g.fontText);
  if (g.fontDrives) DeleteObject(g.fontDrives);
  if (mutex) CloseHandle(mutex);
  return 0;
}
