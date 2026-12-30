// Share — the listening side of CpuWidgetAgent: sends lines to every CpuWidget
// that has connected. It only ever sends; nothing a client sends is read. No UI.
#pragma once

#include <string>

// Who may connect: entries separated by commas, each an IP address, a subnet
// (192.168.1.0/24), the name of a PC, "LocalSubnet" (the networks this PC is in)
// or "any". Returns false if the list cannot be read. `firewall` gets what a
// firewall rule can take of it: a rule knows no names, so where there is one
// the rule lets the local subnet in and the precise check is left to the agent.
bool readAllowList(const std::wstring& list, std::wstring* firewall = nullptr);

// Opens the port. `hello` is the first line every client gets. A client whose
// address is not in the list `allow` is turned away before it gets anything;
// one on this PC itself is always let in.
// Returns false if the port cannot be opened or the list cannot be read.
bool startSharing(int port, const std::string& hello, const std::wstring& allow);
void stopSharing();

// How many widgets are connected now.
int sharingClients();

// Sends one or more whole lines to all clients. One that does not take it is dropped.
void shareLine(const std::string& line);

// The same, and the line is kept: a client that connects later gets it at once.
void shareDrives(const std::string& line);
