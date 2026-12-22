#pragma once
#include <string>

// Parse a decoded Roblox Luau bytecode blob (proto tree, constants, imports,
// instructions and debug info) and render a structured decompilation.
bool DecompileLuauBytecode(const std::string& bytecode, std::string& out, std::string& err);
