#pragma once

#include "pe.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rbx {

struct RttiVtable {
    std::string raw_name;     // e.g. ".?AVDataModel@RBX@@"
    uint32_t vtable_rva = 0;
    uint32_t col_rva = 0;
    uint32_t td_rva = 0;
    uint32_t col_offset = 0;
    uint32_t col_cd_offset = 0;
};

class RttiDatabase {
public:
    void scan(const FlatImage& img);
    const std::vector<RttiVtable>& vtables() const { return vtables_; }

    // Finds RTTI vtables whose raw type-descriptor name contains raw_substr.
    std::vector<RttiVtable> all_by_raw(std::string_view raw_substr) const;
    // Primary vtable: COL offset == 0 and cdOffset == 0; prefers first match.
    std::optional<RttiVtable> primary_by_raw(std::string_view raw_substr) const;
    std::optional<uint32_t> primary_vtable(std::string_view raw_substr) const;

private:
    std::vector<RttiVtable> vtables_;
};

}  // namespace rbx
