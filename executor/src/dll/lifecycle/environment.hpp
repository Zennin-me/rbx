#pragma once

// Builds the executor environment on the root state (caller holds g_luaMutex).
bool EnsureEnvBuilt();
