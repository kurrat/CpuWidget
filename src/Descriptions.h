// Descriptions — the "file description" from a process's exe (what Task Manager
// shows as the name), looked up once per image name and then kept in memory.
#pragma once

#include <cstdint>
#include <string>

// `name` is the group's image name, `pid` any running process of that name.
// Returns an empty string if the exe has no description or cannot be read.
const std::wstring& describeProcess(const std::wstring& name, uint32_t pid);
