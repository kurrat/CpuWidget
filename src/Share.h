// Share — the listening side of CpuWidgetAgent: sends lines to every CpuWidget
// that has connected. It only ever sends; nothing a client sends is read. No UI.
#pragma once

#include <string>

// Opens the port. `hello` is the first line every client gets.
// Returns false if the port cannot be opened.
bool startSharing(int port, const std::string& hello);
void stopSharing();

// How many widgets are connected now.
int sharingClients();

// Sends a line to all clients. One that does not take it is dropped.
void shareLine(const std::string& line);

// The same, and the line is kept: a client that connects later gets it at once.
void shareDrives(const std::string& line);
