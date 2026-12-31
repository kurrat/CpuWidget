// Drives — free space and health of the local and the mapped network drives. No UI.
// A worker thread does the asking, because a network drive whose server is gone
// can take half a minute to answer.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

enum class DriveHealth { Unknown, Healthy, Warning, Unhealthy };  // worst last

enum class DriveHeat { Normal, Warm, Hot };  // measured by the limits of the disk

struct DriveInfo {
  wchar_t letter = 0;
  bool network = false;
  bool available = true;  // false: a network drive that does not answer
  std::wstring label;     // volume label; for a network drive the name of the share
  std::wstring device;    // model of the disk; for a network drive \\server\share
  uint64_t total = 0;     // bytes
  uint64_t free = 0;      // bytes the user can still write
  // The worse of what Windows reports for the disk and what its own values say.
  DriveHealth health = DriveHealth::Unknown;
  std::wstring problem;   // what the disk's values show, e.g. "pending sectors: 8"; else empty
  bool asleep = false;    // Windows has switched the disk off; its temperature is not known then
  int temperature = -1;   // degrees Celsius, -1: not known
  DriveHeat heat = DriveHeat::Normal;
  int lifeUsed = -1;      // percent of an SSD's rated life, -1: not known

  bool operator==(const DriveInfo&) const = default;
};

// Starts watching, or resumes it. `changed` is called on the worker thread each
// time the list differs from the one before.
void startDriveMonitor(void (*changed)());

// Pauses watching. With `exiting` the thread is told to end as well.
void stopDriveMonitor(bool exiting = false);

// Asks again now: a drive came or went.
void refreshDrives();

// The latest list, by drive letter.
std::vector<DriveInfo> currentDrives();

// The letters of those that are not network drives.
std::wstring localLetters(const std::vector<DriveInfo>& drives);
