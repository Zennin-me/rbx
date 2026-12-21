#include "rtti.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace rbx {

void RttiDatabase::scan(const FlatImage& img) {
    vtables_.clear();
    if (img.bytes.size() < 0x1000) return;

    // 1. TypeDescriptor names in .rdata (and .data just in case).
    std::unordered_map<uint32_t, std::string> td_names;
    std::vector<const SectionInfo*> scan_secs;
    if (const auto* s = img.section(".rdata")) scan_secs.push_back(s);
    if (const auto* s = img.section(".data")) scan_secs.push_back(s);

    for (const auto* sec : scan_secs) {
        const uint64_t start = sec->va;
        const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size());
        for (uint64_t pos = start + 16; pos + 8 < end; ++pos) {
            const auto* p = img.bytes.data() + pos;
            if (p[0] != '.' || p[1] != '?' || p[2] != 'A' || (p[3] != 'V' && p[3] != 'U')) continue;
            size_t len = 0;
            while (pos + len < end && len < 240 && img.bytes[pos + len] != 0) ++len;
            if (len < 8 || pos + len >= end) continue;
            const std::string name(reinterpret_cast<const char*>(img.bytes.data() + pos), len);
            if (name.find("@@") == std::string::npos) continue;
            td_names.emplace(static_cast<uint32_t>(pos - 16), name);
        }
    }
    if (td_names.empty()) return;

    // 2. CompleteObjectLocators. x64 layout is 6 DWORDs, pSelf is an RVA.
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> col_info;  // col_rva -> (offset, cdOffset)
    std::vector<const SectionInfo*> col_secs;
    if (const auto* s = img.section(".rdata")) col_secs.push_back(s);
    if (const auto* s = img.section(".data")) col_secs.push_back(s);
    for (const auto* sec : col_secs) {
        const uint64_t start = sec->va;
        const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size());
        for (uint64_t rva = (start + 3) & ~uint64_t(3); rva + 24 <= end; rva += 4) {
            uint32_t sig = 0, off = 0, cd = 0, td = 0, chd = 0, self = 0;
            std::memcpy(&sig, img.bytes.data() + rva, 4);
            if (sig != 1) continue;
            std::memcpy(&off, img.bytes.data() + rva + 4, 4);
            std::memcpy(&cd, img.bytes.data() + rva + 8, 4);
            std::memcpy(&td, img.bytes.data() + rva + 12, 4);
            std::memcpy(&chd, img.bytes.data() + rva + 16, 4);
            std::memcpy(&self, img.bytes.data() + rva + 20, 4);
            if (self != rva || td == 0 || chd == 0) continue;
            if (td_names.find(td) == td_names.end()) continue;
            col_info.emplace(static_cast<uint32_t>(rva), std::make_pair(off, cd));
        }
    }
    if (col_info.empty()) return;

    // 3. Vtables: qword at vtable[-1] points at the COL.
    if (const auto* sec = img.section(".rdata")) {
        const uint64_t start = sec->va;
        const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size());
        for (uint64_t rva = start; rva + 16 <= end; rva += 8) {
            uint64_t ptr = 0;
            std::memcpy(&ptr, img.bytes.data() + rva, 8);
            if (ptr < img.image_base || ptr >= img.image_base + img.bytes.size()) continue;
            const uint64_t col = ptr - img.image_base;
            if (col > 0xFFFFFFFFULL) continue;
            auto ci = col_info.find(static_cast<uint32_t>(col));
            if (ci == col_info.end()) continue;
            // COL is at rva; vtable starts at rva + 8.
            const uint32_t col_rva = static_cast<uint32_t>(col);
            uint32_t td_rva = 0;
            std::memcpy(&td_rva, img.bytes.data() + col_rva + 12, 4);
            auto tn = td_names.find(td_rva);
            if (tn == td_names.end()) continue;
            RttiVtable v;
            v.raw_name = tn->second;
            v.vtable_rva = static_cast<uint32_t>(rva + 8);
            v.col_rva = col_rva;
            v.td_rva = td_rva;
            v.col_offset = ci->second.first;
            v.col_cd_offset = ci->second.second;
            vtables_.push_back(std::move(v));
        }
    }
}

std::vector<RttiVtable> RttiDatabase::all_by_raw(std::string_view raw_substr) const {
    std::vector<RttiVtable> out;
    for (const auto& v : vtables_) {
        if (v.raw_name.find(raw_substr) != std::string::npos) out.push_back(v);
    }
    return out;
}

std::optional<RttiVtable> RttiDatabase::primary_by_raw(std::string_view raw_substr) const {
    for (const auto& v : vtables_) {
        if (v.raw_name.find(raw_substr) == std::string::npos) continue;
        if (v.col_offset == 0 && v.col_cd_offset == 0) return v;
    }
    return std::nullopt;
}

std::optional<uint32_t> RttiDatabase::primary_vtable(std::string_view raw_substr) const {
    auto v = primary_by_raw(raw_substr);
    if (!v) return std::nullopt;
    return v->vtable_rva;
}

}  // namespace rbx
