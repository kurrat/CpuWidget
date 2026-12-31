# CpuWidget

A small Windows tray program with a desktop widget. It shows the current CPU load,
the memory in use and the processes that use the most of either, grouped by name: twelve `cl.exe` appear
as one line, `cl ×12`.

It is meant for keeping an eye on compilations and for noticing early when
something starts to hog the CPU, without opening Task Manager.

An optional second window lists the local and the mapped network drives with
their free space, activity and health. A third one shows the traffic of each
network interface.

It can also watch other PCs, a server that nobody is logged on to for example:
each gets the same three windows: CPU, drives and network. On such a PC runs
`CpuWidgetAgent.exe`, a small Windows service that sends the figures.

Two exes, each on its own: no installer, no DLLs. Windows 10 or 11, x64.

[Download the latest release](https://github.com/kurrat/CpuWidget/releases/latest)

## Install
1. Download `CpuWidget-<version>-win-x64.zip` from the
   [latest release](https://github.com/kurrat/CpuWidget/releases/latest).
2. Unpack it into a folder you may write to, `C:\Tools\CpuWidget` for example. The
   settings are kept next to the exe, so `C:\Program Files` does not suit the widget.
3. Start `CpuWidget.exe`. A widget appears in the top right corner and an icon in
   the tray. Admin rights are not needed.
4. To have it start with Windows: right click > **Start with Windows**.

`CpuWidgetAgent.exe` is only needed to watch another PC, and belongs on that one:
see [Other PCs](#other-pcs).

The exes are not signed, so Windows may warn at the first start ("Windows protected
your PC"): **More info** > **Run anyway**. To check the download first, compare the
output of `Get-FileHash CpuWidget-<version>-win-x64.zip` in PowerShell with the
`.sha256` file of the release.

**Update**: exit CpuWidget (tray menu > **Exit**), replace the exe, start it again.
The settings stay. On a PC with the agent, run `CpuWidgetAgent uninstall` as
administrator, replace the exe and run `CpuWidgetAgent install` again, with the same
`--port` and `--allow` as before.

**Uninstall**: turn **Start with Windows** off, exit CpuWidget and delete the folder.
For the agent, run `CpuWidgetAgent uninstall` as administrator, then delete the exe.

## Use

| Where | Action | Effect |
| --- | --- | --- |
| Widget | Drag | Move it; the position is remembered |
| Widget | Right click | Menu |
| Widget | Click on the memory line or the rows | Switch the rows between CPU and memory use |
| Widget | Double click on the header | Open Task Manager |
| Drives window | Drag | Move it; the position is remembered |
| Drives window | Right click | Menu |
| Drives window | Click on a row | Show or hide the second lines with the activity |
| Drives window | Double click on a row | Open the drive in Explorer |
| Network window | Drag | Move it; the position is remembered |
| Network window | Right click | Menu |
| Network window | Click | Switch between traffic and details of the interface |
| Window of another PC | Drag, right click, click on a row | As in the window of this PC |
| Tray icon | Left click | Show or hide all windows |
| Tray icon | Right click | Menu |
| Tray icon | Hover | Total load and the three busiest groups |

The widget shows the total load as a number, a graph of the last 60 samples, a
line with the RAM in use, and one row per group with its share of the CPU or, after
a click, the memory it uses. A group is listed by the description stored in its exe
(`Microsoft Defender Antimalware Service` instead of `MsMpEng`), as Task Manager
does; an exe without a description keeps its name. The tray icon is a bar as high as the load.

The numbers are those of the moment, but the order of the CPU rows goes by the average
of about the last 10 seconds, and a row moves up only when it is clearly ahead, so
that the list stays readable. For a moment a lower number may stand above a higher
one. The tip of the tray icon lists the busiest groups of the moment.

A group that stops using the CPU turns grey after 3 seconds and leaves 3 seconds later.
Many programs do a little work every few seconds, though. The widget learns the rhythm
of those that keep coming back: such a group keeps its row, with 0.0 %, for twice its
usual pause, and its place goes by a longer average. So grey means that a group is
probably finished. It leaves after 30 seconds at the latest. The rhythms are kept in
memory only and forgotten after 5 minutes without the group.

Colours: green below 60 %, amber from 60 %, red from 85 %. The bar of the memory
line: amber from 75 %, red from 90 %.

### Menu
- The first line shows the version.
- **Show widget**, **Always on top**, **Opacity**. They apply to all windows.
- **Show drives**: the drives window (see below). Off by default.
- **Show drive activity**: a second line per drive in the drives windows (see below).
  The same as a click on a row. On by default.
- **Show network**: the network window (see below). Off by default.
- **Show network details**: its rows show the hardware and the speed of the link
  instead of the traffic. The same as a click in it.
- **Remotes**: the other PCs that are watched (see below).
- **Click-through**: mouse clicks pass through the windows. Use the tray icon to get the menu back.
- **Refresh every**: 0.5, 1, 2 or 5 seconds.
- **Rows**: how many groups to list.
- **Rows by memory use**: list the groups that use the most memory instead of CPU.
  The same as a click on the rows.
- **Percent of one core**: show the rows as in `top` on Linux, where 100 % is one
  fully used core. Otherwise 100 % is the whole machine.
- **Notify on high load or low memory**: a tray notification when an alert starts (see below).
- **Start with Windows**: adds or removes a value under
  `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
- **Open Task Manager**, **Reset position**, **Exit**.

### Early warning
When the total load stays at or above `AlertPercent` (85) for `AlertSeconds` (20),
the big number and the tray icon turn red until the load drops again. With
**Notify on high load or low memory** on, a notification also names the busiest group.
It is off by default, because a long build would trigger it every time.

Windows promises programs memory up to the commit limit: RAM and page file
together. When it is reached, programs fail, even if RAM is free. From 90 % of the
limit the memory line says so in amber, `RAM · commit 93%`, from 95 % in red. At
95 % the same menu entry gives a notification that names the largest group.

### Drives window
One row per drive with a letter: hard disks, sticks and card readers with a
medium in them, RAM disks and mapped network drives. CD drives are left out.
A new window appears below the widget; it is as wide and moves on its own.

- The bar shows how full the drive is: green, amber from 75 %, red from 90 %
  (where Explorer turns red). The number is the free space.
- The thin line along the lower edge of the bar is the activity: how much of the
  time the drive had something to do. Green, amber from 60 %, red from 85 %.
- The strip at the left end of a row is the health of the disk the drive lies on:
  green healthy, amber warning, red unhealthy, grey unknown. Network drives and
  RAM disks have none.
- When a disk turns to warning or unhealthy, the name of its drives takes that
  colour and shows the reason instead of the label, and a tray notification names the
  drive, the reason and the disk. This also happens while the windows are hidden, as
  long as **Show drives** is on.
- A network drive whose server does not answer is listed as `offline`.

Health is the worse of two sources:
- The status that Windows shows under Settings > System > Storage > Disks &
  volumes and that `Get-PhysicalDisk` prints.
- The disk's own values, so that the warning comes before Windows gives one:

  | Disk | Warning | Unhealthy |
  | --- | --- | --- |
  | NVMe | spare low, too hot, backup failed, any media error, 90 % or more worn | reliability degraded, read-only |
  | SATA | any reallocated, pending or uncorrectable sector | failure predicted by the disk |

With **Show drive activity** a drive has a second line: what is read (R) and written
(W) per second, and the temperature of the disk. Network drives and most RAM disks
have no such figures and stay at one line. While Windows has the disk switched off,
the line says `sleeping`. A rate is grey at 0, white above, and blue from 10 MB per second.

A high temperature has a coloured ground: amber when the disk is warm, red when it
is hot. It also shows, in the first line, while the second lines are off. The limits
are the ones the disk reports itself. Where it reports only one, the other is 10 °C
from it, and amber starts at least 5 °C below red. Where it reports none:

| Disk | Amber from | Red from |
| --- | --- | --- |
| NVMe | 70 °C | 80 °C |
| SATA SSD | 60 °C | 70 °C |
| Hard disk | 50 °C | 60 °C |

Local drives are read every 15 seconds, network drives every 2 minutes, the disks'
values every minute, the status of Windows every 30 minutes, and all of them when a
drive is plugged in, removed or mapped.

Reading its values may wake a sleeping hard disk or keep it from falling asleep.
Hard disks are therefore read every 5 minutes while they are in use and every 30
minutes when they are not. A disk that Windows has switched off is not asked at all.
Windows does not know of a disk that went to sleep by itself, as many in USB cases
do; such a one may wake up every 30 minutes.

### Network window
One row per connected network interface: network cards first, then virtual ones
(VPN, Hyper-V). A new window appears below the drives window or the widget.

- The arrows are what is received (down) and sent (up) per second, in bytes as for
  the drives: 1 Gbps is about 119 MB per second.
- A rate is grey at 0, white in KB, and blue from 1 MB per second, so that a
  download stands out.
- The bar is the share of the link's speed, of the busier of the two directions.
- With details a row shows the name of the hardware and the speed of the link.
- An interface that is plugged in appears within 5 seconds.

### Other PCs
On the PC to be watched, copy `CpuWidgetAgent.exe` into a folder that is not in
a user's profile, `C:\Program Files\CpuWidget` for example, open a command prompt
with "Run as administrator" there and run

```
CpuWidgetAgent install
```

This installs the service "CpuWidget Agent", which starts with Windows, adds a
firewall rule for it, and starts it. Nobody has to be logged on.

Then on the PC with the widget: menu > **Remotes** > **Add…**, and enter the
name or the IP address of the other PC. Up to 8 PCs can be added.

- Each PC gets a CPU window and a drives window, and a network window if you turn
  it on. They show the name of the PC and otherwise look and behave like those of this PC. New ones appear beside
  the widget; each moves on its own and keeps its place.
- **Remotes** has an entry per PC with **Show CPU**, **Show drives**,
  **Show network** and **Remove**, and **Rows** for the CPU windows of all other PCs. With 0 rows
  such a window shows only the number, the graph and the memory line.
- While a PC does not answer, its windows say `offline`. The widget tries again
  every 5 seconds.
- The early warning and the drive health notifications work for the other PCs
  too and name the PC. The tray icon and its tip are about this PC only.
- Memory, activity and network need an agent of version 1.2 or later, the colours of
  the temperature 1.3, `sleeping` 1.3.1. With an older one the widget shows the rest:
  update the agent (see [Install](#install)).
- What the rows show and **Percent of one core** apply to all windows. A double click
  opens nothing in the windows of another PC.

The agent:

| Command | Effect |
| --- | --- |
| `CpuWidgetAgent install [--port N] [--allow ADDRESSES]` | Install and start the service, add the firewall rule. Run again to change the port or the addresses, or after replacing the exe with a newer one |
| `CpuWidgetAgent uninstall` | Stop and remove the service and the firewall rule |
| `CpuWidgetAgent run [--port N] [--allow ADDRESSES]` | Run in the console until Ctrl+C, without a service |

- `--port`: the TCP port, 28765 if not given. For another port enter the PC as
  `name:port` in the widget.
- `--allow`: who may connect. Entries separated by commas: IP addresses, subnets
  (`10.0.0.0/8`), names of PCs, `LocalSubnet` (the networks the PC is in) or
  `any`. If not given, `LocalSubnet`. Example: `--allow 192.168.1.20,desk`.
  - The agent turns away every connection from an address that is not in the
    list, before it sends anything. A program on the PC itself is always let in.
  - The firewall rule gets the same list. It cannot hold names: with a name in
    the list the rule lets the local subnet in and the agent does the precise
    check, so a PC that is named must be in the local subnet. Give a PC in
    another network by its address.
  - A name is looked up again every minute, so it follows a PC whose address
    changes. A PC with a fixed address is best given by that address.
- The service runs as "Local Service", an account without rights. It measures
  once a second while a widget is connected and nothing otherwise.
- The agent only sends; it reads nothing that comes in over the network. What it
  sends is not encrypted and there is no password: a PC that `--allow` lets in
  can read the load, the process names, the drives and the names and the traffic of
  the network interfaces of the PC, and so can
  someone in your network who takes over the address of such a PC.

### Settings
Settings are kept in `CpuWidget.ini` next to the exe, written when a setting
changes and on exit. `AlertPercent` and `AlertSeconds` have no menu entry: exit
CpuWidget, edit the ini, start it again.

The other PCs have a section each, `[Remote1]`, `[Remote2]` and so on, with
`Address` as it was entered. `Name` has no menu entry either: set it to show a
name of your choice instead of the one the PC gives itself.

## Build
Needs MSYS2 with the UCRT64 toolchain in `C:\msys64\ucrt64\bin`
(`mingw-w64-ucrt-x86_64-gcc`, `-cmake`, `-ninja`).

```
build_gcc.bat
```

The results are `CpuWidget.exe` and `CpuWidgetAgent.exe` in `build\mingw-x64\bin`.
Exit a CpuWidget and stop an agent that run from there first; Windows locks an
exe while it runs.

`tools\make_icon.ps1` regenerates `src\app.ico`.

The version is set once, in `project(CpuWidget VERSION ...)` in `CMakeLists.txt`.
CMake writes it into a generated `version.h`, which feeds the version info of the
exes and the first line of the menu.

## How it measures
- Once per refresh, `NtQuerySystemInformation(SystemProcessInformation)` returns
  every process with its CPU time. The widget compares this with the previous
  snapshot and sums the differences by image name. No admin rights are needed,
  and system processes are included.
- The memory of a group is the private working set of its processes, from the same
  snapshot. The totals come from `GlobalMemoryStatusEx`.
- The total comes from `GetSystemTimes`.
- Activity comes from the counters Windows keeps per volume
  (`IOCTL_DISK_PERFORMANCE`) and per network interface (`GetIfEntry2`), read once
  per refresh while the window is on. No admin rights are needed.
- Descriptions come from the version resource of the exe. Each name is looked up
  once, when it first appears in a row, and then kept
  in memory.

- Drives are read on a second thread, so a network drive that hangs does not
  freeze the windows or the CPU display. The status of Windows comes from its
  storage service through WMI (`MSFT_Disk` and `MSFT_PhysicalDisk`). The disks'
  own values are the NVMe health log (`IOCTL_STORAGE_QUERY_PROPERTY`) and the
  SMART attributes of SATA disks (`IOCTL_STORAGE_PREDICT_FAILURE`). None of this
  needs admin rights.
- The agent measures in the same way and sends a few lines of text per second over
  TCP to each widget that has connected: the total, the 12 busiest and the 12 largest
  groups with their descriptions, the memory, and the activity of the drives and
  the network interfaces. The drives follow when they change. The widget has one
  thread per PC, which connects, reads, and connects again when nothing has come
  for 15 seconds. `src/Wire.h` describes the lines.

## Limits
- A process that starts and exits between two snapshots is not counted. During a
  build with many short compiler runs, the rows can add up to less than the total.
  A shorter refresh interval reduces this.
- The total is based on CPU time. Task Manager's headline figure uses a different
  counter and can read a few percent higher.
- Memory that belongs to no process (the file cache, drivers) is in the RAM total but
  in no row, and memory that processes share is not counted in the rows.
- Traffic through a Hyper-V switch shows twice: at the network card and at the
  virtual interface.
- Time spent in interrupts counts in the total but belongs to no process.
- Processes are grouped by name only, so unrelated programs with the same exe
  name share a row.
- The wear of an SSD raises a warning for NVMe disks only: for SATA the makers do not
  agree on the value. Disks behind most USB adapters give no values at all.
- An NVMe media error or a reallocated sector is counted for the life of the
  disk, so such a disk stays amber.
- A drive without a letter (mounted into a folder) is not listed.
- The agent sends once a second, whatever **Refresh every** says; the graph of
  another PC always covers the last minute.
- A service does not see the network drives a user has mapped, so the drives
  window of another PC lists its local drives only.
- The traffic between agent and widget is not encrypted, and the agent knows a
  widget by its address only.

## Source layout
| Path | What |
| --- | --- |
| `src/Sampler.h`, `.cpp` | Measuring; no UI |
| `src/Ranking.h`, `.cpp` | The order of the CPU rows; no UI |
| `src/Activity.h`, `.cpp` | Transfer rates of the drives and the network interfaces; no UI |
| `src/Descriptions.h`, `.cpp` | File description per exe name, cached |
| `src/Drives.h`, `.cpp` | Free space and health of the drives, on its own thread; no UI |
| `src/Wire.h`, `.cpp` | The lines the agent sends and the widget reads |
| `src/Remote.h`, `.cpp` | Widget: the connections to the agents of other PCs; no UI |
| `src/Share.h`, `.cpp` | Agent: the port the widgets connect to, and who may |
| `src/main.cpp` | CpuWidget: windows, painting, tray, menu, settings |
| `src/agent.cpp` | CpuWidgetAgent: the service, its install and removal |
| `src/CpuWidget.rc`, `app.manifest`, `app.ico` | Version info, dialog, DPI awareness, icon |
| `src/Agent.rc` | Version info of the agent |
| `src/version.h.in` | Template for the generated `version.h` |
| `tools/make_icon.ps1` | Draws the icon |
| `PLAN.md` | Scope of version 1.0 and ideas for later |

## Licence
[MIT](LICENSE)
