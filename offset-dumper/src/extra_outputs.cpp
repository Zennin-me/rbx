#include "offset_scanner.hpp"

#include "core/disasm.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace rbx {

namespace {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

std::string hexv(u64 v) {
    std::ostringstream ss;
    ss << "0x" << std::uppercase << std::hex << v;
    return ss.str();
}

u64 read_u64_at(const std::vector<u8>& b, size_t off) {
    u64 v = 0;
    if (off + 8 <= b.size()) std::memcpy(&v, b.data() + off, 8);
    return v;
}

u32 read_u32_at(const std::vector<u8>& b, size_t off) {
    u32 v = 0;
    if (off + 4 <= b.size()) std::memcpy(&v, b.data() + off, 4);
    return v;
}

std::string image_cstring(const FlatImage& img, uint64_t va, uint64_t base, size_t max_len) {
    if (va < base) return {};
    const uint64_t rva = va - base;
    if (rva >= img.bytes.size()) return {};
    std::string s;
    for (size_t i = 0; i < max_len && rva + i < img.bytes.size(); ++i) {
        const u8 c = img.bytes[static_cast<size_t>(rva + i)];
        if (c == 0) break;
        if (c < 0x20 || c >= 0x7F) return {};
        s.push_back(static_cast<char>(c));
    }
    return s;
}

bool is_identifier(const std::string& s) {
    if (s.size() < 2 || s.size() > 96) return false;
    if (!(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Developer-console (F9) print discovery
// ---------------------------------------------------------------------------
void detect_print_offset_impl(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* rdata = img.section(".rdata");
    const SectionInfo* text = img.section(".text");
    if (!rdata || !text) return;

    const std::string needle = "Invalid BrowserService Command %s";
    uint32_t str_rva = 0;
    const u64 r0 = rdata->va;
    const u64 r1 = std::min<u64>(static_cast<u64>(rdata->va) + rdata->vsize, img.bytes.size());
    for (u64 p = r0; p + needle.size() + 1 <= r1; ++p) {
        if (img.bytes[p + needle.size()] == 0 &&
            std::memcmp(img.bytes.data() + p, needle.data(), needle.size()) == 0) {
            str_rva = static_cast<uint32_t>(p);
            break;
        }
    }
    if (!str_rva) return;

    const auto refs = find_rip_refs(img, str_rva, 32);
    const u64 t0 = text->va;
    const u64 t1 = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
    for (uint32_t ref : refs) {
        if (ref < t0 || ref >= t1) continue;
        const u64 end = std::min<u64>(t1, static_cast<u64>(ref) + 80);
        bool type_load = false;
        for (u64 p = ref; p + 5 <= end; ++p) {
            if (img.bytes[p] == 0xB9 && img.bytes[p + 1] >= 1 && img.bytes[p + 1] <= 4 &&
                img.bytes[p + 2] == 0 && img.bytes[p + 3] == 0 && img.bytes[p + 4] == 0) {
                type_load = true;
            }
            if (img.bytes[p] == 0xE8 && p + 5 <= end) {
                int32_t rel = 0;
                std::memcpy(&rel, img.bytes.data() + p + 1, 4);
                const int64_t target = static_cast<int64_t>(p) + 5 + rel;
                if (target >= static_cast<int64_t>(text->va) &&
                    target < static_cast<int64_t>(text->va + text->vsize)) {
                    if (type_load) {
                        out.set("Misc.Print", static_cast<uint64_t>(target), "string-xref");
                        return;
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Luau::FValue<T>::list live discovery
// ---------------------------------------------------------------------------
struct FNode {
    uint32_t rva = 0;       // data-section RVA
    uint32_t data_off = 0;  // offset in cached data bytes
    std::string name;
    uint64_t next_va = 0;
};

void detect_fvalues_live_impl(Process& proc, const FlatImage& img, const ModuleInfo& exe,
                              const SectionInfo& data_sec, OffsetsResult& out) {
    std::vector<u8> data(data_sec.vsize, 0);
    bool got_any = false;
    for (u32 off = 0; off < data_sec.vsize; off += 0x1000) {
        const size_t len = std::min<size_t>(0x1000, data_sec.vsize - off);
        const u64 addr = exe.base + data_sec.va + off;
        if (proc.read(addr, data.data() + off, len) ||
            proc.read_memory_with_fallback(addr, data.data() + off, len)) {
            got_any = true;
        }
    }
    if (!got_any) return;

    const u64 data_lo = exe.base + data_sec.va;
    const u64 data_hi = data_lo + data_sec.vsize;
    std::map<uint32_t, FNode> nodes;

    for (u32 off = 0; off + 0x20 <= data_sec.vsize; off += 8) {
        const u64 name_va = read_u64_at(data, off + 8);
        if (name_va < exe.base || name_va >= exe.base + static_cast<u64>(img.bytes.size())) continue;
        const std::string name = image_cstring(img, name_va, exe.base, 96);
        if (!is_identifier(name)) continue;
        const u64 next_va = read_u64_at(data, off + 0x10);
        if (next_va != 0 && (next_va < data_lo || next_va >= data_hi || ((next_va - data_lo) & 7))) continue;
        FNode n;
        n.rva = data_sec.va + off;
        n.data_off = off;
        n.name = name;
        n.next_va = next_va;
        nodes.emplace(n.rva, std::move(n));
    }
    if (nodes.empty()) return;

    std::set<uint32_t> incoming;
    for (const auto& [rva, n] : nodes) {
        if (n.next_va != 0) {
            const u32 nr = static_cast<u32>(n.next_va - exe.base);
            if (nodes.count(nr)) incoming.insert(nr);
        }
    }

    struct Found {
        bool is_bool = false;
        std::vector<const FNode*> chain;
        u32 global_rva = 0;
    };
    std::vector<Found> found_lists;

    for (const auto& [head_rva, head] : nodes) {
        if (incoming.count(head_rva)) continue;
        std::vector<const FNode*> chain;
        std::set<u32> seen;
        const FNode* cur = &head;
        bool ok = true;
        while (cur) {
            if (!seen.insert(cur->rva).second || chain.size() > 4096) { ok = false; break; }
            chain.push_back(cur);
            if (cur->next_va == 0) break;
            const u32 nr = static_cast<u32>(cur->next_va - exe.base);
            auto it = nodes.find(nr);
            if (it == nodes.end()) { ok = false; break; }
            cur = &it->second;
        }
        if (!ok || chain.size() < 2) continue;
        bool has_luau = false;
        for (const FNode* n : chain) {
            if (n->name.find("Luau") != std::string::npos) { has_luau = true; break; }
        }
        if (!has_luau) continue;

        bool all_bool = true;
        bool all_int = true;
        for (const FNode* n : chain) {
            const u8* p = data.data() + n->data_off;
            if (!(p[0] <= 1 && p[1] <= 1 && p[2] == 0 && p[3] == 0)) all_bool = false;
            if (!(p[4] <= 1 && p[5] == 0 && p[6] == 0 && p[7] == 0)) all_int = false;
        }
        if (!all_bool && !all_int) continue;

        // Locate the static list-head global in .data pointing at this chain head.
        u32 global_rva = 0;
        const u64 head_va = exe.base + head_rva;
        for (u32 off = 0; off + 8 <= data_sec.vsize; off += 8) {
            if (read_u64_at(data, off) != head_va) continue;
            bool is_node_next = false;
            for (const auto& [rva, n] : nodes) {
                if (rva >= data_sec.va && rva - data_sec.va + 0x10 == off) { is_node_next = true; break; }
            }
            if (!is_node_next) {
                global_rva = data_sec.va + off;
                break;
            }
        }
        if (!global_rva) continue;

        Found f;
        f.is_bool = all_bool;
        f.chain = std::move(chain);
        f.global_rva = global_rva;
        found_lists.push_back(std::move(f));
    }
    if (found_lists.empty()) return;

    // Keep the largest chain of each kind.
    const Found* best_bool = nullptr;
    const Found* best_int = nullptr;
    for (const auto& f : found_lists) {
        if (f.is_bool) {
            if (!best_bool || f.chain.size() > best_bool->chain.size()) best_bool = &f;
        } else {
            if (!best_int || f.chain.size() > best_int->chain.size()) best_int = &f;
        }
    }

    auto store = [&](const Found* f, const char* kind, const char* list_key, const char* head_key,
                     const char* count_key) {
        if (!f) return;
        FValueList fl;
        fl.kind = kind;
        fl.found = true;
        fl.global_rva = f->global_rva;
        fl.head_rva = f->chain.front()->rva;
        for (const FNode* n : f->chain) {
            FValueEntry e;
            e.name = n->name;
            const u8* p = data.data() + n->data_off;
            if (f->is_bool) {
                e.bool_value = p[0] != 0;
                e.dynamic = p[1] != 0;
            } else {
                e.int_value = static_cast<int32_t>(read_u32_at(data, n->data_off));
                e.dynamic = p[4] != 0;
            }
            e.version = read_u32_at(data, n->data_off + 0x18);
            fl.entries.push_back(std::move(e));
        }
        out.set(list_key, fl.global_rva, "live-probe");
        out.set(head_key, fl.head_rva, "live-probe");
        out.set(count_key, fl.entries.size(), "live-probe");
        out.fvalue_lists.push_back(std::move(fl));
    };
    store(best_bool, "bool", "FValues.BoolList", "FValues.BoolHead", "FValues.BoolCount");
    store(best_int, "int", "FValues.IntList", "FValues.IntHead", "FValues.IntCount");
}

// ---------------------------------------------------------------------------
// structs.hpp emitter
// ---------------------------------------------------------------------------
struct FieldSpec {
    uint32_t offset = 0;
    uint32_t size = 0;
    std::string type;
    std::string name;
    std::string comment;
};

void emit_struct(std::ostream& out, const std::string& name, uint32_t total_size,
                 std::vector<FieldSpec> fields, const std::string& note = {}) {
    std::sort(fields.begin(), fields.end(), [](const FieldSpec& a, const FieldSpec& b) {
        return a.offset < b.offset;
    });
    if (!note.empty()) out << "    // " << note << "\n";
    out << "    struct " << name << " {\n";
    uint32_t cursor = 0;
    int pad_idx = 0;
    for (const auto& f : fields) {
        if (f.offset < cursor) continue;
        if (f.offset > cursor) {
            out << "        uint8_t _pad" << pad_idx++ << "[" << f.offset - cursor << "]; // 0x"
                << std::uppercase << std::hex << cursor << std::dec << "\n";
            cursor = f.offset;
        }
        out << "        " << f.type << " " << f.name << "; // +0x" << std::uppercase << std::hex
            << f.offset << std::dec;
        if (!f.comment.empty()) out << "  " << f.comment;
        out << "\n";
        cursor = f.offset + f.size;
    }
    if (total_size > cursor) {
        out << "        uint8_t _pad" << pad_idx++ << "[" << total_size - cursor << "];\n";
        cursor = total_size;
    }
    out << "    }; // sizeof = 0x" << std::uppercase << std::hex << cursor << std::dec << "\n\n";
}

}  // namespace

void detect_print_offset(const FlatImage& img, OffsetsResult& out) {
    detect_print_offset_impl(img, out);
}

void detect_identity_pointer(const FlatImage& img, OffsetsResult& out) {
    if (!out.has("Identity.GetTlsPointer")) return;
    const SectionInfo* text = img.section(".text");
    const SectionInfo* data = img.section(".data");
    if (!text || !data) return;
    const u64 tls_rva = out.value("Identity.GetTlsPointer");
    const u64 t0 = text->va;
    const u64 t1 = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
    const u64 d0 = data->va;
    const u64 d1 = std::min<u64>(static_cast<u64>(data->va) + data->vsize, img.bytes.size());
    std::map<u64, int> counts;
    for (u64 p = t0; p + 12 <= t1; ++p) {
        // mov rcx, qword ptr [rip + disp32]
        if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x8B || img.bytes[p + 2] != 0x0D) continue;
        int32_t disp = 0;
        std::memcpy(&disp, img.bytes.data() + p + 3, 4);
        const int64_t global = static_cast<int64_t>(p) + 7 + disp;
        if (global < static_cast<int64_t>(d0) || global >= static_cast<int64_t>(d1)) continue;
        // Look for the GetTlsPointer call in the next few instructions.
        for (u64 q = p + 7; q + 5 <= std::min<u64>(t1, p + 32); ++q) {
            if (img.bytes[q] != 0xE8) continue;
            int32_t rel = 0;
            std::memcpy(&rel, img.bytes.data() + q + 1, 4);
            const int64_t call_tgt = static_cast<int64_t>(q) + 5 + rel;
            if (call_tgt == static_cast<int64_t>(tls_rva)) {
                counts[static_cast<u64>(global)]++;
                break;
            }
            // Stop after the first direct call to avoid crossing call targets.
            break;
        }
    }
    u64 best = 0;
    int best_count = 0;
    for (const auto& [rva, count] : counts) {
        if (count > best_count) {
            best = rva;
            best_count = count;
        }
    }

    // Prefer the global whose descriptor points at the TLS identity-block
    // initializer (an init function that loads the capability mask with a
    // movabs and stores it to [rcx+0x28]). The global holds a relocated pointer
    // to a descriptor in .data; both the runtime and preferred image bases are
    // 64 KiB aligned, so enumerate descriptor RVAs congruent to the pointer.
    auto has_identity_init = [&](u64 global_rva) -> bool {
        if (global_rva + 8 > img.bytes.size()) return false;
        const u64 v = read_u64_at(img.bytes, static_cast<size_t>(global_rva));
        if (v < 0x10000) return false;
        const u64 t0 = text->va;
        const u64 t1 = static_cast<u64>(text->va) + text->vsize;
        const u64 limit = std::min<u64>(img.size_of_image ? img.size_of_image : img.bytes.size(),
                                        img.bytes.size());
        for (u64 desc_rva = (v & 0xFFFF); desc_rva + 8 <= limit; desc_rva += 0x10000) {
            const SectionInfo* ds = img.section_containing(static_cast<u32>(desc_rva));
            if (!ds || ds->name == ".text") continue;
            const u64 w = read_u64_at(img.bytes, static_cast<size_t>(desc_rva));
            const u64 init_rva = w - v + desc_rva;
            if (init_rva < t0 || init_rva >= t1) continue;
            if (init_rva + 64 > img.bytes.size()) continue;
            for (u64 q = init_rva; q + 10 <= init_rva + 64; ++q) {
                if (img.bytes[static_cast<size_t>(q)] != 0x48 ||
                    img.bytes[static_cast<size_t>(q + 1)] != 0xB8)
                    continue;
                const u64 imm = read_u64_at(img.bytes, static_cast<size_t>(q + 2));
                int ones = 0;
                for (int bit = 0; bit < 64; ++bit) ones += static_cast<int>((imm >> bit) & 1ULL);
                if (ones < 24 || (imm & 0xFF) != 0) continue;
                bool stored = false;
                for (u64 s = q + 10; s + 4 <= q + 44 && s + 4 <= img.bytes.size(); ++s) {
                    if (img.bytes[static_cast<size_t>(s)] == 0x48 &&
                        img.bytes[static_cast<size_t>(s + 1)] == 0x89 &&
                        img.bytes[static_cast<size_t>(s + 2)] == 0x41 &&
                        img.bytes[static_cast<size_t>(s + 3)] == 0x28) {
                        stored = true;
                        break;
                    }
                }
                if (stored) return true;
            }
        }
        return false;
    };

    u64 init_best = 0;
    int init_count = 0;
    for (const auto& [rva, count] : counts) {
        if (count < 3 || count <= init_count) continue;
        if (!has_identity_init(rva)) continue;
        init_best = rva;
        init_count = count;
    }
    if (init_best) {
        out.set("Identity.IdentityPointer", init_best, "xref-histogram+identity-init");
    } else if (best && best_count >= 3) {
        out.set("Identity.IdentityPointer", best, "xref-histogram");
    }
}

void refine_identity_pointer_live(Process& proc, const FlatImage& img, const ModuleInfo& exe,
                                  OffsetsResult& out) {
    if (!out.has("Identity.GetTlsPointer")) return;
    const SectionInfo* text = img.section(".text");
    const SectionInfo* data = img.section(".data");
    if (!text || !data) return;
    const u64 tls_rva = out.value("Identity.GetTlsPointer");
    const u64 t0 = text->va;
    const u64 t1 = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
    const u64 d0 = data->va;
    const u64 d1 = std::min<u64>(static_cast<u64>(data->va) + data->vsize, img.bytes.size());
    std::map<u64, int> counts;
    for (u64 p = t0; p + 12 <= t1; ++p) {
        if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x8B || img.bytes[p + 2] != 0x0D) continue;
        int32_t disp = 0;
        std::memcpy(&disp, img.bytes.data() + p + 3, 4);
        const int64_t global = static_cast<int64_t>(p) + 7 + disp;
        if (global < static_cast<int64_t>(d0) || global >= static_cast<int64_t>(d1)) continue;
        if (img.bytes[p + 7] != 0xE8) continue;
        int32_t rel = 0;
        std::memcpy(&rel, img.bytes.data() + p + 8, 4);
        const int64_t call_tgt = static_cast<int64_t>(p + 7) + 5 + rel;
        if (call_tgt == static_cast<int64_t>(tls_rva)) counts[static_cast<u64>(global)]++;
    }
    u64 best = 0;
    int best_count = 0;
    for (const auto& [global_rva, count] : counts) {
        if (count < 3) continue;
        const u64 global_va = exe.base + global_rva;
        const u64 desc_va = proc.read_or<u64>(global_va, 0);
        if (desc_va < exe.base || desc_va >= exe.base + exe.size) continue;
        const u64 init_va = proc.read_or<u64>(desc_va, 0);
        if (init_va < exe.base + text->va || init_va >= exe.base + text->va + text->vsize) continue;
        const u64 init_rva = init_va - exe.base;
        if (init_rva + 64 > img.bytes.size()) continue;
        // Identity TLS initializer stores the capability mask with a movabs (48 B8 imm64).
        bool capability_init = false;
        for (u64 q = init_rva; q + 10 <= init_rva + 64; ++q) {
            if (img.bytes[q] == 0x48 && img.bytes[q + 1] == 0xB8) {
                u64 imm = 0;
                std::memcpy(&imm, img.bytes.data() + q + 2, 8);
                int ones = 0;
                for (int bit = 0; bit < 64; ++bit) ones += static_cast<int>((imm >> bit) & 1ULL);
                if (ones >= 24 && (imm & 0xFF) == 0) { capability_init = true; break; }
            }
        }
        if (!capability_init) continue;
        if (count > best_count) {
            best = global_rva;
            best_count = count;
        }
    }
    if (best) out.set("Identity.IdentityPointer", best, "xref-histogram+identity-init");
}

void detect_fvalues_live(Process& proc, const FlatImage& img, const ModuleInfo& exe,
                         const SectionInfo& data_sec, OffsetsResult& out) {
    detect_fvalues_live_impl(proc, img, exe, data_sec, out);
}

// ---------------------------------------------------------------------------
// functions.hpp emitter
// ---------------------------------------------------------------------------
namespace {

struct FuncNode {
    std::map<std::string, FuncNode> children;
    std::map<std::string, u64> values;
};

void emit_func_node(std::ostream& out, const FuncNode& node, int depth) {
    const std::string ind(static_cast<size_t>(depth) * 4, ' ');
    for (const auto& [name, value] : node.values) {
        out << ind << "const uintptr_t " << name << " = REBASE(" << hexv(value) << ");\n";
    }
    for (const auto& [name, child] : node.children) {
        out << ind << "namespace " << name << "\n" << ind << "{\n";
        emit_func_node(out, child, depth + 1);
        out << ind << "}\n";
    }
}

void split_key(const std::string& key, std::vector<std::string>& parts) {
    parts.clear();
    size_t start = 0;
    while (start <= key.size()) {
        const size_t dot = key.find('.', start);
        if (dot == std::string::npos) {
            parts.push_back(key.substr(start));
            break;
        }
        parts.push_back(key.substr(start, dot - start));
        start = dot + 1;
    }
}

}  // namespace

bool write_functions_header(const std::string& path, const OffsetsResult& result) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    out << "#pragma once\n";
    out << "// Named function RVAs for " << result.version << " (rbx-offset-dumper).\n";
    out << "#include <Windows.h>\n";
    out << "#include <cstdint>\n\n";
    out << "#ifndef REBASE\n";
    out << "#define REBASE(Offset) (reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + static_cast<uintptr_t>(Offset))\n";
    out << "#endif\n\n";

    FuncNode root;
    for (const auto& [key, v] : result.fields) {
        if (!v.found) continue;
        bool is_func = (v.source == "signature" || v.source == "signature-pair" || v.source == "string-xref" ||
                        v.source.rfind("structural", 0) == 0);
        if (key == "Misc.Printf" || key == "Misc.PrintLua" || key == "Misc.GetLuaStateForInstance") is_func = true;
        if (!is_func) continue;
        if (v.value < 0x1000) continue;
        if (key == "OpcodeLookupTable") continue;
        std::vector<std::string> parts;
        split_key(key, parts);
        if (parts.size() < 2) continue;
        FuncNode* n = &root;
        const std::string leaf = parts.back();
        for (size_t i = 0; i + 1 < parts.size(); ++i) n = &n->children[parts[i]];
        n->values[leaf] = v.value;
    }

    out << "namespace Functions\n{\n";
    emit_func_node(out, root, 1);
    out << "} // namespace Functions\n";
    return static_cast<bool>(out);
}

bool write_functions_csv(const std::string& path, const FlatImage& img) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "begin_rva,end_rva,size,unwind_rva\n";
    char buf[96];
    for (const auto& fn : img.functions) {
        const uint32_t size = (fn.EndAddress > fn.BeginAddress) ? fn.EndAddress - fn.BeginAddress : 0;
        std::snprintf(buf, sizeof(buf), "0x%X,0x%X,0x%X,0x%X\n", fn.BeginAddress, fn.EndAddress,
                      size, fn.UnwindInfoAddress);
        out << buf;
    }
    return static_cast<bool>(out);
}

// ---------------------------------------------------------------------------
// fvalues.hpp emitter
// ---------------------------------------------------------------------------
bool write_fvalues_header(const std::string& path, const OffsetsResult& result) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    const FValueList* bool_list = nullptr;
    const FValueList* int_list = nullptr;
    for (const auto& l : result.fvalue_lists) {
        if (l.kind == "bool") bool_list = &l;
        else if (l.kind == "int") int_list = &l;
    }

    out << "#pragma once\n";
    out << "// Luau::FValue<T> fast-flag lists for " << result.version << ".\n";
    out << "// Discovered by walking the live .data FValue chains (latest live values).\n";
    out << "#include <Windows.h>\n";
    out << "#include <cstdint>\n";
    out << "#include <cstddef>\n\n";
    out << "#ifndef REBASE\n";
    out << "#define REBASE(Offset) (reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)) + static_cast<uintptr_t>(Offset))\n";
    out << "#endif\n\n";
    out << "struct LuauFValueBool {\n"
        << "    bool value;        // +0x00\n"
        << "    bool dynamic;      // +0x01\n"
        << "    uint8_t pad0[6];\n"
        << "    const char* name;  // +0x08\n"
        << "    LuauFValueBool* next; // +0x10\n"
        << "    uint32_t version;  // +0x18\n"
        << "    uint32_t pad1;\n"
        << "};\n\n";
    out << "struct LuauFValueInt {\n"
        << "    int32_t value;     // +0x00\n"
        << "    bool dynamic;      // +0x04\n"
        << "    uint8_t pad0[3];\n"
        << "    const char* name;  // +0x08\n"
        << "    LuauFValueInt* next; // +0x10\n"
        << "    uint32_t version;  // +0x18\n"
        << "    uint32_t pad1;\n"
        << "};\n\n";

    out << "namespace Offsets\n{\n    namespace FValues\n    {\n";
    auto reb = [&](const char* key, const char* name, const char* comment) {
        if (result.has(key)) {
            out << "        const uintptr_t " << name << " = REBASE(0x" << std::uppercase << std::hex
                << result.value(key) << std::dec << ");";
            if (comment && *comment) out << " // " << comment;
            out << "\n";
        } else {
            out << "        const uintptr_t " << name << " = 0; // NOT DETECTED";
            if (comment && *comment) out << "  (" << comment << ")";
            out << "\n";
        }
    };
    reb("FValues.BoolList", "BoolList", "Luau::FValue<bool>::list (global)");
    reb("FValues.IntList", "IntList", "Luau::FValue<int>::list (global)");
    reb("FValues.BoolHead", "BoolHead", "first bool FValue node");
    reb("FValues.IntHead", "IntHead", "first int FValue node");
    out << "        // BoolCount = " << (bool_list ? bool_list->entries.size() : 0) << ", IntCount = "
        << (int_list ? int_list->entries.size() : 0) << "\n";
    out << "    }\n\n";

    out << "    using FValueBool = LuauFValueBool;\n";
    out << "    using FValueInt = LuauFValueInt;\n";
    out << "}\n\n";

    out << "namespace FValues\n{\n";
    out << "    struct BoolEntry { bool value; bool dynamic; uint32_t version; const char* name; };\n";
    out << "    struct IntEntry  { int32_t value; bool dynamic; uint32_t version; const char* name; };\n\n";
    out << "    inline constexpr BoolEntry BoolFlags[] = {\n";
    if (bool_list && !bool_list->entries.empty()) {
        for (const auto& e : bool_list->entries) {
            out << "        { " << (e.bool_value ? "true" : "false") << ", "
                << (e.dynamic ? "true" : "false") << ", " << e.version << ", \"" << e.name << "\" },\n";
        }
    } else {
        out << "        // NOT DETECTED\n";
    }
    out << "    };\n\n";
    out << "    inline constexpr IntEntry IntFlags[] = {\n";
    if (int_list && !int_list->entries.empty()) {
        for (const auto& e : int_list->entries) {
            out << "        { " << e.int_value << ", " << (e.dynamic ? "true" : "false") << ", "
                << e.version << ", \"" << e.name << "\" },\n";
        }
    } else {
        out << "        // NOT DETECTED\n";
    }
    out << "    };\n";
    out << "} // namespace FValues\n";
    return static_cast<bool>(out);
}

// ---------------------------------------------------------------------------
// structs.hpp emitter
// ---------------------------------------------------------------------------
bool write_structs_header(const std::string& path, const OffsetsResult& result) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    auto V = [&](const char* key, u32 fallback) -> u32 {
        return static_cast<u32>(result.value(key, fallback));
    };
    const u32 fmt = V("TaskScheduler.JobEntryStride", 0x10);
    const u32 flag_type_text = V("FastFlags.DescriptorTypeText", 2);
    const u32 flag_type_int = V("FastFlags.DescriptorTypeInt", 3);
    const u32 flag_type_bool = V("FastFlags.DescriptorTypeBool", 4);

    out << "#pragma once\n";
    out << "// Structure layouts for " << result.version << " (rbx-offset-dumper).\n";
    out << "// Engine offsets come from the runtime/static detectors; Luau VM layouts were\n";
    out << "// cross-checked against VM call sites in the decrypted client.\n";
    out << "#include <cstdint>\n#include <cstddef>\n\n";
    out << "#pragma pack(push, 1)\n\n";
    out << "namespace Structs\n{\n";
    out << "    struct MsString; struct Instance; struct FakeDataModel; struct DataModel;\n";
    out << "    struct ScriptContext; struct TaskScheduler; struct SchedulerJob;\n";
    out << "    struct FastFlagsRegistry; struct FastFlagsBucket; struct FastFlagsNode;\n";
    out << "    struct FastFlagsDescriptor; struct IdentityTls; struct RobloxExtraSpace;\n";
    out << "    struct GlobalState; struct ClassDescriptor; struct PropertyDescriptor;\n";
    out << "    struct EventDescriptor; struct Connection; struct SignalSlot; struct ThreadRef;\n";
    out << "    struct RenderStepBinding; struct RenderStep; struct MsStdMapNode;\n";
    out << "    struct BytecodeInfo; struct Variant; struct ScriptThreadState;\n";
    out << "    struct GCObject; struct TValue; struct TString; struct Udata; struct LuaTable;\n";
    out << "    struct LuaNode; struct Closure; struct Proto; struct CallInfo; struct lua_State;\n";
    out << "    struct LuaStateExtraSpace; struct LuaGlobalState; struct LuaBuffer;\n";
    out << "    struct lua_Debug; struct LuaPage; struct LocVar;\n\n";

    // Common engine/reflection types.
    emit_struct(out, "MsString", 0x20, {
        {0x00, 16, "char", "buffer[16]", "inline storage"},
        {0x10, 8, "uint64_t", "length"},
        {0x18, 8, "uint64_t", "capacity"},
    }, "MSVC std::string layout");
    emit_struct(out, "Instance", 0x1B8, {
        {0x18, 8, "void*", "ClassDescriptor", "live-probed"},
        {0x60, 8, "void*", "Parent", "live-probed"},
        {0x70, 8, "void*", "Children", "live-probed"},
    }, "RBX Instance header");
    emit_struct(out, "FakeDataModel", 0x200, {
        {V("Misc.DataModel", 0x1F8), 8, "void*", "DataModel", "live-probed"},
    }, "FakeDataModel allocation base");
    emit_struct(out, "DataModel", 0x5F0, {
        {V("Misc.ScriptContext", 0x440), 8, "void*", "ScriptContext"},
        {V("Misc.IsLoaded", 0x480), 8, "uint64_t", "IsLoaded"},
        {V("Misc.GameLoaded", 0x5E8), 8, "uint64_t", "GameLoaded"},
    }, "RBX DataModel");
    emit_struct(out, "ScriptContext", 0xB60, {
        {V("Scripts.RequireBypass", 0xB58), 8, "uint64_t", "RequireBypass"},
    }, "RBX ScriptContext");

    emit_struct(out, "TaskScheduler", 0x110, {
        {V("TaskScheduler.FrameTimeSlot", 0xB0), 8, "double", "FrameTimeSlot"},
        {V("TaskScheduler.JobStart", 0xC8), 8, "void*", "JobStart"},
        {V("TaskScheduler.JobEnd", 0xD0), 8, "void*", "JobEnd"},
    }, "TaskScheduler singleton");
    emit_struct(out, "SchedulerJob", 0x118, {
        {V("TaskScheduler.JobName0", 0x18), 0x20, "MsString", "Name", "primary job name"},
        {V("TaskScheduler.JobName1", 0xF8), 0x20, "MsString", "AltName", "alternate layout"},
    }, "TaskScheduler job entry");
    emit_struct(out, "FastFlagsRegistry", 0x40, {
        {V("FastFlags.RegistryEnd", 0x8), 8, "void*", "End"},
        {V("FastFlags.RegistryBuckets", 0x18), 8, "FastFlagsBucket*", "Buckets"},
        {V("FastFlags.RegistryMask", 0x30), 8, "uint64_t", "Mask"},
    }, "FastFlags hash registry");
    emit_struct(out, "FastFlagsBucket", 0x10, {
        {0x0, 8, "void*", "Tail"},
        {0x8, 8, "void*", "Head"},
    }, "bucket; stride 0x10");
    emit_struct(out, "FastFlagsNode", 0x38, {
        {V("FastFlags.NodeNext", 0x8), 8, "FastFlagsNode*", "Next"},
        {V("FastFlags.NodeKey", 0x10), 0x20, "MsString", "Key"},
        {V("FastFlags.NodeDescriptor", 0x30), 8, "FastFlagsDescriptor*", "Descriptor"},
    }, "hash node");
    emit_struct(out, "FastFlagsDescriptor", 0x30, {
        {V("FastFlags.DescriptorSource", 0x10), 4, "uint32_t", "Source"},
        {V("FastFlags.DescriptorType", 0x14), 4, "uint32_t", "Type",
         "2=text,3=int,4=bool"},
        {V("FastFlags.DescriptorStorage", 0x20), 8, "uint64_t", "Storage"},
        {V("FastFlags.DescriptorCached", 0x28), 8, "uint64_t", "Cached"},
    }, "FFlag entry descriptor");
    (void)fmt;

    emit_struct(out, "IdentityTls", 0x38, {
        {V("Identity.TlsIdentity", 0x0), 8, "void*", "Identity"},
        {V("Identity.TlsCapabilities", 0x20), 8, "uint64_t", "Capabilities"},
        {V("Identity.TlsEngineCapabilities", 0x28), 8, "uint64_t", "EngineCapabilities"},
        {V("Identity.TlsRecompute", 0x30), 8, "void*", "Recompute"},
    }, "Roblox TLS/identity block");
    emit_struct(out, "RobloxExtraSpace", 0x98, {
        {V("Identity.ExtraSpaceIdentity", 0x58), 8, "void*", "Identity"},
        {V("Identity.ExtraSpaceCapabilities", 0x80), 8, "uint64_t", "Capabilities"},
        {V("Identity.ExtraSpaceSourcePtr", 0x90), 8, "void*", "ScriptSource"},
    }, "thread extra space");
    emit_struct(out, "GlobalState", 0x440, {
        {V("GlobalState.Field", 0x0), 4, "uint32_t", "Field"},
        {V("GlobalState.Stride", 0x320), 4, "uint32_t", "Stride"},
        {V("GlobalState.Base", 0x438), 8, "uint64_t", "Base"},
    }, "engine global state");
    emit_struct(out, "ClassDescriptor", 0x40, {
        {V("Reflection.ClassName", 0x8), 8, "const char*", "ClassName"},
    }, "reflection class descriptor");
    emit_struct(out, "PropertyDescriptor", 0xC0, {
        {V("Reflection.PropertyName", 0x8), 8, "void*", "Name"},
        {V("Reflection.PropertyAccessorGetSlot", 0x18), 8, "void*", "GetSlot"},
        {V("Reflection.PropertyAccessorSetSlot", 0x20), 8, "void*", "SetSlot"},
        {V("Reflection.TypeId", 0x30), 4, "uint32_t", "TypeId"},
        {V("Reflection.PropertyTypeInfo", 0x70), 8, "void*", "TypeInfo"},
        {V("Reflection.PropertyBitFlags", 0xB4), 4, "uint32_t", "BitFlags"},
        {V("Reflection.PropertyGetSet", 0xB8), 8, "void*", "GetSet"},
    }, "reflection property descriptor");
    emit_struct(out, "EventDescriptor", 0x98, {
        {V("Events.DescriptorName", 0x8), 8, "void*", "Name"},
        {V("Events.DescriptorOwner", 0x30), 8, "void*", "Owner"},
        {V("Events.DescriptorMemberOffset", 0x90), 8, "uint64_t", "MemberOffset"},
    }, "event descriptor");

    emit_struct(out, "Connection", 0x40, {
        {V("Connection.Weaks", 0x4), 4, "uint32_t", "Weaks"},
        {V("Connection.Invoke", 0x8), 8, "void*", "Invoke"},
        {V("Connection.Next", 0x10), 8, "Connection*", "Next"},
        {V("Connection.Prev", 0x18), 8, "Connection*", "Prev"},
        {V("Connection.Signal", 0x20), 8, "void*", "Signal"},
        {V("Connection.Destroy", 0x28), 8, "void*", "Destroy"},
        {V("Connection.Slot", 0x30), 8, "void*", "Slot"},
        {V("Connection.SlotControl", 0x38), 8, "void*", "SlotControl"},
    }, "RBX signal connection");
    emit_struct(out, "SignalSlot", 0xC0, {
        {V("Connection.SlotInvokeSlot", 0x18), 8, "void*", "InvokeSlot"},
        {V("Connection.SlotCancelled", 0x20), 8, "uint64_t", "Cancelled"},
        {V("Connection.SlotName", 0x28), 8, "void*", "Name"},
        {V("Connection.SlotWaitingThread", 0x38), 8, "void*", "WaitingThread"},
        {V("Connection.SlotKind", 0x50), 4, "uint32_t", "Kind"},
        {V("Connection.SlotCallbackRef", 0x68), 8, "void*", "CallbackRef"},
        {V("Connection.SlotThreadRef", 0x90), 8, "void*", "ThreadRef"},
        {V("Connection.SlotOnce", 0xB5), 1, "bool", "Once"},
        {V("Connection.SlotConsumed", 0xB6), 1, "bool", "Consumed"},
    }, "signal callback slot");
    emit_struct(out, "ThreadRef", 0x38, {
        {V("ThreadRef.Ref", 0x10), 8, "void*", "Ref"},
        {V("ThreadRef.Control", 0x18), 8, "void*", "Control"},
        {V("ThreadRef.Thread", 0x28), 8, "void*", "Thread"},
        {V("ThreadRef.ThreadRefId", 0x30), 4, "uint32_t", "ThreadRefId"},
        {V("ThreadRef.ValueRefId", 0x34), 4, "uint32_t", "ValueRefId"},
    }, "Luau thread reference");
    emit_struct(out, "RenderStepBinding", 0x50, {
        {V("RenderStep.BindingName", 0x0), 0x20, "MsString", "Name"},
        {V("RenderStep.BindingFunction", 0x20), 8, "void*", "Function"},
    }, "render step binding");
    emit_struct(out, "RenderStep", 0x118, {
        {V("RenderStep.Bindings", 0x110), 8, "void*", "Bindings"},
    }, "render step");
    emit_struct(out, "MsStdMapNode", 0x30, {
        {V("StdMap.Left", 0x0), 8, "MsStdMapNode*", "Left"},
        {V("StdMap.Parent", 0x8), 8, "MsStdMapNode*", "Parent"},
        {V("StdMap.Right", 0x10), 8, "MsStdMapNode*", "Right"},
        {V("StdMap.IsNil", 0x19), 1, "bool", "IsNil"},
        {V("StdMap.Key", 0x20), 8, "void*", "Key"},
        {V("StdMap.Value", 0x28), 8, "void*", "Value"},
    }, "MSVC std::map node");

    emit_struct(out, "BytecodeInfo", 0x30, {
        {V("BytecodeOffset.Pointer", 0x18), 8, "void*", "Pointer"},
        {V("BytecodeOffset.Size", 0x28), 8, "uint64_t", "Size"},
    }, "Script Bytecode container");
    emit_struct(out, "Variant", 0x50, {
        {V("Requested.VariantOperations", 0x8), 8, "void*", "Operations"},
        {V("Requested.VariantData", 0x10), 8, "uint64_t", "Data"},
    }, "Variant");
    emit_struct(out, "ScriptThreadState", 0xF18, {
        {V("Requested.LiveThread", 0x28), 8, "void*", "LiveThread"},
        {V("Requested.SharedScriptVmState", 0x30), 8, "void*", "SharedScriptVmState"},
        {V("Requested.ParentLocked", 0x94), 4, "uint32_t", "ParentLocked"},
        {V("Requested.ExecutionOwner", 0x100), 8, "void*", "ExecutionOwner"},
        {V("Requested.VmState", 0x118), 8, "void*", "VmState"},
        {V("Requested.ModuleGlobalState", 0x130), 8, "void*", "ModuleGlobalState"},
        {V("Requested.ModuleState", 0x138), 8, "void*", "ModuleState"},
        {V("Requested.ModuleSharedStates", 0x160), 8, "void*", "ModuleSharedStates"},
        {V("Requested.Guard", 0x178), 8, "uint64_t", "Guard"},
        {V("Requested.Pool", 0x180), 8, "void*", "Pool"},
        {V("Requested.VmOwner", 0x1A0), 8, "void*", "VmOwner"},
        {V("Requested.ActorVm", 0x290), 8, "void*", "ActorVm"},
        {V("Requested.PoolStride", 0x320), 4, "uint32_t", "PoolStride"},
        {V("Requested.QueueOffset", 0xF10), 8, "void*", "Queue"},
    }, "script VM / scheduler thread state");

    // Luau VM structs.
    out << "    enum class LuaType : int\n    {\n"
        << "        Nil = 0, Boolean = 1, LightUserdata = 2, Number = 3, Vector = 4,\n"
        << "        String = 5, Table = 6, Function = 7, Userdata = 8, Thread = 9,\n"
        << "        Buffer = 10, Proto = 14\n    };\n\n";
    emit_struct(out, "GCObject", 0x10, {
        {0x0, 8, "GCObject*", "next"},
        {0x8, 1, "uint8_t", "tt"},
        {0x9, 1, "uint8_t", "marked"},
        {0xA, 1, "uint8_t", "memcat"},
    }, "Luau GC object header");
    emit_struct(out, "TValue", 0x10, {
        {0x0, 8, "uint64_t", "value"},
        {0x8, 4, "int32_t", "extra"},
        {0xC, 4, "int32_t", "tt", "LuaType"},
    }, "tagged stack value");
    // TString has a flexible tail after +0x18.
    out << "    struct TString {\n"
        << "        GCObject gch;       // +0x00 (0x10 bytes)\n"
        << "        uint32_t hash;      // +0x10\n"
        << "        uint32_t length;    // +0x14\n"
        << "        char data[1];       // +0x18 (flexible inline string)\n"
        << "    };\n\n";
    out << "    struct Udata {\n"
        << "        uint32_t gc_flags;  // +0x00\n"
        << "        uint32_t size;      // +0x04\n"
        << "        uintptr_t metatable_rel; // +0x08 (relative-encoded)\n"
        << "        char data[1];       // +0x10 (userdata bytes)\n"
        << "    };\n\n";
    emit_struct(out, "LuaTable", 0x30, {
        {0x0, 6, "uint8_t", "header[6]"},
        {0x6, 1, "bool", "is_frozen"},
        {0x10, 8, "uintptr_t", "metatable"},
        {0x20, 8, "void*", "node"},
        {0x28, 8, "void*", "array"},
    }, "Luau Table");
    emit_struct(out, "LuaNode", 0x20, {
        {0x0, 0x10, "TValue", "val"},
        {0x10, 0x10, "uint64_t", "key[2]"},
    }, "Luau hash node");
    emit_struct(out, "Closure", 0x38, {
        {0x6, 1, "uint8_t", "upvalue_count"},
        {0x18, 8, "void*", "proto"},
        {0x20, 8, "void*", "proto_upvalue"},
        {0x28, 8, "void*", "c_function"},
        {0x30, 8, "void*", "c_function_upvalue"},
    }, "Luau Closure (Lua or C)");
    emit_struct(out, "Proto", 0xD0, {
        {0x3, 1, "uint8_t", "is_vararg"},
        {0x7, 1, "uint8_t", "numparams"},
        {0x18, 8, "void*", "protos"},
        {0x30, 4, "uint32_t", "maxstacksize"},
        {0x40, 8, "void*", "debugname"},
        {0x48, 8, "void*", "constants"},
        {0x50, 8, "void*", "code"},
        {0x58, 8, "void*", "code_entry"},
        {0x70, 8, "uint64_t", "capabilities"},
        {0xA4, 4, "uint32_t", "constant_count"},
    }, "Luau Proto (function prototype)");
    emit_struct(out, "CallInfo", 0x30, {
        {0x0, 8, "void*", "base"},
        {0x8, 8, "void*", "func"},
        {0x10, 8, "void*", "top"},
    }, "Luau CallInfo");
    emit_struct(out, "lua_State", 0x88, {
        {0x10, 8, "LuaStateExtraSpace*", "extra_space"},
        {0x18, 8, "TValue*", "top"},
        {0x20, 8, "LuaGlobalState*", "global"},
        {0x30, 8, "TValue*", "base"},
        {0x40, 8, "CallInfo*", "ci"},
        {0x68, 8, "void*", "namecall"},
        {0x70, 8, "LuaTable*", "gt"},
        {0x80, 8, "CallInfo*", "base_ci"},
    }, "Luau lua_State");
    emit_struct(out, "LuaStateExtraSpace", 0x98, {
        {0x58, 8, "void*", "identity"},
        {0x80, 8, "uint64_t", "capabilities"},
        {0x90, 8, "void*", "script"},
    }, "Roblox per-thread extra space");
    emit_struct(out, "LuaGlobalState", 0x628, {
        {0x1E8, 8, "lua_State*", "mainthread"},
        {0x338, 8, "void*", "type_metatables"},
        {0x620, 8, "void*", "registry"},
    }, "Luau global_State");
    emit_struct(out, "LuaBuffer", 0x10, {
        {0x0, 4, "uint32_t", "gc_flags"},
        {0x4, 4, "uint32_t", "length"},
        {0x8, 8, "void*", "data"},
    }, "Luau buffer");
    emit_struct(out, "lua_Debug", 0x7C, {
        {0x0, 8, "void*", "userdata"},
        {0x9, 1, "uint8_t", "isvararg"},
        {0xA, 1, "uint8_t", "nparams"},
        {0x10, 4, "int32_t", "currentline"},
        {0x20, 8, "const char*", "source"},
        {0x28, 8, "const char*", "what"},
        {0x30, 8, "const char*", "short_src"},
        {0x40, 0x3C, "char", "ssbuf[60]"},
    }, "lua_Debug");
    emit_struct(out, "LuaPage", 0x40, {
        {0x0, 8, "LuaPage*", "list_prev"},
        {0x8, 8, "LuaPage*", "list_next"},
        {0x10, 8, "LuaPage*", "prev"},
        {0x18, 8, "LuaPage*", "next"},
        {0x20, 4, "int32_t", "page_size"},
        {0x24, 4, "int32_t", "block_size"},
        {0x28, 8, "void*", "free_list"},
        {0x30, 4, "int32_t", "free_next"},
        {0x38, 4, "int32_t", "busy_blocks"},
        {0x3C, 1, "uint8_t", "padding"},
    }, "Luau allocator page header");
    emit_struct(out, "LocVar", 0x10, {
        {0x0, 8, "void*", "name"},
        {0x8, 4, "int32_t", "startpc"},
        {0xC, 4, "int32_t", "endpc"},
    }, "Luau local variable debug info");
    (void)flag_type_text;
    (void)flag_type_int;
    (void)flag_type_bool;

    out << "} // namespace Structs\n\n";
    out << "#pragma pack(pop)\n";
    return static_cast<bool>(out);
}

// ---------------------------------------------------------------------------
// Executor-specific detectors and generated runtime profile
// ---------------------------------------------------------------------------
void detect_executor_extras(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* text = img.section(".text");
    const SectionInfo* data = img.section(".data");
    if (!text) return;
    const u64 text_lo = text->va;
    const u64 text_hi = std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size());
    const u64 data_lo = data ? data->va : 0;
    const u64 data_hi = data ? std::min<u64>(static_cast<u64>(data->va) + data->vsize, img.bytes.size()) : 0;
    auto in_data = [&](u64 rva) { return data && rva >= data_lo && rva < data_hi; };

    // EffectiveCaps (from signature) contains `lea rcx,[rip+DefaultCapsMask]`.
    if (out.has("Executor.EffectiveCaps")) {
        const u64 rva = out.value("Executor.EffectiveCaps");
        const u64 end = std::min<u64>(text_hi, rva + 0x80);
        for (u64 p = rva; p + 7 <= end; ++p) {
            if (img.bytes[p] == 0x48 && img.bytes[p + 1] == 0x8D && img.bytes[p + 2] == 0x0D) {
                int32_t disp = 0;
                std::memcpy(&disp, img.bytes.data() + p + 3, 4);
                const int64_t tgt = static_cast<int64_t>(p) + 7 + disp;
                if (tgt > 0 && in_data(static_cast<u64>(tgt))) {
                    out.set("Executor.DefaultCapsMask", static_cast<u64>(tgt), "executor-detector");
                    break;
                }
            }
        }
    }

    const SectionInfo* rdata = img.section(".rdata");
    const u64 rdata_lo = rdata ? rdata->va : 0;
    const u64 rdata_hi = rdata ? std::min<u64>(static_cast<u64>(rdata->va) + rdata->vsize, img.bytes.size()) : 0;
    auto in_rdata = [&](u64 rva) { return rdata && rva >= rdata_lo && rva < rdata_hi; };

    // Bytecode signer tables: locate the linear-evaluation routine by the
    // `movaps xmm0,[rip+constant]; mov rsi,r8; movdqa [rsp],xmm0` prelude, then
    // read the two table base RVAs embedded in the following pxor instructions.
    {
        static const u8 kHead[] = {0x0F, 0x28, 0x05, 0, 0, 0, 0, 0x49, 0x8B, 0xF0, 0x66, 0x0F, 0x7F, 0x04, 0x24};
        u64 hit = 0;
        for (u64 p = text_lo; p + sizeof(kHead) <= text_hi; ++p) {
            bool ok = true;
            for (size_t i = 0; i < sizeof(kHead); ++i) {
                if (i >= 3 && i <= 6) continue;
                if (img.bytes[p + i] != kHead[i]) { ok = false; break; }
            }
            if (ok) { hit = p; break; }
        }
        if (hit) {
            int32_t cdisp = 0;
            std::memcpy(&cdisp, img.bytes.data() + hit + 3, 4);
            const int64_t constant = static_cast<int64_t>(hit) + 7 + cdisp;
            u64 table_a = 0, table_b = 0;
            const u64 qend = std::min<u64>(text_hi, hit + 0x120);
            for (u64 q = hit + sizeof(kHead); q + 10 <= qend && (!table_a || !table_b); ++q) {
                if (img.bytes[q] == 0x66 && img.bytes[q + 1] == 0x41 && img.bytes[q + 2] == 0x0F &&
                    img.bytes[q + 3] == 0xEF && img.bytes[q + 4] == 0x84 && img.bytes[q + 5] == 0xC7) {
                    u32 d = read_u32_at(img.bytes, static_cast<size_t>(q + 6));
                    if (in_rdata(d)) {
                        if (!table_a) table_a = d;
                        else if (d != table_a) table_b = d;
                    }
                }
            }
            if (constant > 0 && in_rdata(static_cast<u64>(constant)) && table_a && table_b) {
                if (table_a < table_b) std::swap(table_a, table_b); // LinearA (+0x100010) above LinearB
                if (table_a == table_b + 0x10010) {
                    out.set("Executor.SignerConstant", static_cast<u64>(constant), "executor-detector");
                    out.set("Executor.SignerLinearA", table_a, "executor-detector");
                    out.set("Executor.SignerLinearB", table_b, "executor-detector");
                    out.set("Executor.SignerTable", table_b - 0x3C0000ULL, "executor-detector");
                }
            }
        }
    }

    // Bytecode magic constant (present verbatim in .rdata/.text).
    {
        static const u8 kMagic[] = {0x52, 0x7A, 0x10, 0x4A, 0x5B, 0x32, 0x09, 0xE0};
        int hits = 0;
        for (u64 p = 0; p + sizeof(kMagic) <= img.bytes.size(); ++p) {
            if (std::memcmp(img.bytes.data() + p, kMagic, sizeof(kMagic)) == 0) {
                ++hits;
                if (hits > 4) break;
            }
        }
        if (hits >= 1 && hits <= 4) out.set("Executor.BytecodeMagic", 0xE009325B4A107A52ULL, "pattern-const");
    }
}

bool write_executor_profile_header(const std::string& path, const OffsetsResult& result,
                                   const std::string& client_version, int* out_missing) {
    struct Entry { const char* key; const char* name; bool u64_value; bool optional = false; };
    static const Entry kEntries[] = {
        {"Luau.LuaVMLoad", "LuaVMLoad", false},
        {"Luau.LuaResume", "LuaResume", false},
        {"Luau.LuaDCallInt", "LuaDCallInt", false},
        {"Luau.luaD_growstack", "LuaDGrowstack", false},
        {"Luau.luaD_rawrunprotected", "LuaDRawRunProtected", false},
        {"Luau.lua_settop", "LuaSetTop", false},
        {"Luau.lua_pushlstring", "LuaPushLStr", false},
        {"Luau.luaH_new", "LuaHNew", false},
        {"Luau.luaF_cloneproto", "LuaCloneProto", false},
        {"Luau.luaD_throw", "LuaDThrow", false},
        {"Luau.lua_error", "LuaError", false},
        {"Luau.luaL_error", "LuaLError", false},
        {"Luau.lua_newuserdata_tagged", "LuaNewUdataTagged", false},
        {"Identity.GetCapabilities", "GetCapabilities", false},
        {"Executor.EffectiveCaps", "EffectiveCaps", false},
        {"Executor.DefaultCapsMask", "DefaultCapsMask", false},
        {"Misc.FakeDatamodelPOINTER", "FakeDataModel", false},
        {"Misc.DataModel", "DataModelOff", false},
        {"Misc.ScriptContextVtable0", "ScriptContextVTable", false},
        {"OpcodeLookupTable", "OpcodeLookup", false},
        {"Signals.FireTouchInterest", "FireTouchInterest", false},
        {"Executor.SignerConstant", "SignerConstant", false},
        {"Executor.SignerLinearA", "SignerLinearA", false},
        {"Executor.SignerLinearB", "SignerLinearB", false},
        {"Executor.SignerTable", "SignerTable", false},
        {"Executor.BytecodeMagic", "BytecodeMagic", true},
        {"Luau.L_Extra", "L_Extra", false},
        {"Luau.L_Top", "L_Top", false},
        {"Luau.L_Base", "L_Base", false},
        {"Luau.L_Stack", "L_Stack", false},
        {"Luau.L_Ci", "L_Ci", false},
        {"Luau.L_Gt", "L_Gt", false},
        {"Luau.L_BaseCi", "L_BaseCi", false},
        {"Luau.L_Status", "L_Status", false},
        {"Luau.L_NCCalls", "L_NCCalls", false},
        {"Luau.L_BaseCCalls", "L_BaseCCalls", false},
        {"Luau.Ci_Func", "Ci_Func", false},
        {"Luau.Ci_Size", "Ci_Size", false},
        {"GlobalState.Base", "Scratch_Base", false},
        {"Misc.GameLoaded", "DataModel_GameLoaded", false},
        {"Misc.Children", "ChildrenOff", false},
        {"TaskScheduler.Pointer", "TaskSchedulerPtr", false},
        {"TaskScheduler.JobStart", "TaskSchedulerJobStart", false, true},
        {"TaskScheduler.JobEnd", "TaskSchedulerJobEnd", false, true},
        {"TaskScheduler.JobEntryStride", "TaskSchedulerJobEntryStride", false, true},
        {"TaskScheduler.JobName0", "TaskSchedulerJobName0", false, true},
        {"TaskScheduler.JobName1", "TaskSchedulerJobName1", false, true},
        {"Identity.ExtraSpaceIdentity", "Extra_Identity", false},
        {"Identity.ExtraSpaceCapabilities", "Extra_Capabilities", false},
        {"Luau.Closure_Env", "Closure_Env", false},
        {"Luau.Closure_Proto", "Closure_Proto", false},
        {"Luau.Closure_CFn", "Closure_CFn", false},
        {"Luau.Closure_IsC", "Closure_IsC", false},
        {"Luau.Table_Metatable", "Table_Metatable", false},
        {"Luau.Table_Readonly", "Table_Readonly", false},
        {"Signals.IterBegin", "IterBegin", false},
        {"Signals.IterEnd", "IterEnd", false},
        {"Signals.Connect", "SignalConnect", false},
        {"Signals.ConnectionRelease", "SignalRelease", false},
        {"Signals.SlotVtableLua", "SlotVtableLua", false},
        {"Signals.SlotVtableLuaProtected", "SlotVtableLuaProtected", false},
        {"Signals.SlotVtableWait", "SlotVtableWait", false},
        {"Signals.ConnectionHead", "SignalConnectionHead", false},
        {"Signals.GuardMask", "SignalGuardMask", false},
        {"Signals.IterGuard", "SignalIterGuard", false},
        {"Signals.IteratorCurrent", "SignalIteratorCurrent", false},
        {"Connection.Invoke", "ConnInvoke", false},
        {"Connection.Next", "ConnNext", false},
        {"Connection.Prev", "ConnPrev", false},
        {"Connection.Signal", "ConnSignal", false},
        {"Connection.Destroy", "ConnDestroy", false},
        {"Connection.Slot", "ConnSlot", false},
        {"Connection.SlotControl", "ConnSlotControl", false},
        {"Connection.Size", "ConnSize", false},
        {"Connection.SlotName", "SlotName", false},
        {"Connection.SlotThreadRef", "SlotThreadRef", false},
        {"Connection.SlotInvokeSlot", "SlotInvokeSlot", false},
        {"Connection.SlotCancelled", "SlotCancelled", false},
        {"Connection.SlotOnce", "SlotOnce", false},
        {"Connection.SlotConsumed", "SlotConsumed", false},
        {"Connection.SlotWaitingThread", "SlotWaitingThread", false},
        {"Connection.SlotKind", "SlotKind", false},
        {"Connection.SlotCallbackRef", "SlotCallbackRef", false},
        {"Connection.SlotKindCallback", "SlotKindCallback", false},
        {"Connection.PrevFlagMask", "ConnPrevFlagMask", false},
        {"Connection.DestroyFlagBit", "ConnDestroyFlagBit", false},
        {"Connection.Weaks", "ConnWeaks", false},
        {"Flags.FireMouseClick", "FireMouseClick", false},
        {"Flags.FireRightMouseClick", "FireRightMouseClick", false},
        {"Flags.FireMouseHoverEnter", "FireMouseHoverEnter", false},
        {"Flags.FireMouseHoverLeave", "FireMouseHoverLeave", false},
        {"Flags.FireProximityPrompt", "FireProximityPrompt", false, true},
        {"FFlags.GetFFlag", "FFlagGet", false, true},
        {"FFlags.SetFFlag", "FFlagSet", false, true},
        {"FastFlags.Registry", "FastFlagRegistry", false, true},
        {"FastFlags.RegistryEnd", "FastFlagEnd", false, true},
        {"FastFlags.RegistryBuckets", "FastFlagBuckets", false, true},
        {"FastFlags.RegistryMask", "FastFlagMask", false, true},
        {"FastFlags.BucketStride", "FastFlagBucketStride", false, true},
        {"FastFlags.BucketTail", "FastFlagBucketTail", false, true},
        {"FastFlags.BucketHead", "FastFlagBucketHead", false, true},
        {"FastFlags.NodeNext", "FastFlagNodeNext", false, true},
        {"FastFlags.NodeKey", "FastFlagNodeKey", false, true},
        {"FastFlags.NodeKeyLength", "FastFlagNodeKeyLength", false, true},
        {"FastFlags.NodeKeyCapacity", "FastFlagNodeKeyCapacity", false, true},
        {"FastFlags.NodeDescriptor", "FastFlagNodeDescriptor", false, true},
        {"FastFlags.DescriptorStorage", "FastFlagDescriptorStorage", false, true},
        {"FastFlags.DescriptorSource", "FastFlagDescriptorSource", false, true},
        {"FastFlags.DescriptorType", "FastFlagDescriptorType", false, true},
        {"FastFlags.DescriptorCached", "FastFlagDescriptorCached", false, true},
        {"FastFlags.DescriptorTypeText", "FastFlagTypeText", false, true},
        {"FastFlags.DescriptorTypeInt", "FastFlagTypeInt", false, true},
        {"FastFlags.DescriptorTypeBool", "FastFlagTypeBool", false, true},
        {"Raknet.SendRaw", "RaknetSendRaw", false, true},
        {"Raknet.SendStream", "RaknetSendStream", false, true},
        {"Raknet.SendShared", "RaknetSendShared", false, true},
        {"Raknet.ReceivePop", "RaknetReceivePop", false, true},
        {"Raknet.SerializePing", "RaknetSerializePing", false, true},
        {"Raknet.UseRbxTransportClient", "RaknetUseRbxTransportClient", false, true},
        {"Raknet.AbstractStreamData", "RaknetAbstractStreamData", false, true},
        {"Raknet.AbstractStreamSize", "RaknetAbstractStreamSize", false, true},
        {"Raknet.PacketLength", "RaknetPacketLength", false, true},
        {"Raknet.PacketData", "RaknetPacketData", false, true},
        {"Raknet.AddressSize", "RaknetAddressSize", false, true},
        {"Raknet.Receive", "RaknetReceive", false, true},
        {"Raknet.RecvFromLoop", "RaknetRecvFromLoop", false, true},
        {"Raknet.ProcessNetworkPacket", "RaknetProcessNetworkPacket", false, true},
        {"Raknet.PeerVTable", "RaknetPeerVTable", false, true},
        {"Raknet.PeerVTableSlots", "RaknetPeerVTableSlots", false, true},
        {"Raknet.SendRawSlot", "RaknetSendRawSlot", false, true},
        {"Raknet.SendStreamSlot", "RaknetSendStreamSlot", false, true},
        {"Raknet.SendSharedSlot", "RaknetSendSharedSlot", false, true},
        {"Raknet.ClientVTable", "RaknetClientVTable", false, true},
        {"Raknet.ClientRecvSlot", "RaknetClientRecvSlot", false, true},
        {"Raknet.JobToPeerOff", "RaknetJobToPeerOff", false, true},
        {"Raknet.PeerClientOff", "RaknetPeerClientOff", false, true},
        {"Raknet.RbxConnVTable", "RaknetRbxConnVTable", false, true},
        {"Raknet.RbxConnVTableSlots", "RaknetRbxConnVTableSlots", false, true},
        {"Raknet.RbxConnSendRawSlot", "RaknetRbxConnSendRawSlot", false, true},
        {"Raknet.RbxConnSendSlot", "RaknetRbxConnSendSlot", false, true},
        {"Raknet.RbxConnRecvSlot", "RaknetRbxConnRecvSlot", false, true},
        {"Raknet.RbxConnPayloadData", "RaknetRbxConnPayloadData", false, true},
        {"Raknet.RbxConnPayloadLength", "RaknetRbxConnPayloadLength", false, true},
        {"Raknet.RbxConnElemStride", "RaknetRbxConnElemStride", false, true},
        {"Raknet.RbxConnElemInlineFlag", "RaknetRbxConnElemInlineFlag", false, true},
        {"Raknet.RbxConnElemOffset", "RaknetRbxConnElemOffset", false, true},
        {"Raknet.RbxConnElemData", "RaknetRbxConnElemData", false, true},
        {"Raknet.RbxConnElemEnd", "RaknetRbxConnElemEnd", false, true},
        {"Raknet.RbxConnElemInlineData", "RaknetRbxConnElemInlineData", false, true},
        {"Raknet.RbxConnElemInlineEnd", "RaknetRbxConnElemInlineEnd", false, true},
        {"Raknet.RbxConnInnerOff", "RaknetRbxConnInnerOff", false, true},
        {"Raknet.RtcAppVTable", "RaknetRtcAppVTable", false, true},
        {"Raknet.RtcAppSendSlot", "RaknetRtcAppSendSlot", false, true},
        {"RbxTransport.Stream.Create", "RbxStreamCreate", false, true},
        {"RbxTransport.Stream.Destroy", "RbxStreamDestroy", false, true},
        {"RbxTransport.Stream.Append", "RbxStreamAppend", false, true},
        {"Actor.desynchronize", "ActorDesynchronize", false, true},
        {"Actor.synchronize", "ActorSynchronize", false, true},
        {"Identity.GetTlsPointer", "GetTlsPointer", false},
        {"Identity.IdentityPointer", "IdentityPointer", false, true},
        {"Identity.TlsIdentity", "TlsIdentity", false, true},
        {"Identity.TlsCapabilities", "TlsCapabilities", false, true},
        {"Identity.TlsRecompute", "TlsRecompute", false, true},
        {"Identity.TlsEngineCapabilities", "TlsEngineCapabilities", false, true},
        {"Identity.ExtraSpaceShared", "ExtraSpaceShared", false, true},
        {"Identity.ExtraSpaceSourcePtr", "ExtraSpaceSourcePtr", false, true},
        {"Identity.NamedCapabilities", "NamedCapabilities", false, true},
        {"Scripts.ModuleScriptByteCode", "ModuleScriptByteCode", false, true},
        {"Scripts.LocalScriptByteCode", "LocalScriptByteCode", false, true},
        {"Scripts.ModuleScriptProtectedString", "ModuleScriptProtectedString", false, true},
        {"Scripts.LocalScriptProtectedString", "LocalScriptProtectedString", false, true},
        {"Scripts.RequireBypass", "RequireBypass", false, true},
        {"Requested.ModuleGlobalState", "ModuleGlobalState", false, true},
        {"Requested.ModuleState", "ModuleState", false, true},
        {"Requested.ModuleSharedStates", "ModuleSharedStates", false, true},
        {"Requested.ScriptContextModules", "ScriptContextModules", false, true},
        {"Requested.ExecutionOwner", "ExecutionOwner", false, true},
        {"Requested.ParallelFlag", "ParallelFlag", false, true},
        {"Requested.VmOwner", "ActorVmOwner", false, true},
        {"Requested.Pool", "ActorPool", false, true},
        {"Requested.PoolStride", "ActorPoolStride", false, true},
        {"Requested.Guard", "ActorGuard", false, true},
        {"Requested.LiveThread", "ActorLiveThread", false, true},
        {"Requested.CreateThreadRef", "CreateThreadRef", false, true},
        {"Requested.LockThreadRef", "LockThreadRef", false, true},
        {"Requested.DestroyThreadRef", "DestroyThreadRef", false, true},
        {"Requested.QueueParallel", "QueueParallel", false, true},
        {"Requested.VmState", "ActorVmState", false, true},
        {"Requested.ActorVm", "ActorVm", false, true},
        {"Requested.SharedScriptVmState", "SharedScriptVmState", false, true},
        {"Requested.QueueOffset", "ScriptQueueOffset", false, true},
        {"RenderStep.Bindings", "RenderStepBindings", false, true},
        {"RenderStep.BindingSize", "RenderStepBindingSize", false, true},
        {"RenderStep.BindingName", "RenderStepBindingName", false, true},
        {"RenderStep.BindingFunction", "RenderStepBindingFunction", false, true},
        {"Misc.Parent", "ParentOff", false, true},
        {"Requested.CallbackAsynchronous", "CallbackAsynchronous", false, true},
        {"Requested.CallbackStorage", "CallbackStorage", false, true},
        {"Requested.LuaAsyncVtable", "LuaAsyncVtable", false, true},
        {"Requested.LuaSyncVtable", "LuaSyncVtable", false, true},
        {"Callbacks.DescriptorMemberOffset", "DescriptorMemberOffset", false, true},
        {"Callbacks.DescriptorMemberFunction", "DescriptorMemberFunction", false, true},
        {"Requested.DescriptorParameters", "DescriptorParameters", false, true},
        {"Requested.TypeIdOffset", "TypeIdOffset", false, true},
        {"Requested.TypeName", "TypeName", false, true},
        {"Instance.CastArgs", "CastArgs", false, true},
        {"Requested.RemoteEventOwningInstance", "RemoteEventOwningInstance", false, true},
        {"Requested.RemoteEventSignature", "RemoteEventSignature", false, true},
        {"Requested.RemoteEventSignatureStride", "RemoteEventSignatureStride", false, true},
        {"Requested.RemoteEventSignatureTypeOffset", "RemoteEventSignatureTypeOffset", false, true},
        {"Requested.RaiseEventVftSlot", "RaiseEventVftSlot", false, true},
    };

    std::vector<std::string> missing;
    for (const auto& e : kEntries) {
        if (!e.optional && !result.has(e.key)) missing.push_back(e.key);
    }
    if (!result.has("Identity.FullCapabilities")) missing.push_back("Identity.FullCapabilities");
    if (!result.has("Identity.RobloxScriptCapability")) missing.push_back("Identity.RobloxScriptCapability");
    if (!result.has("Identity.ThreadIdentity")) missing.push_back("Identity.ThreadIdentity");
    if (out_missing) *out_missing = static_cast<int>(missing.size());

    auto escape_w = [](const std::string& s) {
        std::string r;
        for (char c : s) {
            if (c == '\\' || c == '"') { r.push_back('\\'); r.push_back(c); }
            else if (c == '\n' || c == '\r') r.push_back(' ');
            else r.push_back(c);
        }
        return r;
    };

    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "// Auto-generated by rbx-offset-dumper for " << result.version << ". Do not edit.\n";
    out << "// Regenerate with offset-dumper\\bin\\dumper.exe; every runtime offset comes from the dump.\n";
    out << "#pragma once\n#include <cstdint>\n\n";
    out << "namespace Target {\n";
    out << "    inline constexpr wchar_t kVersion[] = L\"" << escape_w(result.version) << "\";\n";
    const std::string cv = client_version.empty() ? std::string("unknown") : client_version;
    out << "    inline constexpr wchar_t kRobloxVersion[] = L\"" << escape_w(cv) << "\";\n";
    out << "}\n\n";
    if (!missing.empty()) {
        out << "// INCOMPLETE: " << missing.size() << " required executor offsets were not resolved.\n";
        out << "#ifndef BEWST_ME_ALLOW_INCOMPLETE_PROFILE\n#error \"executor profile incomplete: ";
        for (size_t i = 0; i < missing.size(); ++i) out << (i ? ", " : "") << missing[i];
        out << "\"\n#endif\n\n";
    }
    out << "namespace R {\n";
    for (const auto& e : kEntries) {
        if (e.optional && !result.has(e.key)) continue;
        const u64 v = result.value(e.key, 0);
        if (e.u64_value)
            out << "    inline constexpr uint64_t " << e.name << " = 0x" << std::uppercase << std::hex << v << std::dec << "ULL;\n";
        else
            out << "    inline constexpr uint32_t " << e.name << " = 0x" << std::uppercase << std::hex << static_cast<uint32_t>(v) << std::dec << "U;\n";
    }
    const u64 full = result.value("Identity.FullCapabilities", 0);
    const u64 roblox_cap = result.value("Identity.RobloxScriptCapability", 8);
    const u64 thread_id = result.value("Identity.ThreadIdentity", 8);
    out << "    inline constexpr uint64_t FullCapabilities = 0x" << std::uppercase << std::hex << full << "ULL;\n";
    out << "    inline constexpr uint64_t ExecutorCapabilities = FullCapabilities & ~" << roblox_cap << "ULL;\n";
    out << "    inline constexpr uint64_t ThreadIdentity = " << std::dec << thread_id << "ULL;\n";
    out << "}\n";
    return static_cast<bool>(out);
}

}  // namespace rbx
