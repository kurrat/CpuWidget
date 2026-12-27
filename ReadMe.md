# CpuWidget

A small Windows tray program with a desktop widget. It shows the current CPU load
and the processes that use the most CPU, grouped by name: twelve `cl.exe` appear
as one line, `cl ×12`.

It is meant for keeping an eye on compilations and for noticing early when
something starts to hog the CPU, without opening Task Manager.

One exe of about 340 KB, no installer, no DLLs. Windows 10 or 11, x64.

## Use
Start `CpuWidget.exe`. A widget appears in the top right corner and an icon in the tray.

| Where | Action | Effect |
| --- | --- | --- |
| Widget | Drag | Move it; the position is remembered |
| Widget | Right click | Menu |
| Widget | Click on the rows | Switch between exe names and descriptions |
| Widget | Double click on the header | Open Task Manager |
| Tray icon | Left click | Show or hide the widget |
| Tray icon | Right click | Menu |
| Tray icon | Hover | Total load and the three busiest groups |

The widget shows the total load as a number, a graph of the last 60 samples, and
one row per group with its share. The tray icon is a bar as high as the load.

Colours: green below 60 %, amber from 60 %, red from 85 %.

### Menu
- **Show widget**, **Always on top**, **Opacity**.
- **Click-through**: mouse clicks pass through the widget. Use the tray icon to get the menu back.
- **Refresh every**: 0.5, 1, 2 or 5 seconds.
- **Rows**: how many groups to list.
- **Show descriptions**: list each group by the description stored in its exe
  (`Microsoft Defender Antimalware Service` instead of `MsMpEng`), as Task Manager does.
  The same as a click on the rows. An exe without a description keeps its name.
- **Percent of one core**: show the rows as in `top` on Linux, where 100 % is one
  fully used core. Otherwise 100 % is the whole machine.
- **Notify on sustained high load**: a tray notification when the alert starts (see below).
- **Start with Windows**: adds or removes a value under
  `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
- **Open Task Manager**, **Reset position**, **Exit**.

### Early warning
When the total load stays at or above `AlertPercent` (85) for `AlertSeconds` (20),
the big number and the tray icon turn red until the load drops again. With
**Notify on sustained high load** on, a notification also names the busiest group.
It is off by default, because a long build would trigger it every time.

### Settings
Settings are kept in `CpuWidget.ini` next to the exe, written when a setting
changes and on exit. `AlertPercent` and `AlertSeconds` have no menu entry: exit
CpuWidget, edit the ini, start it again.

## Build
Needs MSYS2 with the UCRT64 toolchain in `C:\msys64\ucrt64\bin`
(`mingw-w64-ucrt-x86_64-gcc`, `-cmake`, `-ninja`).

```
build_gcc.bat
```

The result is `build\mingw-x64\bin\CpuWidget.exe`. Exit a running CpuWidget
first; Windows locks the exe while it runs.

`tools\make_icon.ps1` regenerates `src\app.ico`.

## How it measures
- Once per refresh, `NtQuerySystemInformation(SystemProcessInformation)` returns
  every process with its CPU time. The widget compares this with the previous
  snapshot and sums the differences by image name. No admin rights are needed,
  and system processes are included.
- The total comes from `GetSystemTimes`.
- Descriptions come from the version resource of the exe. Each name is looked up
  once, when it first appears in a row while descriptions are shown, and then kept
  in memory.

## Limits
- A process that starts and exits between two snapshots is not counted. During a
  build with many short compiler runs, the rows can add up to less than the total.
  A shorter refresh interval reduces this.
- The total is based on CPU time. Task Manager's headline figure uses a different
  counter and can read a few percent higher.
- Time spent in interrupts counts in the total but belongs to no process.
- Processes are grouped by name only, so unrelated programs with the same exe
  name share a row.

## Source layout
| Path | What |
| --- | --- |
| `src/Sampler.h`, `.cpp` | Measuring; no UI |
| `src/Descriptions.h`, `.cpp` | File description per exe name, cached |
| `src/main.cpp` | Window, painting, tray, menu, settings |
| `src/CpuWidget.rc`, `app.manifest`, `app.ico` | Version info, DPI awareness, icon |
| `tools/make_icon.ps1` | Draws the icon |
| `PLAN.md` | Scope of version 1.0 and ideas for later |
