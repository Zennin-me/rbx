#pragma once
#include <cstdint>

// Installs RakPeer / RbxTransport send/receive hooks. Safe to call more than once.
void InitializeRakNetHooks();

// Clears Lua-side hook lists/stats/queued events (called when the ScriptContext
// or Lua state is replaced).
void ResetRakNetState();

bool RakNetHasPendingEvents();
void DrainRakNetEvents();

// Requests a main-thread hook refresh (called from the pump thread) and runs it
// from RunMainThreadWork while the Lua mutex is held.
void RequestRakNetPump();
bool RakNetWantsMainThreadWork();
void PumpRakNetHooks();
