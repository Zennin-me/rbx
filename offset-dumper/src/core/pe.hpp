#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rbx {

struct SectionInfo {
    std::string name;
    uint32_t va = 0;
    uint32_t vsize = 0;
    uint32_t raw = 0;
    uint32_t raw_size = 0;
    uint32_t characteristics = 0;
};

class FlatImage {
public:
    std::vector<uint8_t> bytes;
    uint64_t image_base = 0;
    uint32_t size_of_image = 0;
    uint32_t size_of_headers = 0;
    uint32_t entry_point = 0;
    uint32_t timestamp = 0;
    uint16_t machine = 0;
    std::vector<SectionInfo> sections;
    std::vector<IMAGE_RUNTIME_FUNCTION_ENTRY> functions;

    // Reads a file that is already laid out as a flat image (PointerToRawData == VirtualAddress).
    bool load_flat_file(const std::string& path);
    // Reads a normal on-disk PE and expands its sections into a flat RVA-indexed image.
    bool load_mapped_pe_file(const std::string& path);
    // Parses headers from the current `bytes` buffer.
    bool parse_headers();

    const SectionInfo* section(std::string_view name) const;
    const SectionInfo* section_containing(uint32_t rva) const;
    bool in_image(uint32_t rva, size_t len = 1) const {
        return static_cast<uint64_t>(rva) + len <= bytes.size();
    }
    bool is_text(uint32_t rva) const;
    bool is_rdata(uint32_t rva) const;
    bool is_data(uint32_t rva) const;

    uint32_t func_start(uint32_t rva) const;
    uint32_t func_end(uint32_t func_start_rva) const;

    double page_entropy(uint32_t rva) const;
    bool page_looks_encrypted(uint32_t rva) const;

    uint64_t rva_va(uint32_t rva) const { return image_base + rva; }
};

double entropy_bytes(const uint8_t* data, size_t size);

struct Pattern {
    std::vector<int> bytes;  // -1 = wildcard
    static Pattern parse(const std::string& hex_with_wildcards);

    bool empty() const { return bytes.empty(); }
    size_t fixed_count() const;
};

// Scans a byte range for a wildcard pattern, returning RVA = base_rva + offset.
std::vector<uint32_t> scan_pattern(const uint8_t* data, size_t size, uint32_t base_rva,
                                   const Pattern& pattern, size_t max_hits = 32);

// Scans a section (or .text if section == nullptr).
std::vector<uint32_t> scan_section(const FlatImage& img, const SectionInfo* section,
                                   const Pattern& pattern, size_t max_hits = 32);

}  // namespace rbx
