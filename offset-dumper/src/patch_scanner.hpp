#pragma once

#include "core/pe.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rbx {

struct PatchEntry {
    uint32_t rva = 0;
    std::vector<uint8_t> bytes;
    std::string inline_comment;  // e.g. "stack corruption"
    std::string detail;          // detection evidence for the text report
};

struct PatchGroup {
    std::string name;
    std::vector<PatchEntry> entries;
};

struct PatchScanResult {
    std::string version;
    std::vector<PatchGroup> groups;
    size_t total_entries() const {
        size_t n = 0;
        for (const auto& g : groups) n += g.entries.size();
        return n;
    }
};

// Scans RobloxPlayerBeta.dll (Hyperion) for the anti-tamper bypass patch sites.
// All addresses are discovered from instruction/byte structure in the supplied DLL;
// no RVA is baked into the scanner.
PatchScanResult scan_hyperion_patches(const FlatImage& dll_image, const std::string& version);

bool write_patches_header(const std::string& path, const PatchScanResult& result);

// Writes a human-readable report of every discovered site and how it was detected.
bool write_patches_report(const std::string& path, const PatchScanResult& result,
                          const std::string& dll_path);

}  // namespace rbx
