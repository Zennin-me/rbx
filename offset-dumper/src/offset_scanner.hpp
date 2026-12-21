#pragma once

#include "core/pe.hpp"
#include "core/process.hpp"
#include "core/rtti.hpp"

#include <cstdint>
#include <map>
#include <string>

namespace rbx {

struct OffsetValue {
    uint64_t value = 0;
    bool found = false;
    std::string source;  // signature, rtti, pattern, live, schema, not-detected
};

struct FValueEntry {
    std::string name;
    bool bool_value = false;
    int32_t int_value = 0;
    bool dynamic = false;
    uint32_t version = 0;
};

struct FValueList {
    std::string kind;       // "bool" or "int"
    bool found = false;
    uint32_t global_rva = 0; // Luau::FValue<T>::list global in .data
    uint32_t head_rva = 0;   // first node in .data
    std::vector<FValueEntry> entries;
};

struct OffsetsResult {
    std::string version;
    double scan_seconds = 0.0;
    std::map<std::string, OffsetValue> fields;
    std::vector<FValueList> fvalue_lists;

    void set(const std::string& key, uint64_t value, const std::string& source) {
        fields[key] = OffsetValue{value, true, source};
    }
    void mark_missing(const std::string& key) {
        auto it = fields.find(key);
        if (it == fields.end()) fields[key] = OffsetValue{0, false, "not-detected"};
    }
    bool has(const std::string& key) const {
        auto it = fields.find(key);
        return it != fields.end() && it->second.found;
    }
    uint64_t value(const std::string& key, uint64_t fallback = 0) const {
        auto it = fields.find(key);
        return (it != fields.end() && it->second.found) ? it->second.value : fallback;
    }
    const OffsetValue& get(const std::string& key) const {
        static const OffsetValue kEmpty;
        auto it = fields.find(key);
        return it == fields.end() ? kEmpty : it->second;
    }
};

struct OffsetScanContext {
    const FlatImage* img = nullptr;
    const RttiDatabase* rtti = nullptr;
    Process* proc = nullptr;
    const ModuleInfo* exe_mod = nullptr;
    const ModuleInfo* dll_mod = nullptr;
    const FlatImage* dll_image = nullptr;
    std::string version;
};

OffsetsResult scan_offsets(const OffsetScanContext& ctx);

bool write_offsets_header(const std::string& path, const OffsetsResult& result);
bool write_offsets_json(const std::string& path, const OffsetsResult& result);
std::string format_offsets_report(const OffsetsResult& result);

// Extra executor-oriented outputs.
bool write_structs_header(const std::string& path, const OffsetsResult& result);
bool write_functions_header(const std::string& path, const OffsetsResult& result);
bool write_functions_csv(const std::string& path, const FlatImage& img);
bool write_fvalues_header(const std::string& path, const OffsetsResult& result);

// Live Luau::FValue<bool>/FValue<int> linked-list discovery in the client's .data.
void detect_fvalues_live(Process& proc, const FlatImage& img, const ModuleInfo& exe,
                         const SectionInfo& data_sec, OffsetsResult& out);

// Finds the F9 developer-console print function via the engine's log format string.
void detect_print_offset(const FlatImage& img, OffsetsResult& out);

// Finds the Identity pointer global from `mov rcx, [rip+global]; call GetTlsPointer` sites.
void detect_identity_pointer(const FlatImage& img, OffsetsResult& out);

// Refines the Identity pointer using the live descriptor's initializer function.
void refine_identity_pointer_live(Process& proc, const FlatImage& img, const ModuleInfo& exe,
                                  OffsetsResult& out);

// Executor-specific derived detectors: effective caps mask, bytecode signer tables, bytecode magic.
void detect_executor_extras(const FlatImage& img, OffsetsResult& out);

// Emits executor/include/executor_profile.hpp (all version-specific offsets + target versions).
bool write_executor_profile_header(const std::string& path, const OffsetsResult& result,
                                   const std::string& client_version, int* out_missing = nullptr);

}  // namespace rbx
