cmake_minimum_required(VERSION 3.25)

# ---------------------------------------------------------------------------
#  CpuWidget — tray icon + desktop widget for CPU load and busiest processes.
#  MinGW-w64 / UCRT64 + GCC. Build with `build_gcc.bat`
#  (or `cmake --preset mingw-x64`).  Output: build/mingw-x64/bin/CpuWidget.exe
# ---------------------------------------------------------------------------
# The one place the version is set: it reaches the exe's version info and the tray menu
# through version.h.
project(CpuWidget VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

configure_file(src/version.h.in "${CMAKE_BINARY_DIR}/generated/version.h" @ONLY)

add_executable(CpuWidget WIN32
  src/main.cpp
  src/Sampler.cpp
  src/Descriptions.cpp
  src/Drives.cpp
  src/CpuWidget.rc
)

# The .rc pulls in the icon, manifest and version: rebuild it when they change.
set_source_files_properties(src/CpuWidget.rc PROPERTIES
  OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/app.ico;${CMAKE_SOURCE_DIR}/src/app.manifest;${CMAKE_BINARY_DIR}/generated/version.h")

target_include_directories(CpuWidget PRIVATE src "${CMAKE_BINARY_DIR}/generated")

target_compile_definitions(CpuWidget PRIVATE
  _WIN32_WINNT=0x0A00
  WINVER=0x0A00
  UNICODE
  _UNICODE
  NOMINMAX
)

target_compile_options(CpuWidget PRIVATE
  $<$<CONFIG:Release>:-O2>
  -Wall
  -Wextra
)

# Standalone: no MSYS2 DLLs next to the exe. -municode selects wWinMain.
target_link_options(CpuWidget PRIVATE
  -static
  -static-libgcc
  -static-libstdc++
  -mwindows
  -municode
  $<$<CONFIG:Release>:-s>
)

target_link_libraries(CpuWidget PRIVATE
  ntdll     # NtQuerySystemInformation
  dwmapi    # rounded corners
  shell32   # tray icon
  advapi32  # autostart registry value
  version   # file descriptions
  mpr       # share behind a network drive
  ole32     # COM, for the health query
  oleaut32
  wbemuuid  # WMI
  user32
  gdi32
)
