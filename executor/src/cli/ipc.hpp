#pragma once
#include <Windows.h>
#include <string>

bool HexEncode(const std::string& in, std::string& out);
bool HexDecode(const std::string& hex, std::string& out);
HANDLE ConnectPipe(DWORD pid, int timeoutMs = 15000);
bool PipeCmd(HANDLE pipe, const std::string& line, std::string& resp);
bool PipeAlive(DWORD pid, std::string* pong = nullptr);
bool WaitForPipeAndReady(DWORD pid, int timeoutMs);
