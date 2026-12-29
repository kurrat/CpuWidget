// Wire — the lines CpuWidgetAgent sends and CpuWidget reads. No UI, no sockets.
//
// One line per message, UTF-8, fields separated by tabs, ended by "\n":
//   CPUWIDGET <version> <host>                                  once, first
//   C <total> <cpus> { <name> <description> <count> <percent> }  each second
//   D { <letter> <network> <available> <label> <device> <total> <free>
//       <health> <problem> <temperature> <life used> }           when the drives change
// A reader skips lines it does not know, so later versions can add kinds of lines.
#pragma once

#include <string>
#include <vector>

#include "Drives.h"
#include "Sampler.h"

const int kWirePort = 28765;
const int kWireVersion = 1;
const size_t kWireMaxLine = 64 * 1024;  // a longer line is not from an agent

std::string wireHello(const std::wstring& host);
std::string wireSample(const Sample& sample);  // with the groups' descriptions
std::string wireDrives(const std::vector<DriveInfo>& drives);

enum class WireLine { Unknown, Hello, Sample, Drives };

struct WireData {
  std::wstring host;
  Sample sample;
  std::vector<DriveInfo> drives;
};

// Reads one line without its "\n" and fills the part of `into` that the line is about.
// Whatever the line holds, the values that come out are within their ranges.
WireLine wireRead(const std::string& line, WireData& into);
