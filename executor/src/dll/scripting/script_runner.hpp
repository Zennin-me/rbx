#pragma once
#include <cstdint>
#include <string>
#include <vector>

bool FindScriptContext(uint64_t& scOut, uint64_t& LOut, uint64_t& dmOut);
bool ValidateScriptContext(uint64_t sc, uint64_t L, uint64_t dm);
bool IsDataModelLoaded(uint64_t dm);
bool RunUserScript(const std::string& source, const char* name, std::string& errOut);

// Teleport queue persistence and in-memory queuing.
void QueueTeleportScript(const std::string& source);
void ClearTeleportQueue();
std::vector<std::string> TakeTeleportQueue();
std::vector<std::string> LoadQueuedScriptsFromDisk();
void RemoveTeleportQueueFile();
std::vector<std::string> LoadPendingTeleportScripts();
size_t TeleportQueueCount();
void ConsumeTeleportQueuePrefix(size_t count);

// Execute every .lua/.luau/.txt file in %LOCALAPPDATA%\bewst.me\autoexec,
// including subfolders (sorted deterministically, reparses skipped).
int RunAutoExecScripts();
