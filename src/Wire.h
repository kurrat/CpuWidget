// Wire — the lines CpuWidgetAgent sends and CpuWidget reads. No UI, no sockets.
//
// One line per message, UTF-8, fields separated by tabs, ended by "\n":
//   CPUWIDGET <version> <host>                                  once, first
//   M <RAM used> <RAM total> <commit used> <commit limit>
//     { <name> <description> <count> <bytes> }                  each second, before C
//   C <total> <cpus> { <name> <description> <count> <percent> }  each second
//   S { <letter> }                                             the same: drives asleep
//   T { <letter> <heat> }                                      with each D, before it
//   D { <letter> <network> <available> <label> <device> <total> <free>
//       <health> <problem> <temperature> <life used> }           when the drives change
//   A { <letter> <read> <written> <busy> }                      each second
//   N { <name> <device> <link speed> <received> <sent> }        each second
// Rates are in bytes per second, the link speed in bits per second.
// A reader skips lines it does not know, so later versions can add kinds of lines.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "Activity.h"
#include "Drives.h"
#include "Sampler.h"

const int kWirePort = 28765;
const int kWireVersion = 1;
const size_t kWireMaxLine = 64 * 1024;  // a longer line is not from an agent

std::string wireHello(const std::wstring& host);
std::string wireSample(const Sample& sample);  // with the groups' descriptions
std::string wireMemory(const Memory& memory);  // with the groups' descriptions
std::string wireDrives(const std::vector<DriveInfo>& drives);  // the lines S, T and D
std::string wireDisks(const std::vector<DiskRate>& disks);
std::string wireNetwork(const std::vector<NetRate>& network);

enum class WireLine { Unknown, Hello, Memory, Sample, Asleep, Heat, Drives, Disks, Network };

struct WireData {
  std::wstring host;
  Sample sample;  // a line C leaves its memory empty
  Memory memory;
  // By letter; a line D leaves these out.
  std::wstring asleep;
  std::vector<std::pair<wchar_t, DriveHeat>> heat;
  std::vector<DriveInfo> drives;
  std::vector<DiskRate> disks;
  std::vector<NetRate> network;
};

// Reads one line without its "\n" and fills the part of `into` that the line is about.
// Whatever the line holds, the values that come out are within their ranges.
WireLine wireRead(const std::string& line, WireData& into);
