# CpuWidget

Tray icon + desktop widget for CPU load, memory and the busiest processes, grouped by
name, with windows for the drives and the network interfaces.
`CpuWidgetAgent` is a second exe, a Windows service that sends the same figures of
another PC to the widget. Plain Win32 and GDI, C++20, MinGW-w64 UCRT64 gcc, statically linked. See `ReadMe.md`
for behaviour and limits, `PLAN.md` for scope and later ideas.

## Build and run
- Build: `build_gcc.bat` → `build\mingw-x64\bin\CpuWidget.exe` and `CpuWidgetAgent.exe`.
- A running CpuWidget locks the exe and the link fails with "Permission denied".
  Ask Roger to exit it (tray menu > Exit); stop only an instance you started yourself.
- The build must stay free of warnings (`-Wall -Wextra`).

## Rules
- Keep each a small exe on its own: no third-party libraries, no extra DLLs.
- `Sampler`, `Ranking`, `Activity`, `Drives`, `Wire`, `Remote` and `Share` have no UI code; `main.cpp` does no
  measuring and no networking.
- The agent only sends: it never reads what a client sends. `Wire.cpp` keeps every
  value it reads from the network within its range.
- To try remotes on one PC: `CpuWidgetAgent run --port N` and add `localhost:N`.
- Own CPU use matters: nothing per process that needs a handle or a second system call per tick.
- New settings go into the `Settings` struct, `loadSettings` and `saveSettings`, and into `ReadMe.md`.
- Update `ReadMe.md` in the same session as a change in behaviour.

## Release
- Set the version in `CMakeLists.txt`, build clean, commit, tag `v<version>`, push to `origin` and `github`.
- GitHub release with `CpuWidget-<version>-win-x64.zip` (both exes, `ReadMe.md`, `LICENSE`) and its `.sha256`.
- The GitHub repo is public: commit with the noreply address set in this repo, no private host names or paths.
