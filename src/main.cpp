// CpuWidget — tray icon + desktop widget showing CPU load and the busiest
// processes, grouped by name. Window, painting, tray, menu and settings.

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <deque>
#include <string>

#include "Descriptions.h"
#include "Sampler.h"
#include "resource.h"

namespace {

const wchar_t kClassName[] = L"CpuWidgetWindow";
const wchar_t kAppName[] = L"CpuWidget";
const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const UINT kTrayMessage = WM_APP + 1;
const UINT_PTR kTimerId = 1;
const size_t kHistory = 60;
const int kNoPosition = -100000;

enum MenuId : UINT {
  IDM_SHOW = 100,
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

void createFonts() {
  if (g.fontBig) DeleteObject(g.fontBig);
  if (g.fontText) DeleteObject(g.fontText);
  g.fontBig = CreateFontW(-scale(26), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Segoe UI");
  g.fontText = CreateFontW(-scale(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH, L"Segoe UI");
}

int rowsTop() { return scale(10) + scale(42); }

SIZE widgetSize() {
  const int pad = scale(10);
  return SIZE{scale(236), pad + scale(42) + g.settings.rows * scale(20) + pad - scale(2)};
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

void showNotification() {
  NOTIFYICONDATAW data;
  fillTrayData(data);
  data.uFlags |= NIF_INFO;
  data.dwInfoFlags = NIIF_WARNING;
  wcscpy(data.szInfoTitle, L"High CPU load");

  wchar_t message[200];
  swprintf(message, 200, L"CPU at %.0f%% for %d s.", g.sample.total, g.settings.alertSeconds);
  std::wstring info = message;
  if (!g.sample.groups.empty()) {
    wchar_t value[24];
    formatPercent(value, 24, g.sample.groups[0].percent);
    info += L" Busiest: " + groupLabel(g.sample.groups[0]) + L" (" + value + L").";
  }
  wcsncpy(data.szInfo, info.c_str(), ARRAYSIZE(data.szInfo) - 1);
  Shell_NotifyIconW(NIM_MODIFY, &data);
}

// ---------------------------------------------------------------- window state

void applyWindowStyle() {
  const Settings& s = g.settings;
  LONG_PTR ex = GetWindowLongPtrW(g.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST;
  ex |= WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE;
  if (s.clickThrough) ex |= WS_EX_TRANSPARENT;
  SetWindowLongPtrW(g.hwnd, GWL_EXSTYLE, ex);
  SetLayeredWindowAttributes(g.hwnd, 0, static_cast<BYTE>(s.opacity * 255 / 100), LWA_ALPHA);
  SetWindowPos(g.hwnd, s.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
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

void setVisible(bool visible) {
  g.settings.visible = visible;
  ShowWindow(g.hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
  if (visible) applyWindowStyle();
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
  AppendMenuW(menu, checked(s.visible), IDM_SHOW, L"Show widget");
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

// ---------------------------------------------------------------- window procedure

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
      return 0;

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

  g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  g.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE, kClassName,
                           kAppName, WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
  if (!g.hwnd) return 1;

  // Rounded corners on Windows 11; ignored on Windows 10.
  const DWORD roundCorners = 2;  // DWMWCP_ROUND
  DwmSetWindowAttribute(g.hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &roundCorners,
                        sizeof(roundCorners));

  ensureOnScreen();  // needs a first guess of the DPI: 96
  SetWindowPos(g.hwnd, nullptr, g.settings.x, g.settings.y, 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  g.dpi = GetDpiForWindow(g.hwnd);  // now of the monitor the widget is on
  createFonts();
  ensureOnScreen();
  layoutWindow();
  applyWindowStyle();

  Sample ignored;
  g.sampler.sample(ignored);  // first snapshot: later ones are compared with it
  updateTray(true);
  restartTimer();
  if (g.settings.visible) ShowWindow(g.hwnd, SW_SHOWNOACTIVATE);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  if (g.fontBig) DeleteObject(g.fontBig);
  if (g.fontText) DeleteObject(g.fontText);
  if (mutex) CloseHandle(mutex);
  return 0;
}
