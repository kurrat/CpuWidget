# CpuWidget — plan

A small standalone Windows exe: a tray icon plus a desktop widget that shows the
current CPU load and the processes using the most CPU, grouped by name.

## Goals
- Watch compilations and spot a CPU hog without opening Task Manager.
- One exe, no installer, no DLLs next to it, settings in an ini beside the exe.
- Negligible own load (well under 1 % CPU at a 1 s refresh).

Versions 1.1 to 1.3 added the drives and network windows, memory and other PCs;
`ReadMe.md` describes the present state.

## Version 1.0
1. Build setup: CMake + Ninja with MSYS2 UCRT64 gcc, as in LogView; `build_gcc.bat`.
2. Sampler: `NtQuerySystemInformation(SystemProcessInformation)` once per tick,
   CPU-time deltas per process (keyed by PID + creation time), summed by image name.
   Total load from `GetSystemTimes`.
3. Widget: borderless layered tool window, draggable, drawn with GDI (double buffered).
   Big total percentage, a 60-sample history graph, top N groups as `name ×count  pct`
   with a bar behind each row. Per-monitor DPI aware.
4. Tray: icon drawn live as a CPU bar, tooltip with the top three groups,
   left click shows/hides the widget, right click opens the menu.
5. Menu: show, always on top, click-through, opacity, refresh interval, rows,
   percent of one core, notify on sustained load, start with Windows,
   Task Manager, reset position, exit.
6. Early warning: total load at or above a threshold for a set time turns the
   widget and tray icon red; optionally a tray notification naming the top group.
7. Settings: `CpuWidget.ini` next to the exe. Single instance.
8. Documentation: `ReadMe.md` (use, build, limits), `CLAUDE.md` (project rules).

## Layout
- `src/Sampler.h/.cpp` — measuring, no UI.
- `src/main.cpp` — window, painting, tray, menu, settings.
- `src/CpuWidget.rc`, `src/app.manifest`, `src/app.ico` — resources.
- `tools/make_icon.ps1` — regenerates `app.ico`.

## Known limits (accepted for 1.0)
- CPU time of a process that starts and exits between two samples is partly missed.
- The total is time based; Task Manager's headline figure can read a few percent higher.
- Interrupt/DPC time counts in the total but belongs to no process.

## Later, if wanted
- Per-group alert rules (e.g. one name above X cores for N seconds).
- I/O per group (it is in the process snapshot); click a row to end or inspect the group.
- Load per core as a strip of small bars; GPU load.
- Light theme, configurable colours.
- Screenshots for `ReadMe.md`: take them on a PC (or with sample data) that shows no private process, drive or share names.
