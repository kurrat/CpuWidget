# CpuWidget

A small Windows tray program with a desktop widget. It shows the current CPU load
and the processes that use the most CPU, grouped by name: twelve `cl.exe` appear
as one line, `cl ×12`.

It is meant for keeping an eye on compilations and for noticing early when
something starts to hog the CPU, without opening Task Manager.

An optional second window lists the local and the mapped network drives with
their free space and health, as "This PC" in Explorer does.

One exe of about 400 KB, no installer, no DLLs. Windows 10 or 11, x64.

## Use
Start `CpuWidget.exe`. A widget appears in the top right corner and an icon in the tray.

| Where | Action | Effect |
| --- | --- | --- |
| Widget | Drag | Move it; the position is remembered |
| Widget | Right click | Menu |
| Widget | Click on the rows | Switch between exe names and descriptions |
| Widget | Double click on the header | Open Task Manager |
| Drives window | Drag | Move it; the position is remembered |
| Drives window | Right click | Menu |
| Drives window | Click on a row | Switch between free space and disk details |
| Drives window | Double click on a row | Open the drive in Explorer |
| Tray icon | Left click | Show or hide the widget and the drives window |
| Tray icon | Right click | Menu |
| Tray icon | Hover | Total load and the three busiest groups |

The widget shows the total load as a number, a graph of the last 60 samples, and
one row per group with its share. The tray icon is a bar as high as the load.

Colours: green below 60 %, amber from 60 %, red from 85 %.

### Menu
- The first line shows the version.
- **Show widget**, **Always on top**, **Opacity**. They apply to both windows.
- **Show drives**: the drives window (see below). Off by default.
- **Show disk details**: the rows of the drives window show the disk instead of
  the free space. The same as a click on a row.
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

### Drives window
One row per drive with a letter: hard disks, sticks and card readers with a
medium in them, RAM disks and mapped network drives. CD drives are left out.
A new window appears below the widget; it is as wide and moves on its own.

- The bar shows how full the drive is: green, amber from 75 %, red from 90 %
  (where Explorer turns red). The number is the free space.
- The strip at the left end of a row is the health of the disk the drive lies on:
  green healthy, amber warning, red unhealthy, grey unknown. Network drives and
  RAM disks have none.
- When a disk turns to warning or unhealthy, the name of its drives takes that
  colour and a tray notification names the drive, the reason and the disk. This
  also happens while the windows are hidden, as long as **Show drives** is on.
- A network drive whose server does not answer is listed as `offline`.

Health is the worse of two sources:
- The status that Windows shows under Settings > System > Storage > Disks &
  volumes and that `Get-PhysicalDisk` prints.
- The disk's own values, so that the warning comes before Windows gives one:

  | Disk | Warning | Unhealthy |
  | --- | --- | --- |
  | NVMe | spare low, too hot, backup failed, any media error, 90 % or more worn | reliability degraded, read-only |
  | SATA | any reallocated, pending or uncorrectable sector | failure predicted by the disk |

With **Show disk details** a row shows the model of the disk (for a network
drive the share), its temperature and how worn an SSD is, and the bar shows the
wear. In place of these stands the reason, if the disk is not healthy.

Local drives are read every 15 seconds, network drives every 2 minutes, the
disks' values every 5 minutes, the status of Windows every 30 minutes, and all of
them when a drive is plugged in, removed or mapped.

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

The version is set once, in `project(CpuWidget VERSION ...)` in `CMakeLists.txt`.
CMake writes it into a generated `version.h`, which feeds the version info of the
exe and the first line of the menu.

## How it measures
- Once per refresh, `NtQuerySystemInformation(SystemProcessInformation)` returns
  every process with its CPU time. The widget compares this with the previous
  snapshot and sums the differences by image name. No admin rights are needed,
  and system processes are included.
- The total comes from `GetSystemTimes`.
- Descriptions come from the version resource of the exe. Each name is looked up
  once, when it first appears in a row while descriptions are shown, and then kept
  in memory.

- Drives are read on a second thread, so a network drive that hangs does not
  freeze the windows or the CPU display. The status of Windows comes from its
  storage service through WMI (`MSFT_Disk` and `MSFT_PhysicalDisk`). The disks'
  own values are the NVMe health log (`IOCTL_STORAGE_QUERY_PROPERTY`) and the
  SMART attributes of SATA disks (`IOCTL_STORAGE_PREDICT_FAILURE`). None of this
  needs admin rights.

## Limits
- A process that starts and exits between two snapshots is not counted. During a
  build with many short compiler runs, the rows can add up to less than the total.
  A shorter refresh interval reduces this.
- The total is based on CPU time. Task Manager's headline figure uses a different
  counter and can read a few percent higher.
- Time spent in interrupts counts in the total but belongs to no process.
- Processes are grouped by name only, so unrelated programs with the same exe
  name share a row.
- The wear of a SATA SSD is shown only where the makers agree on the attribute
  (Samsung, Micron and Crucial, and disks with "SSD life left"), and it never
  raises a warning. Disks behind most USB adapters give no values at all.
- An NVMe media error or a reallocated sector is counted for the life of the
  disk, so such a disk stays amber.
- A drive without a letter (mounted into a folder) is not listed.

## Source layout
| Path | What |
| --- | --- |
| `src/Sampler.h`, `.cpp` | Measuring; no UI |
| `src/Descriptions.h`, `.cpp` | File description per exe name, cached |
| `src/Drives.h`, `.cpp` | Free space and health of the drives, on its own thread; no UI |
| `src/main.cpp` | Windows, painting, tray, menu, settings |
| `src/CpuWidget.rc`, `app.manifest`, `app.ico` | Version info, DPI awareness, icon |
| `src/version.h.in` | Template for the generated `version.h` |
| `tools/make_icon.ps1` | Draws the icon |
| `PLAN.md` | Scope of version 1.0 and ideas for later |
