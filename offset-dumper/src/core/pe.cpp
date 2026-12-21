#include "pe.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace rbx {

double entropy_bytes(const uint8_t* data, size_t size) {
    if (size == 0) return 0.0;
    uint32_t counts[256]{};
    for (size_t i = 0; i < size; ++i) ++counts[data[i]];
    double out = 0.0;
    const double n = static_cast<double>(size);
    for (uint32_t c : counts) {
        if (c == 0) continue;
        const double p = static_cast<double>(c) / n;
        out -= p * std::log2(p);
    }
    return out;
}

bool FlatImage::parse_headers() {
    sections.clear();
    functions.clear();
    image_base = 0;
    size_of_image = 0;
    size_of_headers = 0;
    entry_point = 0;
    timestamp = 0;
    machine = 0;

    if (bytes.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const size_t nt_off = static_cast<size_t>(dos->e_lfanew);
    if (nt_off + sizeof(IMAGE_NT_HEADERS64) > bytes.size()) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes.data() + nt_off);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;

    image_base = nt->OptionalHeader.ImageBase;
    size_of_image = nt->OptionalHeader.SizeOfImage;
    size_of_headers = nt->OptionalHeader.SizeOfHeaders;
    entry_point = nt->OptionalHeader.AddressOfEntryPoint;
    timestamp = nt->FileHeader.TimeDateStamp;
    machine = nt->FileHeader.Machine;

    const auto* sh = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        SectionInfo s;
        char name[9]{};
        std::memcpy(name, sh[i].Name, 8);
        s.name = name;
        s.va = sh[i].VirtualAddress;
        s.vsize = sh[i].Misc.VirtualSize;
        s.raw = sh[i].PointerToRawData;
        s.raw_size = sh[i].SizeOfRawData;
        s.characteristics = sh[i].Characteristics;
        sections.push_back(std::move(s));
    }

    const auto& exc = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (exc.VirtualAddress != 0 && exc.Size >= sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) &&
        static_cast<uint64_t>(exc.VirtualAddress) + exc.Size <= bytes.size()) {
        const uint32_t count = exc.Size / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);
        functions.resize(count);
        std::memcpy(functions.data(), bytes.data() + exc.VirtualAddress,
                    static_cast<size_t>(count) * sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY));
        std::sort(functions.begin(), functions.end(),
                  [](const auto& a, const auto& b) { return a.BeginAddress < b.BeginAddress; });
    }
    return true;
}

bool FlatImage::load_flat_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto size = static_cast<size_t>(f.tellg());
    if (size < sizeof(IMAGE_DOS_HEADER)) return false;
    f.seekg(0);
    bytes.resize(size);
    f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
    if (!f) return false;
    return parse_headers();
}

bool FlatImage::load_mapped_pe_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto file_size = static_cast<size_t>(f.tellg());
    if (file_size < sizeof(IMAGE_DOS_HEADER)) return false;
    f.seekg(0);
    std::vector<uint8_t> raw(file_size);
    f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(file_size));
    if (!f) return false;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(raw.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const size_t nt_off = static_cast<size_t>(dos->e_lfanew);
    if (nt_off + sizeof(IMAGE_NT_HEADERS64) > raw.size()) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(raw.data() + nt_off);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return false;

    bytes.assign(nt->OptionalHeader.SizeOfImage, 0);
    const size_t hdr = std::min<size_t>(nt->OptionalHeader.SizeOfHeaders, raw.size());
    std::memcpy(bytes.data(), raw.data(), hdr);

    const auto* sh = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (sh[i].SizeOfRawData == 0 || sh[i].PointerToRawData >= raw.size()) continue;
        const size_t copy = std::min<size_t>(sh[i].SizeOfRawData, raw.size() - sh[i].PointerToRawData);
        if (static_cast<uint64_t>(sh[i].VirtualAddress) + copy > bytes.size()) continue;
        std::memcpy(bytes.data() + sh[i].VirtualAddress, raw.data() + sh[i].PointerToRawData, copy);
    }
    return parse_headers();
}

const SectionInfo* FlatImage::section(std::string_view name) const {
    for (const auto& s : sections)
        if (s.name == name) return &s;
    return nullptr;
}

const SectionInfo* FlatImage::section_containing(uint32_t rva) const {
    for (const auto& s : sections) {
        const uint64_t end = static_cast<uint64_t>(s.va) + std::max(s.vsize, s.raw_size);
        if (rva >= s.va && rva < end) return &s;
    }
    return nullptr;
}

bool FlatImage::is_text(uint32_t rva) const {
    const auto* s = section(".text");
    if (!s) return false;
    return rva >= s->va && static_cast<uint64_t>(rva) < static_cast<uint64_t>(s->va) + s->vsize;
}

bool FlatImage::is_rdata(uint32_t rva) const {
    const auto* s = section(".rdata");
    if (!s) return false;
    return rva >= s->va && static_cast<uint64_t>(rva) < static_cast<uint64_t>(s->va) + s->vsize;
}

bool FlatImage::is_data(uint32_t rva) const {
    const auto* s = section(".data");
    if (!s) return false;
    return rva >= s->va && static_cast<uint64_t>(rva) < static_cast<uint64_t>(s->va) + s->vsize;
}

uint32_t FlatImage::func_start(uint32_t rva) const {
    if (functions.empty()) return 0;
    auto it = std::upper_bound(functions.begin(), functions.end(), rva,
                               [](uint32_t v, const IMAGE_RUNTIME_FUNCTION_ENTRY& rf) {
                                   return v < rf.BeginAddress;
                               });
    if (it == functions.begin()) return 0;
    --it;
    if (rva >= it->BeginAddress && rva < it->EndAddress) return it->BeginAddress;
    return 0;
}

uint32_t FlatImage::func_end(uint32_t func_start_rva) const {
    auto it = std::lower_bound(functions.begin(), functions.end(), func_start_rva,
                               [](const IMAGE_RUNTIME_FUNCTION_ENTRY& rf, uint32_t v) {
                                   return rf.BeginAddress < v;
                               });
    if (it != functions.end() && it->BeginAddress == func_start_rva) return it->EndAddress;
    // Fallback: next function start.
    it = std::upper_bound(functions.begin(), functions.end(), func_start_rva,
                          [](uint32_t v, const IMAGE_RUNTIME_FUNCTION_ENTRY& rf) {
                              return v < rf.BeginAddress;
                          });
    if (it != functions.end()) return it->BeginAddress;
    return 0;
}

double FlatImage::page_entropy(uint32_t rva) const {
    const uint32_t page = rva & ~0xFFFu;
    if (static_cast<uint64_t>(page) + 0x1000 > bytes.size()) return 0.0;
    return entropy_bytes(bytes.data() + page, 0x1000);
}

bool FlatImage::page_looks_encrypted(uint32_t rva) const {
    return page_entropy(rva) > 7.2;
}

Pattern Pattern::parse(const std::string& hex_with_wildcards) {
    Pattern out;
    const std::string& s = hex_with_wildcards;
    for (size_t i = 0; i < s.size();) {
        const char c = s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++i;
            continue;
        }
        if (c == '?') {
            out.bytes.push_back(-1);
            ++i;
            if (i < s.size() && s[i] == '?') ++i;
            continue;
        }
        if (i + 1 >= s.size()) break;
        const auto hexval = [](char h) -> int {
            if (h >= '0' && h <= '9') return h - '0';
            if (h >= 'a' && h <= 'f') return h - 'a' + 10;
            if (h >= 'A' && h <= 'F') return h - 'A' + 10;
            return -1;
        };
        const int hi = hexval(s[i]);
        const int lo = hexval(s[i + 1]);
        if (hi < 0 || lo < 0) {
            ++i;
            continue;
        }
        out.bytes.push_back((hi << 4) | lo);
        i += 2;
    }
    return out;
}

size_t Pattern::fixed_count() const {
    size_t n = 0;
    for (int b : bytes)
        if (b >= 0) ++n;
    return n;
}

std::vector<uint32_t> scan_pattern(const uint8_t* data, size_t size, uint32_t base_rva,
                                   const Pattern& pattern, size_t max_hits) {
    std::vector<uint32_t> hits;
    const size_t n = pattern.bytes.size();
    if (!data || n == 0 || size < n) return hits;

    // Pick the first fixed byte as a memchr anchor.
    size_t anchor = 0;
    for (;; ++anchor) {
        if (anchor >= n) return hits;  // all-wildcard pattern: refuse
        if (pattern.bytes[anchor] >= 0) break;
    }
    const uint8_t anchor_byte = static_cast<uint8_t>(pattern.bytes[anchor]);
    const size_t limit = size - n;

    size_t pos = 0;
    while (pos <= limit) {
        const void* found = std::memchr(data + pos + anchor, anchor_byte, limit - pos + 1);
        if (!found) break;
        const size_t at = static_cast<const uint8_t*>(found) - data - anchor;
        bool ok = true;
        for (size_t j = 0; j < n; ++j) {
            if (pattern.bytes[j] >= 0 && data[at + j] != static_cast<uint8_t>(pattern.bytes[j])) {
                ok = false;
                break;
            }
        }
        if (ok) {
            hits.push_back(base_rva + static_cast<uint32_t>(at));
            if (hits.size() >= max_hits) break;
            pos = at + 1;
        } else {
            pos = at + 1;
        }
    }
    return hits;
}

std::vector<uint32_t> scan_section(const FlatImage& img, const SectionInfo* section,
                                   const Pattern& pattern, size_t max_hits) {
    const SectionInfo* s = section ? section : img.section(".text");
    if (!s) return {};
    size_t len = std::min<size_t>(s->vsize, img.bytes.size() - std::min<size_t>(s->va, img.bytes.size()));
    if (s->va >= img.bytes.size()) return {};
    // In flat images the section's bytes live at index == VA.
    len = std::min<size_t>(len, img.bytes.size() - s->va);
    return scan_pattern(img.bytes.data() + s->va, len, s->va, pattern, max_hits);
}

}  // namespace rbx
