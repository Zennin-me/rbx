#pragma once

#include "offset_scanner.hpp"

namespace rbx {

// Signature-free structural discovery. Finds Luau entry points, Roblox signal
// helpers, FastFlags/stream helpers and engine globals from registration tables,
// .pdata function boundaries, call graphs and instruction semantics.
void detect_structural_offsets(const FlatImage& img, OffsetsResult& out);

// Second pass for detectors that depend on zero-object anchors found by
// detect_luau_and_guards (currently lua_settop).
void detect_structural_followups(const FlatImage& img, OffsetsResult& out);

}  // namespace rbx
