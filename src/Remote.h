// Remote — the CPU load, the drives and the network activity of other PCs, as their CpuWidgetAgent sends
// them. One thread per PC connects, reads, and connects again when the line
// drops, so a PC that does not answer holds nothing up. No UI.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "Activity.h"
#include "Drives.h"
#include "Sampler.h"

struct RemoteData {
  bool connected = false;
  std::wstring host;  // as the PC names itself
  bool haveSample = false;
  Sample sample;  // the latest
  std::wstring asleep;  // this and the heat are in the drives too, once they have come
  std::vector<std::pair<wchar_t, DriveHeat>> heat;
  bool haveDrives = false;
  std::vector<DriveInfo> drives;
  std::vector<DiskRate> disks;  // empty until the first one has come
  bool haveNetwork = false;
  std::vector<NetRate> network;
};

enum class RemoteEvent { Connection, Sample, Drives, Disks, Network };  // what is new

// Starts watching the PC at `address`: a name or an IP address, with ":port" if
// the agent does not use its usual one. `changed` is called on the watching
// thread. Returns an id, never 0 and never one that was used before.
int watchRemote(const std::wstring& address, void (*changed)(int id, RemoteEvent what));

// Stops watching. `changed` may still be called once or twice with this id.
void unwatchRemote(int id);

// What is known now. Returns false if the id is not watched.
bool readRemote(int id, RemoteData& out);
