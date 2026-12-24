#include "self_discovery.hpp"

#include <capstone/capstone.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace rbx {

namespace {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

u32 sd_read_u32(const std::vector<u8>& b, size_t off) {
    u32 v = 0;
    if (off + 4 <= b.size()) std::memcpy(&v, b.data() + off, 4);
    return v;
}

u64 sd_read_u64(const std::vector<u8>& b, size_t off) {
    u64 v = 0;
    if (off + 8 <= b.size()) std::memcpy(&v, b.data() + off, 8);
    return v;
}

struct Fn {
    u32 begin = 0;
    u32 end = 0;
};

struct FuncTable {
    std::vector<Fn> fns;

    void build(const FlatImage& img) {
        struct Raw {
            u32 begin;
            u32 end;
            bool chain;
        };
        std::vector<Raw> raw;
        raw.reserve(img.functions.size());
        for (const auto& rf : img.functions) {
            if (rf.EndAddress <= rf.BeginAddress) continue;
            u8 flags = 0;
            if (rf.UnwindInfoAddress && static_cast<size_t>(rf.UnwindInfoAddress) < img.bytes.size()) {
                flags = static_cast<u8>((img.bytes[rf.UnwindInfoAddress] >> 3) & 0x1f);
            }
            raw.push_back({rf.BeginAddress, rf.EndAddress, (flags & 4) != 0});
        }
        std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.begin < b.begin; });
        fns.clear();
        for (const auto& r : raw) {
            if (r.chain && !fns.empty() && fns.back().end == r.begin) {
                fns.back().end = r.end;
            } else if (!r.chain) {
                fns.push_back({r.begin, r.end});
            }
        }
    }

    const Fn* containing(u32 rva) const {
        size_t lo = 0, hi = fns.size();
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (fns[mid].begin <= rva) lo = mid + 1;
            else hi = mid;
        }
        if (lo == 0) return nullptr;
        const Fn& f = fns[lo - 1];
        return rva < f.end ? &f : nullptr;
    }

    const Fn* by_start(u32 rva) const {
        size_t lo = 0, hi = fns.size();
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (fns[mid].begin < rva) lo = mid + 1;
            else hi = mid;
        }
        if (lo < fns.size() && fns[lo].begin == rva) return &fns[lo];
        return nullptr;
    }
};

struct Cs {
    csh h = 0;
    Cs() {
        if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) == CS_ERR_OK) {
            cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
            cs_option(h, CS_OPT_SYNTAX, CS_OPT_SYNTAX_INTEL);
        }
    }
    ~Cs() {
        if (h) cs_close(&h);
    }
};

struct Dis {
    cs_insn* ins = nullptr;
    size_t n = 0;

    Dis(csh h, const FlatImage& img, u32 rva, size_t max_bytes, size_t max_insns) {
        if (!h || rva >= img.bytes.size()) return;
        const size_t avail = std::min<size_t>(max_bytes, img.bytes.size() - rva);
        if (!avail) return;
        n = cs_disasm(h, img.bytes.data() + rva, avail, rva, max_insns, &ins);
        if (!ins) n = 0;
    }
    ~Dis() {
        if (ins) cs_free(ins, n);
    }
    Dis(const Dis&) = delete;
    Dis& operator=(const Dis&) = delete;
    bool ok(size_t count) const { return n >= count; }
    cs_insn* operator[](size_t i) { return &ins[i]; }
    const cs_insn* operator[](size_t i) const { return &ins[i]; }
};

bool sd_is_text(const FlatImage& img, u64 rva) {
    const SectionInfo* text = img.section(".text");
    return text && rva >= text->va && rva < static_cast<u64>(text->va) + text->vsize &&
           rva < img.bytes.size();
}

bool sd_is_rdata(const FlatImage& img, u64 rva) {
    const SectionInfo* s = img.section(".rdata");
    return s && rva >= s->va && rva < static_cast<u64>(s->va) + s->vsize && rva < img.bytes.size();
}

bool sd_is_data(const FlatImage& img, u64 rva) {
    const SectionInfo* s = img.section(".data");
    return s && rva >= s->va && rva < static_cast<u64>(s->va) + s->vsize && rva < img.bytes.size();
}

void sd_debug(const char* fmt, ...) {
    if (!std::getenv("RBX_SD_DEBUG")) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
}

bool mn(const cs_insn* i, const char* m) { return std::strcmp(i->mnemonic, m) == 0; }
bool mn_has(const cs_insn* i, const char* m) { return std::strstr(i->mnemonic, m) != nullptr; }
bool mn_starts(const cs_insn* i, const char* m) { return std::strncmp(i->mnemonic, m, std::strlen(m)) == 0; }

bool op_is_reg(const cs_x86_op& o, x86_reg r) {
    return o.type == X86_OP_REG && o.reg == r;
}
bool op_is_mem(const cs_x86_op& o) { return o.type == X86_OP_MEM; }
bool mem_base(const cs_x86_op& o, x86_reg r, int64_t disp) {
    return o.type == X86_OP_MEM && o.mem.base == r && o.mem.disp == disp;
}
bool mem_base_anydisp(const cs_x86_op& o, x86_reg r, int64_t t) {
    return o.type == X86_OP_MEM && o.mem.base == r && o.mem.disp == t;
}
bool mem_any(const cs_x86_op& o, int64_t disp) {
    return o.type == X86_OP_MEM && o.mem.disp == disp;
}
bool is_push(const cs_insn* i) { return mn(i, "push") && i->detail && i->detail->x86.op_count >= 1 && i->detail->x86.operands[0].type == X86_OP_REG; }
bool is_call(const cs_insn* i) { return mn(i, "call"); }
bool is_ret(const cs_insn* i) { return mn(i, "ret"); }

const cs_x86_op& o0(const cs_insn* i) { return i->detail->x86.operands[0]; }
const cs_x86_op& o1(const cs_insn* i) { return i->detail->x86.operands[1]; }
int opc(const cs_insn* i) { return i->detail ? static_cast<int>(i->detail->x86.op_count) : 0; }

bool mov_rsp_save(const cs_insn* i, int64_t disp, x86_reg reg) {
    return mn(i, "mov") && opc(i) == 2 && mem_base(o0(i), X86_REG_RSP, disp) && op_is_reg(o1(i), reg);
}

std::string read_cstr_rva(const FlatImage& img, u32 rva, size_t maxlen = 80) {
    if (rva >= img.bytes.size()) return {};
    std::string out;
    for (size_t i = 0; i < maxlen && static_cast<size_t>(rva) + i < img.bytes.size(); ++i) {
        const u8 c = img.bytes[rva + i];
        if (c == 0) return out.size() >= 1 ? out : std::string();
        if (c < 0x20 || c >= 0x7f) return {};
        out.push_back(static_cast<char>(c));
    }
    return {};
}

bool identifier_like(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '_' || c == '.' || c == '-')) return false;
    }
    return true;
}

bool is_call_operand_imm(const cs_insn* i) {
    return mn(i, "call") && opc(i) >= 1 && o0(i).type == X86_OP_IMM;
}

u32 call_target(const cs_insn* i) {
    if (!is_call_operand_imm(i)) return 0;
    return static_cast<u32>(o0(i).imm);
}

std::vector<u32> calls_capstone(csh cs, const FlatImage& img, u32 rva, size_t max_bytes, size_t max_insns) {
    std::vector<u32> out;
    Dis d(cs, img, rva, max_bytes, max_insns);
    for (size_t i = 0; i < d.n; ++i) {
        if (is_call_operand_imm(&d.ins[i])) {
            const u32 t = call_target(&d.ins[i]);
            if (sd_is_text(img, t)) out.push_back(t);
        }
    }
    return out;
}

std::vector<u32> calls_raw(const FlatImage& img, u32 lo, u32 hi) {
    std::vector<u32> out;
    if (hi > img.bytes.size()) hi = static_cast<u32>(img.bytes.size());
    if (lo >= hi) return out;
    const SectionInfo* text = img.section(".text");
    if (!text) return out;
    const u32 t0 = text->va;
    const u32 t1 = static_cast<u32>(std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
    for (u32 p = lo; p + 5 <= hi; ++p) {
        if (img.bytes[p] != 0xE8) continue;
        int32_t rel = 0;
        std::memcpy(&rel, img.bytes.data() + p + 1, 4);
        const int64_t t = static_cast<int64_t>(p) + 5 + rel;
        if (t >= t0 && t < t1) out.push_back(static_cast<u32>(t));
    }
    return out;
}

bool has_direct_call_to(const FlatImage& img, const Fn& f, u32 target) {
    for (u32 t : calls_raw(img, f.begin, f.end)) if (t == target) return true;
    return false;
}

bool bytes_contain(const FlatImage& img, u32 lo, u32 hi, const u8* pat, size_t len) {
    if (hi > img.bytes.size()) hi = static_cast<u32>(img.bytes.size());
    if (lo >= hi || len == 0 || static_cast<u64>(lo) + len > hi) return false;
    for (u32 p = lo; p + len <= hi; ++p) {
        if (std::memcmp(img.bytes.data() + p, pat, len) == 0) return true;
    }
    return false;
}

bool has_u32_le(const FlatImage& img, u32 lo, u32 hi, u32 value) {
    if (hi > img.bytes.size()) hi = static_cast<u32>(img.bytes.size());
    for (u32 p = lo; p + 4 <= hi; ++p) {
        u32 v = sd_read_u32(img.bytes, p);
        if (v == value) return true;
    }
    return false;
}

bool contains_xor_r9d(const FlatImage& img, u32 lo, u32 hi) {
    for (u32 p = lo; p + 3 <= hi; ++p) {
        if (img.bytes[p] == 0x45 && img.bytes[p + 1] == 0x33 && img.bytes[p + 2] == 0xC9) return true;
    }
    return false;
}

bool has_jmp_to(const FlatImage& img, const Fn& f, u32 target) {
    for (u32 p = f.begin; p + 5 <= f.end && p + 5 <= img.bytes.size(); ++p) {
        if (img.bytes[p] != 0xE9) continue;
        int32_t rel = 0;
        std::memcpy(&rel, img.bytes.data() + p + 1, 4);
        const int64_t t = static_cast<int64_t>(p) + 5 + rel;
        if (t == static_cast<int64_t>(target)) return true;
    }
    return false;
}

void set_alias(OffsetsResult& out, const char* key, const char* alias, const char* source) {
    if (out.has(key) && !out.has(alias)) out.set(alias, out.value(key), source);
}

// ---------------------------------------------------------------------------
// Luau registration tables in .rdata (pairs of { name_ptr, function_ptr })
// ---------------------------------------------------------------------------
struct RegEntry {
    std::string name;
    u32 func = 0;
    u32 slot = 0;
};
struct RegTable {
    u32 rva = 0;
    std::vector<RegEntry> entries;
};

std::vector<RegTable> find_registration_tables(const FlatImage& img) {
    std::vector<RegTable> tables;
    const SectionInfo* rdata = img.section(".rdata");
    if (!rdata) return tables;
    const u32 r0 = rdata->va;
    const u32 r1 = static_cast<u32>(std::min<u64>(static_cast<u64>(rdata->va) + rdata->vsize,
                                                   img.bytes.size()));
    std::map<u32, RegEntry> pairs;
    for (u32 p = (r0 & ~7u); p + 16 <= r1; p += 8) {
        const u64 name_va = sd_read_u64(img.bytes, p);
        const u64 func_va = sd_read_u64(img.bytes, p + 8);
        if (name_va < img.image_base || func_va < img.image_base) continue;
        const u64 name_rva = name_va - img.image_base;
        const u64 func_rva = func_va - img.image_base;
        if (!sd_is_rdata(img, name_rva) || !sd_is_text(img, func_rva)) continue;
        const std::string s = read_cstr_rva(img, static_cast<u32>(name_rva));
        if (!identifier_like(s)) continue;
        pairs.emplace(p, RegEntry{s, static_cast<u32>(func_rva), p});
    }
    for (const auto& [p, e] : pairs) {
        if (pairs.count(p - 16)) continue;
        RegTable t;
        t.rva = p;
        u32 q = p;
        for (;;) {
            auto it = pairs.find(q);
            if (it == pairs.end()) break;
            t.entries.push_back(it->second);
            q += 16;
        }
        if (t.entries.size() >= 2) tables.push_back(std::move(t));
    }
    return tables;
}

bool table_has(const RegTable& t, const char* name) {
    for (const auto& e : t.entries) if (e.name == name) return true;
    return false;
}

u32 table_func(const RegTable& t, const char* name) {
    for (const auto& e : t.entries) if (e.name == name) return e.func;
    return 0;
}

void populate_from_tables(const FlatImage& img, OffsetsResult& out, u32& assert_fn, u32& error_fn,
                          u32& print_fn, u32& loadstring_fn) {
    const auto tables = find_registration_tables(img);
    (void)img;
    for (const auto& t : tables) {
        if (table_has(t, "assert") && table_has(t, "error") && table_has(t, "print") &&
            table_has(t, "type") && table_has(t, "select")) {
            assert_fn = table_func(t, "assert");
            error_fn = table_func(t, "error");
            print_fn = table_func(t, "print");
            for (const auto& e : t.entries) {
                out.set("Luau.luaB_" + e.name, e.func, "structural-table");
            }
            continue;
        }
        const char* lib = nullptr;
        if (table_has(t, "concat") && table_has(t, "insert") && table_has(t, "remove") && table_has(t, "sort")) lib = "table";
        else if (table_has(t, "byte") && table_has(t, "format") && table_has(t, "gsub") && table_has(t, "rep")) lib = "string";
        else if (table_has(t, "abs") && table_has(t, "acos") && table_has(t, "random") && table_has(t, "sqrt")) lib = "math";
        else if (table_has(t, "band") && table_has(t, "bor") && table_has(t, "bxor") && table_has(t, "lshift")) lib = "bit32";
        else if (table_has(t, "readi8") && table_has(t, "writei8") && table_has(t, "readstring") && table_has(t, "tostring")) lib = "buffer";
        else if (table_has(t, "create") && table_has(t, "running") && table_has(t, "status") && table_has(t, "yield") && table_has(t, "isyieldable")) lib = "coroutine";
        else if (table_has(t, "magnitude") && table_has(t, "normalize") && table_has(t, "cross") && table_has(t, "dot") && table_has(t, "angle")) lib = "vector";
        else if (table_has(t, "codepoint") && table_has(t, "char") && table_has(t, "codes") && table_has(t, "offset")) lib = "utf8";
        else if (table_has(t, "clock") && table_has(t, "date") && table_has(t, "difftime") && table_has(t, "time")) lib = "os";
        else if (table_has(t, "info") && table_has(t, "traceback") && t.entries.size() <= 8) lib = "debug";
        if (lib) {
            for (const auto& e : t.entries) {
                out.set(std::string("Luau.") + lib + "." + e.name, e.func, "structural-table");
            }
            continue;
        }
        if (table_has(t, "loadstring") && table_has(t, "require") && table_has(t, "print") &&
            table_has(t, "warn")) {
            loadstring_fn = table_func(t, "loadstring");
        }
    }
}

bool is_lua_error_func(csh cs, const FlatImage& img, u32 rva) {
    Dis d(cs, img, rva, 0x20, 6);
    if (!d.ok(3)) return false;
    if (!mn(d[0], "sub") || opc(d[0]) != 2 || !op_is_reg(o0(d[0]), X86_REG_RSP) ||
        o1(d[0]).type != X86_OP_IMM || o1(d[0]).imm != 0x28) return false;
    if (!mn(d[1], "mov") || opc(d[1]) != 2 || o0(d[1]).type != X86_OP_REG ||
        o0(d[1]).reg != X86_REG_EDX || o1(d[1]).type != X86_OP_IMM || o1(d[1]).imm != 2) return false;
    return is_call_operand_imm(d[2]);
}

void detect_luau_core(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out,
                      u32 assert_fn, u32 error_fn, u32 loadstring_fn) {
    if (!assert_fn || !error_fn) return;

    // luaL_error: dominant call target from luaB_assert.
    const Fn* af = ft.containing(assert_fn);
    if (af) {
        const u32 hi = std::min<u32>(static_cast<u32>(img.bytes.size()),
                                     std::min<u32>(af->end, af->begin + 0x400));
        std::map<u32, int> freq;
        for (u32 t : calls_raw(img, assert_fn, hi)) {
            if (t != assert_fn) freq[t]++;
        }
        u32 best = 0;
        int best_count = 0;
        for (const auto& [t, c] : freq) {
            if (c > best_count) { best = t; best_count = c; }
        }
        if (best && best_count >= 2) out.set("Luau.luaL_error", best, "structural-callgraph");
    }

    const u32 luaL = static_cast<u32>(out.value("Luau.luaL_error", 0));
    if (luaL) {
        const auto c = calls_capstone(cs, img, luaL, 0x100, 24);
        if (c.size() >= 2) {
            out.set("Luau.luaL_where", c[0], "structural-callgraph");
            out.set("Luau.lua_pushlstring", c[1], "structural-callgraph");
            const auto wc = calls_capstone(cs, img, c[0], 0x120, 100);
            if (!wc.empty()) out.set("Luau.luaD_growstack", wc[0], "structural-callgraph");
        }
    }

    // lua_error / luaD_throw from luaB_error.
    const Fn* ef = ft.containing(error_fn);
    if (ef) {
        const u32 hi = std::min<u32>(static_cast<u32>(img.bytes.size()),
                                     std::min<u32>(ef->end, ef->begin + 0x500));
        std::vector<u32> targets;
        for (u32 t : calls_raw(img, error_fn, hi)) targets.push_back(t);
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
        for (u32 t : targets) {
            if (is_lua_error_func(cs, img, t)) {
                out.set("Luau.lua_error", t, "structural-callgraph");
                const auto ec = calls_capstone(cs, img, t, 0x20, 6);
                if (!ec.empty()) out.set("Luau.luaD_throw", ec[0], "structural-callgraph");
                break;
            }
        }
    }

    // LuaVMLoad from Roblox loadstring.
    if (loadstring_fn) {
        const Fn* lf = ft.containing(loadstring_fn);
        const u32 hi = lf ? lf->end : std::min<u32>(static_cast<u32>(img.bytes.size()), loadstring_fn + 0x800);
        for (u32 p = loadstring_fn; p + 5 <= hi && p + 5 <= img.bytes.size(); ++p) {
            if (img.bytes[p] != 0xE8) continue;
            int32_t rel = 0;
            std::memcpy(&rel, img.bytes.data() + p + 1, 4);
            const int64_t t = static_cast<int64_t>(p) + 5 + rel;
            if (!sd_is_text(img, static_cast<u64>(t))) continue;
            const u32 lo = (p > loadstring_fn + 16) ? p - 16 : loadstring_fn;
            if (contains_xor_r9d(img, lo, p)) {
                out.set("Luau.LuaVMLoad", static_cast<u32>(t), "structural-callgraph");
                break;
            }
        }
    }

    // luaD_rawrunprotected: tiny indirect-call wrapper directly called by LuaVMLoad.
    const u32 lvm = static_cast<u32>(out.value("Luau.LuaVMLoad", 0));
    if (lvm) {
        const Fn* vf = ft.containing(lvm);
        if (vf) {
            std::vector<u32> targets = calls_raw(img, vf->begin, vf->end);
            std::sort(targets.begin(), targets.end());
            targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
            for (u32 t : targets) {
                const Fn* g = ft.by_start(t);
                if (!g || g->end - g->begin > 0x70) continue;
                static const u8 kIndirectCall[] = {0xFF, 0x15};
                if (bytes_contain(img, g->begin, g->end, kIndirectCall, sizeof(kIndirectCall))) {
                    out.set("Luau.luaD_rawrunprotected", t, "structural-callgraph");
                    break;
                }
            }
        }
    }

    // LuaResume: small luaD_rawrunprotected caller using L_NCCalls and hook globals.
    const u32 rawrun = static_cast<u32>(out.value("Luau.luaD_rawrunprotected", 0));
    if (rawrun) {
        const SectionInfo* text = img.section(".text");
        std::set<u32> callers;
        if (text) {
            const u32 t0 = text->va;
            const u32 t1 = static_cast<u32>(std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
            for (u32 p = t0; p + 5 <= t1; ++p) {
                if (img.bytes[p] != 0xE8) continue;
                int32_t rel = 0;
                std::memcpy(&rel, img.bytes.data() + p + 1, 4);
                if (static_cast<int64_t>(p) + 5 + rel != static_cast<int64_t>(rawrun)) continue;
                if (const Fn* f = ft.containing(p)) callers.insert(f->begin);
            }
        }
        for (u32 begin : callers) {
            const Fn* f = ft.by_start(begin);
            if (!f || f->end - f->begin > 0x200 || f->end - f->begin < 0x50) continue;
            Dis d(cs, img, f->begin, f->end - f->begin, 128);
            int indirect_calls = 0;
            bool word58 = false, g678 = false, g680 = false;
            for (size_t i = 0; i < d.n; ++i) {
                const cs_insn* ins = &d.ins[i];
                const cs_x86& x = ins->detail->x86;
                if (mn(ins, "call") && x.op_count >= 1 && x.operands[0].type == X86_OP_MEM &&
                    x.operands[0].mem.base == X86_REG_RIP) {
                    indirect_calls++;
                }
                for (int k = 0; k < x.op_count; ++k) {
                    const auto& op = x.operands[k];
                    if (op.type != X86_OP_MEM) continue;
                    if (op.mem.disp == 0x58) word58 = true;
                    if (op.mem.disp == 0x678) g678 = true;
                    if (op.mem.disp == 0x680) g680 = true;
                }
            }
            if (indirect_calls >= 2 && word58 && g678 && g680) {
                out.set("Luau.LuaResume", begin, "structural-callgraph");
                break;
            }
        }
    }

    // LuaDCallInt: call-frame entry that increments L->nCcalls and checks call/thread limits.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x400 || len > 0x2000) continue;
        const size_t o = f.begin;
        if (o + 4 > img.bytes.size()) continue;
        if (img.bytes[o] != 0x48 || img.bytes[o + 1] != 0x89 || img.bytes[o + 2] != 0x5C ||
            img.bytes[o + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0x90, 28);
        if (!d.ok(17)) continue;
        if (!mov_rsp_save(d[0], 0x10, X86_REG_RBX)) continue;
        bool pushes = true;
        for (int i = 1; i <= 7; ++i) if (!is_push(d[i])) { pushes = false; break; }
        if (!pushes) continue;
        if (!mn(d[8], "sub") || opc(d[8]) != 2 || !op_is_reg(o0(d[8]), X86_REG_RSP) ||
            o1(d[8]).type != X86_OP_IMM || o1(d[8]).imm != 0x70) continue;
        if (!mn(d[9], "movzx") || opc(d[9]) != 2 || !mem_any(o1(d[9]), 0x58)) continue;
        bool inc = false, store58 = false, lim200 = false;
        for (int i = 10; i < 18; ++i) {
            if (mn_has(d[i], "inc")) inc = true;
            if (mn(d[i], "mov") && opc(d[i]) == 2 && mem_any(o0(d[i]), 0x58)) store58 = true;
            for (int k = 0; k < opc(d[i]); ++k) {
                const auto& op = d[i]->detail->x86.operands[k];
                if (op.type == X86_OP_IMM && (op.imm == 0xc8 || op.imm == 0xe1)) lim200 = true;
            }
        }
        if (inc && store58 && lim200) {
            out.set("Luau.LuaDCallInt", f.begin, "structural-semantic");
            break;
        }
    }

    // luaH_new: Luau table allocator prologue.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x200 || len > 0x4000) continue;
        if (f.begin + 4 > img.bytes.size() || img.bytes[f.begin] != 0x48 ||
            img.bytes[f.begin + 1] != 0x89 || img.bytes[f.begin + 2] != 0x5C ||
            img.bytes[f.begin + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0xA0, 24);
        if (!d.ok(17)) continue;
        if (!mov_rsp_save(d[0], 0x20, X86_REG_RBX)) continue;
        if (!mov_rsp_save(d[1], 0x18, X86_REG_R8D)) continue;
        if (!mn(d[2], "mov") || opc(d[2]) != 2 || !mem_base(o0(d[2]), X86_REG_RSP, 0x10) ||
            !op_is_reg(o1(d[2]), X86_REG_EDX)) continue;
        bool pushes = true;
        for (int i = 3; i <= 9; ++i) if (!is_push(d[i])) { pushes = false; break; }
        if (!pushes) continue;
        if (!mn(d[10], "sub") || opc(d[10]) != 2 || !op_is_reg(o0(d[10]), X86_REG_RSP) ||
            o1(d[10]).type != X86_OP_IMM || o1(d[10]).imm != 0x40) continue;
        if (!mn(d[11], "movzx") || !mem_any(o1(d[11]), 4)) continue;
        if (!mn(d[12], "mov") || !op_is_reg(o1(d[12]), X86_REG_RCX)) continue;
        if (!mn(d[13], "mov") || !mem_any(o1(d[13]), 0x20)) continue;
        if (!mn(d[14], "xor")) continue;
        if (!mn(d[15], "movsx") || !mem_base(o1(d[15]), X86_REG_RIP, o1(d[15]).mem.disp)) continue;
        out.set("Luau.luaH_new", f.begin, "structural-semantic");
        break;
    }

    // luaF_cloneproto: proto duplicator starting with luaF_newproto call and field copy.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x200 || len > 0x4000) continue;
        if (f.begin + 4 > img.bytes.size() || img.bytes[f.begin] != 0x48 ||
            img.bytes[f.begin + 1] != 0x89 || img.bytes[f.begin + 2] != 0x5C ||
            img.bytes[f.begin + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0x90, 24);
        if (!d.ok(17)) continue;
        if (!mov_rsp_save(d[0], 8, X86_REG_RBX)) continue;
        bool pushes = true;
        for (int i = 1; i <= 7; ++i) if (!is_push(d[i])) { pushes = false; break; }
        if (!pushes) continue;
        if (!mn(d[8], "sub") || opc(d[8]) != 2 || !op_is_reg(o0(d[8]), X86_REG_RSP) ||
            o1(d[8]).type != X86_OP_IMM || o1(d[8]).imm != 0x40) continue;
        if (!mn(d[9], "mov") || !op_is_reg(o1(d[9]), X86_REG_RDX)) continue;
        if (!mn(d[10], "mov") || !op_is_reg(o1(d[10]), X86_REG_RCX)) continue;
        if (!is_call_operand_imm(d[11])) continue;
        if (!mn(d[12], "mov") || !op_is_reg(o0(d[12]), X86_REG_R8) || !mem_any(o1(d[12]), 0x40)) continue;
        if (!mn(d[13], "lea") || !op_is_reg(o0(d[13]), X86_REG_R9) || !mem_any(o1(d[13]), 0x40)) continue;
        if (!mn(d[14], "mov") || !op_is_reg(o0(d[14]), X86_REG_RBP)) continue;
        if (!mn(d[15], "lea") || !op_is_reg(o0(d[15]), X86_REG_RDX) || !mem_base(o1(d[15]), X86_REG_RBP, 0x70)) continue;
        if (!mn(d[16], "movzx") || !mem_any(o1(d[16]), 1)) continue;
        out.set("Luau.luaF_cloneproto", f.begin, "structural-semantic");
        break;
    }

    // lua_newuserdata_tagged: GC allocation with L->ci top check.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x100 || len > 0x1200) continue;
        if (f.begin + 4 > img.bytes.size() || img.bytes[f.begin] != 0x40 ||
            img.bytes[f.begin + 1] != 0x53 || img.bytes[f.begin + 2] != 0x41 ||
            img.bytes[f.begin + 3] != 0x55) continue;
        Dis d(cs, img, f.begin, 0x70, 20);
        if (!d.ok(15)) continue;
        if (std::getenv("RBX_SD_DEBUG") && mn(d[3], "sub") && o1(d[3]).type == X86_OP_IMM &&
            o1(d[3]).imm == 0x50 && mn(d[6], "movsxd")) {
            sd_debug("[sd] newudata cand 0x%X len=0x%X r8d=%d\n", f.begin, len, (int)X86_REG_R8D);
            for (size_t k = 0; k < d.n; ++k) {
                sd_debug("  [%zu] %s %s | t0=%d r0=%d t1=%d r1=%d imm=%lld\n", k, d[k]->mnemonic, d[k]->op_str,
                         (int)o0(d[k]).type, (int)o0(d[k]).reg, (int)o1(d[k]).type, (int)o1(d[k]).reg,
                         (long long)o1(d[k]).imm);
            }
        }
        if (!mn(d[0], "push") || !mn(d[1], "push") || !mn(d[2], "push")) continue;
        if (!mn(d[3], "sub") || opc(d[3]) != 2 || !op_is_reg(o0(d[3]), X86_REG_RSP) ||
            o1(d[3]).type != X86_OP_IMM || o1(d[3]).imm != 0x50) continue;
        if (!mem_any(o1(d[4]), 0x20)) continue;
        if (!mn(d[5], "mov") || !op_is_reg(o1(d[5]), X86_REG_RDX)) continue;
        if (!mn(d[6], "movsxd") || !op_is_reg(o1(d[6]), X86_REG_R8D)) continue;
        if (!mn(d[7], "mov") || !op_is_reg(o1(d[7]), X86_REG_RCX)) continue;
        if (!mn(d[8], "mov") || !mn(d[9], "cmp") || !mn_starts(d[10], "jb")) continue;
        if (!mn(d[11], "mov") || !op_is_reg(o0(d[11]), X86_REG_DL)) continue;
        if (!is_call_operand_imm(d[12])) continue;
        if (!mn(d[13], "movzx") || !mem_any(o1(d[13]), 2)) continue;
        if (!mn(d[14], "test")) continue;
        out.set("Luau.lua_newuserdata_tagged", f.begin, "structural-semantic");
        break;
    }
}

void detect_vm_traps(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    (void)cs;
    const SectionInfo* text = img.section(".text");
    if (!text) return;
    const u32 t0 = text->va;
    const u32 t1 = static_cast<u32>(std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
    static const u8 kTrap[] = {0xB9, 0x25, 0x00, 0x00, 0x00, 0xCD, 0x29};
    std::vector<Fn> loops;
    for (u32 p = t0; p + 21 <= t1; ++p) {
        if (img.bytes[p] != 0xB9) continue;
        if (std::memcmp(img.bytes.data() + p, kTrap, sizeof(kTrap)) != 0) continue;
        if (std::memcmp(img.bytes.data() + p + 7, kTrap, sizeof(kTrap)) != 0) continue;
        if (std::memcmp(img.bytes.data() + p + 14, kTrap, sizeof(kTrap)) != 0) continue;
        const Fn* f = ft.containing(p + 14);
        if (!f) continue;
        bool seen = false;
        for (const auto& l : loops) if (l.begin == f->begin) { seen = true; break; }
        if (!seen) loops.push_back(*f);
    }
    if (loops.size() < 2) return;
    std::sort(loops.begin(), loops.end(), [](const Fn& a, const Fn& b) { return a.begin < b.begin; });
    const Fn loop_true = loops[0];
    const Fn loop_false = loops[1];
    out.set("Luau.luau_execute_true", loop_true.begin, "structural-trap");
    out.set("Luau.luau_execute_false", loop_false.begin, "structural-trap");

    std::set<u32> c1, c2;
    for (u32 t : calls_raw(img, loop_true.begin, loop_true.end)) c1.insert(t);
    for (u32 t : calls_raw(img, loop_false.begin, loop_false.end)) c2.insert(t);
    std::set<u32> common;
    for (u32 t : c1) if (c2.count(t)) common.insert(t);
    u32 exec_thunk = 0;
    for (u32 t : common) {
        const Fn* g = ft.by_start(t);
        if (!g) continue;
        if (g->end - g->begin > 0x2000) continue;
        if (has_jmp_to(img, *g, loop_true.begin) && has_jmp_to(img, *g, loop_false.begin)) {
            exec_thunk = t;
            break;
        }
    }
    if (exec_thunk) {
        out.set("Luau.luau_execute", exec_thunk, "structural-trap");
        out.set("Luau.LuauExecute", exec_thunk, "structural-trap");
    }
}

void detect_capabilities(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    // GetCapabilities: switch(identity[0]) over 0..0xD jumping through a relative table.
    const SectionInfo* text = img.section(".text");
    if (text) {
        const u32 t0 = text->va;
        const u32 t1 = static_cast<u32>(std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
        for (u32 p = t0; p + 4 <= t1; ++p) {
            if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x63 || img.bytes[p + 2] != 0x01) continue;
            Dis d(cs, img, p, 0x60, 12);
            if (!d.ok(7)) continue;
            if (!mn(d[0], "movsxd") || opc(d[0]) != 2 || o1(d[0]).type != X86_OP_MEM ||
                o1(d[0]).mem.base != X86_REG_RCX || o1(d[0]).mem.disp != 0) continue;
            if (!mn(d[1], "cmp") || opc(d[1]) != 2 || o1(d[1]).type != X86_OP_IMM || o1(d[1]).imm != 0xd) continue;
            if (!mn_starts(d[2], "ja")) continue;
            if (!mn(d[3], "lea") || opc(d[3]) != 2 || o1(d[3]).type != X86_OP_MEM ||
                o1(d[3]).mem.base != X86_REG_RIP) continue;
            const x86_reg table_reg = o0(d[3]).reg;
            if (!mn(d[4], "mov") || opc(d[4]) != 2 || o1(d[4]).type != X86_OP_MEM ||
                o1(d[4]).mem.base != table_reg || o1(d[4]).mem.index == X86_REG_INVALID ||
                o1(d[4]).mem.scale != 4) continue;
            if (!mn(d[5], "add") || opc(d[5]) != 2) continue;
            if (!mn(d[6], "jmp") || opc(d[6]) != 1 || o0(d[6]).type != X86_OP_REG) continue;
            out.set("Identity.GetCapabilities", p, "structural-semantic");
            out.set("RobloxThread.GetCapabilities", p, "structural-semantic");
            break;
        }
    }

    // EffectiveCaps: reads L->extra, L->capabilities and extra->identity->capabilities.
    // (Leaf function without a .pdata entry, so scan .text directly.)
    {
        const SectionInfo* text_sec = img.section(".text");
        if (text_sec) {
            const u32 lo = text_sec->va;
            const u32 hi = static_cast<u32>(std::min<u64>(static_cast<u64>(text_sec->va) + text_sec->vsize, img.bytes.size()));
            for (u32 p = lo; p + 4 <= hi; ++p) {
                if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x8B ||
                    img.bytes[p + 2] != 0x41 || img.bytes[p + 3] != 0x10) continue;
                Dis d(cs, img, p, 0x100, 40);
                if (!d.ok(6)) continue;
                if (!mn(d[0], "mov") || !mem_base(o1(d[0]), X86_REG_RCX, 0x10)) continue;
                if (!mn(d[1], "mov") || !mem_base(o1(d[1]), X86_REG_RCX, 0x80)) continue;
                if (!mn(d[2], "mov") || !mem_any(o1(d[2]), 0x80)) continue;
                bool has_and = false, has_cmov = false;
                for (size_t i = 3; i < d.n; ++i) {
                    if (mn(d[i], "and")) has_and = true;
                    if (mn(d[i], "cmovne")) has_cmov = true;
                }
                if (has_and && has_cmov) {
                    out.set("Executor.EffectiveCaps", p, "structural-semantic");
                    break;
                }
            }
        }
    }

    // GetTlsPointer: engine TLS slot resolver (bitmap + destructor callback path).
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x50 || len > 0x120) continue;
        if (f.begin + 12 > img.bytes.size()) continue;
        if (img.bytes[f.begin] < 0x50 || img.bytes[f.begin] > 0x57) continue;
        if (img.bytes[f.begin + 4] != 0x48 || img.bytes[f.begin + 5] != 0x83 ||
            img.bytes[f.begin + 6] != 0xEC || img.bytes[f.begin + 7] != 0x28) continue;
        Dis d(cs, img, f.begin, std::min<u32>(len, 0xD0), 40);
        if (!d.ok(18)) continue;
        if (!mn(d[0], "push") || !mn(d[1], "push") || !mn(d[2], "push") || !mn(d[3], "push")) continue;
        if (!mn(d[4], "sub") || opc(d[4]) != 2 || !op_is_reg(o0(d[4]), X86_REG_RSP) ||
            o1(d[4]).type != X86_OP_IMM || o1(d[4]).imm != 0x28) continue;
        if (!mn(d[5], "lea") || opc(d[5]) != 2 || !mem_base(o1(d[5]), X86_REG_RSP, 0x20)) continue;
        if (!mn(d[6], "mov") || !op_is_reg(o0(d[6]), X86_REG_EDI) || !op_is_reg(o1(d[6]), X86_REG_EDX)) continue;
        if (!mn(d[7], "mov") || !op_is_reg(o0(d[7]), X86_REG_RSI) || !op_is_reg(o1(d[7]), X86_REG_RCX)) continue;
        if (!is_call_operand_imm(d[8])) continue;
        if (!mn(d[9], "mov") || !op_is_reg(o0(d[9]), X86_REG_RCX) || !op_is_reg(o1(d[9]), X86_REG_RAX)) continue;
        if (!is_call_operand_imm(d[10])) continue;
        if (!mn(d[11], "test") || !op_is_reg(o0(d[11]), X86_REG_EDI)) continue;
        if (!mn_starts(d[12], "jne")) continue;
        if (!mn(d[13], "mov") || !op_is_reg(o0(d[13]), X86_REG_RAX) || !mem_any(o1(d[13]), 0x68)) continue;
        if (!mn(d[14], "mov") || !op_is_reg(o0(d[14]), X86_REG_RBX) || !mem_any(o1(d[14]), 0x58)) continue;
        if (!mn(d[15], "movzx") || !op_is_reg(o0(d[15]), X86_REG_EDI) || !mem_any(o1(d[15]), 0x12)) continue;
        out.set("Identity.GetTlsPointer", f.begin, "structural-semantic");
        out.set("RobloxThread.GetTssSlot", f.begin, "structural-semantic");
        break;
    }
}

void detect_fflag_and_cast(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    static const u8 kFnv[] = {0x25, 0x23, 0x22, 0x84, 0xE4, 0x9C, 0xF2, 0xCB};
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x90 || len > 0x600) continue;
        if (f.begin + 4 > img.bytes.size()) continue;
        if (img.bytes[f.begin] != 0x48 || img.bytes[f.begin + 1] != 0x89 ||
            img.bytes[f.begin + 2] != 0x5C || img.bytes[f.begin + 3] != 0x24) continue;
        const u32 body_hi = std::min<u32>(f.end, f.begin + 0x120);
        if (!bytes_contain(img, f.begin, body_hi, kFnv, sizeof(kFnv))) continue;
        Dis d(cs, img, f.begin, 0x60, 12);
        if (!d.ok(10)) continue;
        if (!mov_rsp_save(d[0], 0x20, X86_REG_RBX)) continue;
        if (!mn(d[1], "push") || !mn(d[2], "push") || !mn(d[3], "push")) continue;
        if (!mn(d[4], "sub") || opc(d[4]) != 2 || !op_is_reg(o0(d[4]), X86_REG_RSP) ||
            o1(d[4]).type != X86_OP_IMM || o1(d[4]).imm != 0x50) continue;
        if (!mn(d[5], "mov") || !mem_base(o1(d[5]), X86_REG_RIP, o1(d[5]).mem.disp)) continue;
        if (!mn(d[6], "xor") || opc(d[6]) != 2 || !op_is_reg(o0(d[6]), X86_REG_RAX) ||
            !op_is_reg(o1(d[6]), X86_REG_RSP)) continue;
        if (!mov_rsp_save(d[7], 0x40, X86_REG_RAX)) continue;
        out.set("FFlags.GetFFlag", f.begin, "structural-semantic");
        break;
    }

    // CastArgs: Variant argument caster used by RemoteEvent dispatch.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x300 || len > 0x1800) continue;
        if (f.begin + 12 > img.bytes.size()) continue;
        if (img.bytes[f.begin] != 0x40 || img.bytes[f.begin + 1] != 0x55 ||
            img.bytes[f.begin + 2] != 0x53 || img.bytes[f.begin + 3] != 0x56) continue;
        Dis d(cs, img, f.begin, 0x60, 16);
        if (!d.ok(14)) continue;
        if (!mn(d[0], "push") || !mn(d[1], "push") || !mn(d[2], "push") || !mn(d[3], "push") ||
            !mn(d[4], "push")) continue;
        if (!mn(d[5], "lea") || opc(d[5]) != 2 || !mem_base(o1(d[5]), X86_REG_RSP, -0x2f)) continue;
        if (!mn(d[6], "sub") || opc(d[6]) != 2 || !op_is_reg(o0(d[6]), X86_REG_RSP) ||
            o1(d[6]).type != X86_OP_IMM) continue;
        if (!mn(d[7], "mov") || !mem_base(o1(d[7]), X86_REG_RIP, o1(d[7]).mem.disp)) continue;
        if (!mn(d[8], "xor") || opc(d[8]) != 2 || !op_is_reg(o1(d[8]), X86_REG_RSP)) continue;
        if (!mn(d[9], "mov") || !mem_base(o0(d[9]), X86_REG_RBP, 0x1f)) continue;
        if (!mn(d[10], "movzx") || !op_is_reg(o1(d[10]), X86_REG_R9B)) continue;
        if (!mn(d[11], "mov") || !op_is_reg(o1(d[11]), X86_REG_R8)) continue;
        if (!mn(d[12], "movsxd") || !op_is_reg(o1(d[12]), X86_REG_EDX)) continue;
        if (!mn(d[13], "mov") || !op_is_reg(o1(d[13]), X86_REG_RCX)) continue;
        out.set("Instance.CastArgs", f.begin, "structural-semantic");
        break;
    }
}

void detect_fire_helpers(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    // FireTouchInterest: touches a Primitive through WorldRoot and Part.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x80 || len > 0x500) continue;
        if (f.begin + 4 > img.bytes.size()) continue;
        if (img.bytes[f.begin] != 0x48 || img.bytes[f.begin + 1] != 0x89 ||
            img.bytes[f.begin + 2] != 0x5C || img.bytes[f.begin + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0x60, 18);
        if (!d.ok(12)) continue;
        if (!mov_rsp_save(d[0], 8, X86_REG_RBX)) continue;
        if (!mov_rsp_save(d[1], 0x10, X86_REG_RSI)) continue;
        if (!mn(d[2], "push") || !mn(d[3], "sub")) continue;
        if (!mn(d[4], "mov") || !op_is_reg(o0(d[4]), X86_REG_RDI) || !mem_any(o1(d[4]), 0x138)) continue;
        if (!mn(d[5], "movzx") || !op_is_reg(o0(d[5]), X86_REG_ESI) || !op_is_reg(o1(d[5]), X86_REG_R9B)) continue;
        if (!mn(d[6], "mov") || !op_is_reg(o0(d[6]), X86_REG_RBX)) continue;
        if (!mn(d[7], "test") || !op_is_reg(o0(d[7]), X86_REG_RDI)) continue;
        if (!mn_starts(d[8], "je")) continue;
        if (!mn(d[9], "mov") || !op_is_reg(o0(d[9]), X86_REG_RCX) || !mem_any(o1(d[9]), 0xA70)) continue;
        if (!is_call_operand_imm(d[10])) continue;
        out.set("Signals.FireTouchInterest", f.begin, "structural-semantic");
        break;
    }

    // FireMouseClick / FireRightMouseClick share the click-detector prologue.
    std::vector<u32> clicks;
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x150 || len > 0x600) continue;
        if (f.begin + 4 > img.bytes.size()) continue;
        if (img.bytes[f.begin] != 0x48 || img.bytes[f.begin + 1] != 0x89 ||
            img.bytes[f.begin + 2] != 0x5C || img.bytes[f.begin + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0x60, 18);
        if (!d.ok(11)) continue;
        if (!mov_rsp_save(d[0], 0x18, X86_REG_RBX)) continue;
        if (!mn(d[1], "push") || !mn(d[2], "push") || !mn(d[3], "push")) continue;
        if (!mn(d[4], "sub") || opc(d[4]) != 2 || !op_is_reg(o0(d[4]), X86_REG_RSP) ||
            o1(d[4]).type != X86_OP_IMM || o1(d[4]).imm != 0x70) continue;
        if (!mn(d[5], "mov") || !op_is_reg(o0(d[5]), X86_REG_RDI) || !op_is_reg(o1(d[5]), X86_REG_R8)) continue;
        if (!mn(d[6], "mov") || !op_is_reg(o0(d[6]), X86_REG_RSI) || !op_is_reg(o1(d[6]), X86_REG_RCX)) continue;
        if (!mn(d[7], "xor") || !op_is_reg(o0(d[7]), X86_REG_EBP) || !op_is_reg(o1(d[7]), X86_REG_EBP)) continue;
        if (!mem_base(o0(d[8]), X86_REG_RSP, 0x98)) continue;
        if (!mn(d[9], "movss") || !mem_any(o1(d[9]), 0xD0)) continue;
        if (!mn(d[10], "comiss")) continue;
        clicks.push_back(f.begin);
    }
    if (clicks.size() == 2) {
        std::sort(clicks.begin(), clicks.end());
        out.set("Flags.FireMouseClick", clicks[0], "structural-semantic-pair");
        out.set("Flags.FireRightMouseClick", clicks[1], "structural-semantic-pair");
    }

    // Mouse hover enter/leave share a large prologue but differ in the frame slot
    // and the optional virtual call at entry.
    u32 enter = 0, leave = 0;
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x150 || len > 0x600) continue;
        if (f.begin + 4 > img.bytes.size()) continue;
        if (img.bytes[f.begin] != 0x48 || img.bytes[f.begin + 1] != 0x89 ||
            img.bytes[f.begin + 2] != 0x5C || img.bytes[f.begin + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0x70, 20);
        if (!d.ok(13)) continue;
        bool first8 = mov_rsp_save(d[0], 8, X86_REG_RBX);
        bool first10 = mov_rsp_save(d[0], 0x10, X86_REG_RBX);
        if (!first8 && !first10) continue;
        if (mov_rsp_save(d[1], 0x18, X86_REG_RBP) &&
            (std::getenv("RBX_SD_DEBUG"))) {
            sd_debug("[sd] hover cand 0x%X first8=%d first10=%d i3=%s i4=%s i8=%s disp8=%lld i9=%s\n", f.begin,
                     (int)first8, (int)first10, d[3]->mnemonic, d[4]->mnemonic, d[8]->mnemonic,
                     (long long)o0(d[8]).mem.disp, d[9]->mnemonic);
        }
        if (!mov_rsp_save(d[1], 0x18, X86_REG_RBP)) continue;
        if (!mov_rsp_save(d[2], 0x20, X86_REG_RSI)) continue;
        if (!mn(d[3], "push") || !op_is_reg(o0(d[3]), X86_REG_RDI)) continue;
        if (!mn(d[4], "sub") || opc(d[4]) != 2 || !op_is_reg(o0(d[4]), X86_REG_RSP) ||
            o1(d[4]).type != X86_OP_IMM || o1(d[4]).imm != 0x70) continue;
        if (!mn(d[5], "mov") || !op_is_reg(o0(d[5]), X86_REG_RDI) || !op_is_reg(o1(d[5]), X86_REG_RDX)) continue;
        if (!mn(d[6], "mov") || !op_is_reg(o0(d[6]), X86_REG_RSI) || !op_is_reg(o1(d[6]), X86_REG_RCX)) continue;
        if (!mn(d[7], "xor") || !op_is_reg(o0(d[7]), X86_REG_EBP) || !op_is_reg(o1(d[7]), X86_REG_EBP)) continue;
        if (first8 && mem_base(o0(d[8]), X86_REG_RSP, 0x88) && mn(d[9], "test") &&
            op_is_reg(o0(d[9]), X86_REG_RDX)) {
            enter = f.begin;
        } else if (first10 && mem_base(o0(d[8]), X86_REG_RSP, 0x80) && mn(d[9], "mov") &&
                   op_is_reg(o0(d[9]), X86_REG_RAX) && mem_base(o1(d[9]), X86_REG_RCX, 0)) {
            leave = f.begin;
        }
    }
    if (enter) out.set("Flags.FireMouseHoverEnter", enter, "structural-semantic");
    if (leave) out.set("Flags.FireMouseHoverLeave", leave, "structural-semantic");
}

void detect_signal_helpers(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    // ConnectionRelease: intrusive refcount release with recursive self-call.
    u32 release = 0;
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x50 || len > 0x140) continue;
        if (f.begin + 4 > img.bytes.size()) continue;
        if (img.bytes[f.begin] != 0x48 || img.bytes[f.begin + 1] != 0x89 ||
            img.bytes[f.begin + 2] != 0x5C || img.bytes[f.begin + 3] != 0x24) continue;
        Dis d(cs, img, f.begin, 0x60, 16);
        if (!d.ok(10)) continue;
        if (!mov_rsp_save(d[0], 0x10, X86_REG_RBX)) continue;
        if (!mn(d[1], "push") || !op_is_reg(o0(d[1]), X86_REG_RDI)) continue;
        if (!mn(d[2], "sub") || opc(d[2]) != 2 || !op_is_reg(o0(d[2]), X86_REG_RSP) ||
            o1(d[2]).type != X86_OP_IMM || o1(d[2]).imm != 0x20) continue;
        if (!mn(d[3], "mov") || !op_is_reg(o0(d[3]), X86_REG_RBX) || !op_is_reg(o1(d[3]), X86_REG_RCX)) continue;
        if (!mn(d[4], "movzx") || !mem_any(o1(d[4]), 0x18)) continue;
        if (!mn(d[5], "sar") || !mn(d[6], "test")) continue;
        if (!mn_starts(d[7], "je")) continue;
        if (!mn(d[8], "mov") || !op_is_reg(o0(d[8]), X86_REG_RAX) || !mem_any(o1(d[8]), 0x28)) continue;
        if (!mn(d[9], "call") || opc(d[9]) != 1 || o0(d[9]).type != X86_OP_MEM) continue;
        if (!has_direct_call_to(img, f, f.begin)) continue;
        release = f.begin;
        break;
    }
    if (!release) return;
    out.set("Signals.ConnectionRelease", release, "structural-semantic");

    u32 connect = 0, iter_begin = 0, iter_end = 0;
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (f.begin + 8 > img.bytes.size()) continue;

        // Connect: signal list mutation guarded by the global signal lock.
        if (!connect && len >= 0x100 && len <= 0x180 &&
            img.bytes[f.begin] == 0x48 && img.bytes[f.begin + 1] == 0x89 &&
            img.bytes[f.begin + 2] == 0x5C && img.bytes[f.begin + 3] == 0x24 &&
            img.bytes[f.begin + 4] == 0x18) {
            Dis d(cs, img, f.begin, 0x60, 18);
            if (d.ok(11) && mov_rsp_save(d[0], 0x18, X86_REG_RBX) &&
                mov_rsp_save(d[1], 0x20, X86_REG_RBP) && mn(d[2], "push") && mn(d[3], "push") &&
                mn(d[4], "push") && mn(d[5], "sub") && op_is_reg(o0(d[5]), X86_REG_RSP) &&
                o1(d[5]).type == X86_OP_IMM && o1(d[5]).imm == 0x20 &&
                mn(d[6], "mov") && op_is_reg(o0(d[6]), X86_REG_RBP) && op_is_reg(o1(d[6]), X86_REG_RDX) &&
                mn(d[7], "mov") && op_is_reg(o0(d[7]), X86_REG_RDI) && op_is_reg(o1(d[7]), X86_REG_RCX) &&
                mn(d[8], "and") && opc(d[8]) == 2 && mem_base(o0(d[8]), X86_REG_RDX, 0x18) &&
                o1(d[8]).type == X86_OP_IMM && o1(d[8]).imm == 7 &&
                is_call_operand_imm(d[9])) {
                connect = f.begin;
            }
        }

        // IteratorBegin: small snapshot helper with locked iteration guard.
        if (!iter_begin && len >= 0x60 && len <= 0xA0 &&
            img.bytes[f.begin] == 0x48 && img.bytes[f.begin + 1] == 0x89 &&
            img.bytes[f.begin + 2] == 0x5C && img.bytes[f.begin + 3] == 0x24 &&
            img.bytes[f.begin + 4] == 8) {
            Dis d(cs, img, f.begin, len, 48);
            if (d.ok(10) && mov_rsp_save(d[0], 8, X86_REG_RBX) &&
                mov_rsp_save(d[1], 0x18, X86_REG_RSI) &&
                mn(d[2], "push") && op_is_reg(o0(d[2]), X86_REG_RDI) &&
                mn(d[3], "sub") && o1(d[3]).type == X86_OP_IMM && o1(d[3]).imm == 0x20 &&
                mn(d[4], "mov") && op_is_reg(o0(d[4]), X86_REG_RSI) && op_is_reg(o1(d[4]), X86_REG_RDX) &&
                mn(d[5], "mov") && op_is_reg(o0(d[5]), X86_REG_RBX) && op_is_reg(o1(d[5]), X86_REG_RCX) &&
                is_call_operand_imm(d[6]) &&
                mn(d[7], "mov") && op_is_reg(o0(d[7]), X86_REG_RDI) && op_is_reg(o1(d[7]), X86_REG_RAX) &&
                mn(d[8], "mov") && op_is_reg(o0(d[8]), X86_REG_RCX) && op_is_reg(o1(d[8]), X86_REG_RAX)) {
                bool xadd14 = false;
                for (size_t i = 9; i < d.n; ++i) {
                    if (!mn_has(d[i], "xadd")) continue;
                    for (int k = 0; k < opc(d[i]); ++k) {
                        const auto& op = d[i]->detail->x86.operands[k];
                        if (op.type == X86_OP_MEM && op.mem.disp == 0x14) xadd14 = true;
                    }
                }
                if (xadd14) iter_begin = f.begin;
            }
        }

        // IteratorEnd: release-side guard clearing the iterator bitmask.
        if (!iter_end && len >= 0xF0 && len <= 0x140 &&
            img.bytes[f.begin] == 0x48 && img.bytes[f.begin + 1] == 0x89 &&
            img.bytes[f.begin + 2] == 0x5C && img.bytes[f.begin + 3] == 0x24 &&
            img.bytes[f.begin + 4] == 0x10) {
            Dis d(cs, img, f.begin, 0x70, 18);
            if (d.ok(10) && mov_rsp_save(d[0], 0x10, X86_REG_RBX) &&
                mn(d[1], "push") && op_is_reg(o0(d[1]), X86_REG_RDI) &&
                mn(d[2], "sub") && o1(d[2]).type == X86_OP_IMM && o1(d[2]).imm == 0x30 &&
                mn(d[3], "mov") && op_is_reg(o0(d[3]), X86_REG_RDI) && op_is_reg(o1(d[3]), X86_REG_RCX) &&
                mn(d[4], "mov") && op_is_reg(o0(d[4]), X86_REG_EBX) && mem_any(o1(d[4]), 0x14) &&
                mn(d[5], "mov") && op_is_reg(o0(d[5]), X86_REG_EAX) && mem_any(o1(d[5]), 0x10) &&
                mn(d[6], "and") && op_is_reg(o0(d[6]), X86_REG_EAX) && op_is_reg(o1(d[6]), X86_REG_EBX) &&
                mn_starts(d[7], "je") && mn(d[8], "cmp") && mn_starts(d[9], "jne")) {
                iter_end = f.begin;
            }
        }
    }
    if (connect) out.set("Signals.Connect", connect, "structural-semantic");
    if (iter_begin) out.set("Signals.IterBegin", iter_begin, "structural-semantic");
    if (iter_end) out.set("Signals.IterEnd", iter_end, "structural-semantic");
}

void detect_lua_vtables_and_streams(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    // LuaAsync / LuaSync closure thunk vtables.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x80 || len > 0xA00) continue;
        if (f.begin + 8 > img.bytes.size()) continue;

        if (!out.has("Vtbl.LuaAsyncSlot0") && img.bytes[f.begin] == 0x40 &&
            img.bytes[f.begin + 1] == 0x55 && img.bytes[f.begin + 2] == 0x53 &&
            img.bytes[f.begin + 3] == 0x56 && img.bytes[f.begin + 4] == 0x57 &&
            img.bytes[f.begin + 5] == 0x48 && img.bytes[f.begin + 6] == 0x8D &&
            img.bytes[f.begin + 7] == 0x6C) {
            Dis d(cs, img, f.begin, 0x80, 22);
            sd_debug("[sd] async cand 0x%X n=%zu ok=%d: ", f.begin, d.n, (int)d.ok(18));
            for (size_t k = 0; k < std::min<size_t>(d.n, 18); ++k) sd_debug("%zu:%s/%s ", k, d[k]->mnemonic, d[k]->op_str);
            sd_debug("\n");
            if (d.ok(18) && mn(d[0], "push") && mn(d[1], "push") && mn(d[2], "push") &&
                mn(d[3], "push") && mn(d[4], "lea") && mem_base(o1(d[4]), X86_REG_RSP, -0x3f) &&
                mn(d[5], "sub") && o1(d[5]).type == X86_OP_IMM && o1(d[5]).imm == 0xc8 &&
                mn(d[6], "mov") && op_is_reg(o0(d[6]), X86_REG_RBX) && op_is_reg(o1(d[6]), X86_REG_R8) &&
                mn(d[7], "mov") && op_is_reg(o0(d[7]), X86_REG_RDI) && op_is_reg(o1(d[7]), X86_REG_RCX) &&
                mn(d[8], "mov") && mem_base(o1(d[8]), X86_REG_RDX, 0) &&
                mn(d[9], "mov") && mem_base(o0(d[9]), X86_REG_RBP, -0x59) &&
                mn(d[10], "mov") && mem_base(o1(d[10]), X86_REG_RDX, 8) &&
                mn(d[11], "mov") && mem_base(o0(d[11]), X86_REG_RBP, -0x51) &&
                mn(d[12], "xor") && op_is_reg(o0(d[12]), X86_REG_ESI) && op_is_reg(o1(d[12]), X86_REG_ESI) &&
                mn(d[13], "mov") && mem_base(o0(d[13]), X86_REG_RDX, 0) &&
                mn(d[14], "mov") && mem_base(o0(d[14]), X86_REG_RDX, 8)) {
                out.set("Vtbl.LuaAsyncSlot0", f.begin, "structural-semantic");
            }
        }

        if (!out.has("Vtbl.LuaSyncSlot0") && img.bytes[f.begin] == 0x48 &&
            img.bytes[f.begin + 1] == 0x89 && img.bytes[f.begin + 2] == 0x5C &&
            img.bytes[f.begin + 3] == 0x24) {
            Dis d(cs, img, f.begin, 0x80, 22);
            if (f.begin == 0x2004790) {
                sd_debug("[sd] sync cand n=%zu ok=%d: ", d.n, (int)d.ok(17));
                for (size_t k = 0; k < std::min<size_t>(d.n, 18); ++k) sd_debug("%zu:%s/%s ", k, d[k]->mnemonic, d[k]->op_str);
                sd_debug("\n");
            }
            if (d.ok(17) && mov_rsp_save(d[0], 0x10, X86_REG_RBX) &&
                mov_rsp_save(d[1], 0x18, X86_REG_RBP) &&
                mov_rsp_save(d[2], 0x20, X86_REG_RSI) &&
                mov_rsp_save(d[3], 8, X86_REG_RCX) &&
                mn(d[4], "push") && op_is_reg(o0(d[4]), X86_REG_RDI) &&
                mn(d[5], "sub") && o1(d[5]).type == X86_OP_IMM && o1(d[5]).imm == 0x50 &&
                mn(d[6], "mov") && op_is_reg(o0(d[6]), X86_REG_RBX) && op_is_reg(o1(d[6]), X86_REG_RCX) &&
                mn(d[7], "movups") && op_is_reg(o0(d[7]), X86_REG_XMM0) && mem_base(o1(d[7]), X86_REG_R8, 0) &&
                mn(d[8], "mov") && mem_any(o1(d[8]), 8) &&
                mn(d[9], "test") && op_is_reg(o0(d[9]), X86_REG_RAX) && op_is_reg(o1(d[9]), X86_REG_RAX) &&
                mn_starts(d[10], "je") && mn(d[11], "lock") == false &&
                mn_has(d[11], "inc") &&
                mn(d[12], "mov") && op_is_reg(o0(d[12]), X86_REG_RDI) &&
                mem_base(o1(d[12]), X86_REG_RDX, 0) &&
                mn(d[13], "mov") && mem_base(o0(d[13]), X86_REG_RSP, 0x30) &&
                mn(d[14], "mov") && mem_base(o1(d[14]), X86_REG_RDX, 8) &&
                mn(d[15], "mov") && op_is_reg(o0(d[15]), X86_REG_RSI) &&
                mn(d[16], "mov") && mem_base(o0(d[16]), X86_REG_RSP, 0x38)) {
                out.set("Vtbl.LuaSyncSlot0", f.begin, "structural-semantic");
            }
        }
    }

    // RbxTransport stream helpers.
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x40 || len > 0x1000) continue;
        if (f.begin + 8 > img.bytes.size()) continue;

        if (!out.has("RbxTransport.Stream.Create") && img.bytes[f.begin] == 0x4C &&
            img.bytes[f.begin + 1] == 0x8B && img.bytes[f.begin + 2] == 0xDC &&
            img.bytes[f.begin + 3] == 0x49 && img.bytes[f.begin + 4] == 0x89 &&
            img.bytes[f.begin + 5] == 0x4B && img.bytes[f.begin + 6] == 0x08) {
            Dis d(cs, img, f.begin, 0x90, 50);
            if (d.ok(24) && mn(d[0], "mov") && op_is_reg(o0(d[0]), X86_REG_R11) &&
                op_is_reg(o1(d[0]), X86_REG_RSP) &&
                mn(d[1], "mov") && mem_base(o0(d[1]), X86_REG_R11, 8) &&
                op_is_reg(o1(d[1]), X86_REG_RCX) &&
                mn(d[2], "push") && mn(d[3], "push") && mn(d[4], "push") && mn(d[5], "push") &&
                mn(d[6], "push") && mn(d[7], "push") && mn(d[8], "push") && mn(d[9], "push") &&
                mn(d[10], "sub") && o1(d[10]).type == X86_OP_IMM && o1(d[10]).imm == 0x38 &&
                mn(d[11], "mov") && op_is_reg(o0(d[11]), X86_REG_R14) && op_is_reg(o1(d[11]), X86_REG_R8) &&
                mn(d[12], "mov") && op_is_reg(o0(d[12]), X86_REG_RBX) && op_is_reg(o1(d[12]), X86_REG_RCX) &&
                mn(d[13], "xor") && op_is_reg(o0(d[13]), X86_REG_R12D) && op_is_reg(o1(d[13]), X86_REG_R12D) &&
                mn(d[14], "mov") && mem_base(o0(d[14]), X86_REG_RCX, 0) &&
                mn(d[15], "mov") && mem_base(o0(d[15]), X86_REG_RCX, 8) &&
                mn(d[16], "mov") && mem_base(o0(d[16]), X86_REG_RCX, 0x10) &&
                mn(d[17], "mov") && mem_base(o0(d[17]), X86_REG_RCX, 0x18) &&
                mn(d[18], "mov") && mem_base(o0(d[18]), X86_REG_RCX, 0x20) &&
                mn(d[19], "mov") && mem_base(o0(d[19]), X86_REG_RCX, 0x28) &&
                mn(d[20], "mov") && mem_base(o0(d[20]), X86_REG_RCX, 0x30)) {
                out.set("RbxTransport.Stream.Create", f.begin, "structural-semantic");
            }
        }

        if (!out.has("RbxTransport.Stream.Append") && img.bytes[f.begin] == 0x48 &&
            img.bytes[f.begin + 1] == 0x89 && img.bytes[f.begin + 2] == 0x74 &&
            img.bytes[f.begin + 3] == 0x24 && img.bytes[f.begin + 4] == 0x10 &&
            img.bytes[f.begin + 5] == 0x57 && img.bytes[f.begin + 6] == 0x48 &&
            img.bytes[f.begin + 7] == 0x83) {
            Dis d(cs, img, f.begin, 0x70, 18);
            if (d.ok(11) && mov_rsp_save(d[0], 0x10, X86_REG_RSI) &&
                mn(d[1], "push") && op_is_reg(o0(d[1]), X86_REG_RDI) &&
                mn(d[2], "sub") && o1(d[2]).type == X86_OP_IMM && o1(d[2]).imm == 0x30 &&
                mn(d[3], "cmp") && opc(d[3]) == 2 && mem_base(o0(d[3]), X86_REG_RCX, 0x38) &&
                o1(d[3]).type == X86_OP_IMM && o1(d[3]).imm == 0 &&
                mn(d[4], "mov") && op_is_reg(o0(d[4]), X86_REG_RDI) && op_is_reg(o1(d[4]), X86_REG_R8) &&
                mn(d[5], "mov") && op_is_reg(o0(d[5]), X86_REG_RSI) && op_is_reg(o1(d[5]), X86_REG_RDX) &&
                mn_starts(d[6], "je")) {
                out.set("RbxTransport.Stream.Append", f.begin, "structural-semantic");
            }
        }

        if (!out.has("RbxTransport.Stream.Destroy") && img.bytes[f.begin] == 0x40 &&
            img.bytes[f.begin + 1] == 0x53 && img.bytes[f.begin + 2] == 0x48 &&
            img.bytes[f.begin + 3] == 0x83 && img.bytes[f.begin + 4] == 0xEC &&
            img.bytes[f.begin + 5] == 0x20 && img.bytes[f.begin + 6] == 0x48 &&
            img.bytes[f.begin + 7] == 0x8B) {
            Dis d(cs, img, f.begin, 0x70, 18);
            if (d.ok(15) && mn(d[0], "push") && op_is_reg(o0(d[0]), X86_REG_RBX) &&
                mn(d[1], "sub") && o1(d[1]).type == X86_OP_IMM && o1(d[1]).imm == 0x20 &&
                mn(d[2], "mov") && op_is_reg(o0(d[2]), X86_REG_RBX) && op_is_reg(o1(d[2]), X86_REG_RCX) &&
                mn(d[3], "add") && op_is_reg(o0(d[3]), X86_REG_RCX) &&
                o1(d[3]).type == X86_OP_IMM && o1(d[3]).imm == 0x18 &&
                is_call_operand_imm(d[4]) &&
                mn(d[5], "mov") && op_is_reg(o0(d[5]), X86_REG_RCX) && mem_base(o1(d[5]), X86_REG_RBX, 0) &&
                mn(d[6], "test") && op_is_reg(o0(d[6]), X86_REG_RCX) && op_is_reg(o1(d[6]), X86_REG_RCX) &&
                mn_starts(d[7], "je") &&
                mn(d[8], "mov") && op_is_reg(o0(d[8]), X86_REG_RAX) && mem_base(o1(d[8]), X86_REG_RBX, 0x10) &&
                mn(d[9], "sub") && op_is_reg(o0(d[9]), X86_REG_RAX) && op_is_reg(o1(d[9]), X86_REG_RCX) &&
                mn(d[10], "cmp") && o1(d[10]).type == X86_OP_IMM && o1(d[10]).imm == 0x1000) {
                out.set("RbxTransport.Stream.Destroy", f.begin, "structural-semantic");
            }
        }
    }
}

void detect_taskscheduler_global(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* text = img.section(".text");
    if (!text) return;
    const u32 t0 = text->va;
    const u32 t1 = static_cast<u32>(std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
    const u32 tls = static_cast<u32>(out.value("Identity.GetTlsPointer", 0));
    struct Stat { int total = 0; std::map<u32, int> calls; };
    std::map<u32, Stat> stats;
    for (u32 p = t0; p + 12 <= t1; ++p) {
        if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x8B || img.bytes[p + 2] != 0x0D) continue;
        int32_t disp = 0;
        std::memcpy(&disp, img.bytes.data() + p + 3, 4);
        const int64_t g = static_cast<int64_t>(p) + 7 + disp;
        if (g < 0 || !sd_is_data(img, static_cast<u64>(g))) continue;
        // Find the next direct call after loading the global pointer.
        u32 call = 0;
        for (u32 q = p + 7; q + 5 <= std::min<u32>(t1, p + 32); ++q) {
            if (img.bytes[q] != 0xE8) continue;
            int32_t rel = 0;
            std::memcpy(&rel, img.bytes.data() + q + 1, 4);
            const int64_t ct = static_cast<int64_t>(q) + 5 + rel;
            if (sd_is_text(img, static_cast<u64>(ct))) { call = static_cast<u32>(ct); break; }
        }
        if (!call) continue;
        // Require a direct RIP-relative rdx string argument (job name / module name).
        bool rdx_string = false;
        for (u32 q = (p > t0 + 32 ? p - 32 : t0); q + 7 <= p; ++q) {
            if (img.bytes[q] != 0x48 || img.bytes[q + 1] != 0x8D || img.bytes[q + 2] != 0x15) continue;
            int32_t sd = 0;
            std::memcpy(&sd, img.bytes.data() + q + 3, 4);
            const int64_t st = static_cast<int64_t>(q) + 7 + sd;
            if (st < 0 || !sd_is_rdata(img, static_cast<u64>(st))) continue;
            const std::string s = read_cstr_rva(img, static_cast<u32>(st), 64);
            if (s.size() >= 3) { rdx_string = true; break; }
        }
        if (!rdx_string) continue;
        auto& st = stats[static_cast<u32>(g)];
        st.total++;
        st.calls[call]++;
    }
    u32 best = 0;
    int best_count = 0;
    for (const auto& [g, st] : stats) {
        if (st.total < 10) continue;
        u32 top_call = 0;
        int top_n = 0;
        for (const auto& [c, n] : st.calls) if (n > top_n) { top_call = c; top_n = n; }
        if (tls && top_call == tls) continue;
        if (top_call != 0 && st.total > best_count) {
            best = g;
            best_count = st.total;
        }
    }
    if (best) out.set("TaskScheduler.Pointer", best, "structural-callgraph");
}

// Finds the thread-safe static-init guard accessor that constructs the
// FakeDataModel singleton. The accessor loads the MSVC thread epoch from
// GS:[0x58], takes the address of a .data guard object, compares the epoch at
// guard-8 against the TLS epoch, and constructs the singleton on first use.
// The global DataModel pointer lives at guard+8.
void detect_fake_datamodel_guard(csh cs, const FlatImage& img, const FuncTable& ft,
                                 OffsetsResult& out) {
    const SectionInfo* data = img.section(".data");
    if (!data) return;
    const u32 d0 = data->va;
    const u32 d1 = static_cast<u32>(std::min<u64>(static_cast<u64>(data->va) + data->vsize,
                                                    img.bytes.size()));
    std::vector<u32> hits;
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (!sd_is_text(img, f.begin) || len < 0x60 || len > 0x200) continue;
        Dis d(cs, img, f.begin, std::min<u32>(len, 0x180), 40);
        if (!d.ok(10)) continue;
        const cs_insn* i0 = d[0];
        const cs_insn* i1 = d[1];
        const cs_insn* i2 = d[2];
        const cs_insn* i3 = d[3];
        const cs_insn* i4 = d[4];
        const cs_insn* i5 = d[5];
        const cs_insn* i6 = d[6];
        const cs_insn* i7 = d[7];
        const cs_insn* i8 = d[8];
        const cs_insn* i9 = d[9];
        if (!mov_rsp_save(i0, 8, X86_REG_RBX) || !is_push(i1) ||
            !op_is_reg(o0(i1), X86_REG_RDI))
            continue;
        if (!(mn(i2, "sub") && opc(i2) == 2 && op_is_reg(o0(i2), X86_REG_RSP) &&
              o1(i2).type == X86_OP_IMM && o1(i2).imm == 0x20))
            continue;
        if (!(mn(i3, "mov") && opc(i3) == 2 && o1(i3).type == X86_OP_MEM &&
              o1(i3).mem.segment == X86_REG_GS && o1(i3).mem.disp == 0x58))
            continue;
        if (!(mn(i4, "lea") && opc(i4) == 2 && op_is_reg(o0(i4), X86_REG_RBX) &&
              o1(i4).type == X86_OP_MEM && o1(i4).mem.base == X86_REG_RIP))
            continue;
        const int64_t guard = static_cast<int64_t>(i4->address) + i4->size + o1(i4).mem.disp;
        if (guard < d0 || guard + 8 >= d1 || (guard & 7) != 0) continue;
        if (!(mn(i5, "mov") && opc(i5) == 2 && op_is_reg(o0(i5), X86_REG_EDI) &&
              o1(i5).type == X86_OP_IMM && o1(i5).imm == 0x28))
            continue;
        if (!(mn(i6, "mov") && opc(i6) == 2 && op_is_reg(o0(i6), X86_REG_RCX) &&
              o1(i6).type == X86_OP_MEM && o1(i6).mem.base == X86_REG_RAX))
            continue;
        if (!(mn(i7, "mov") && opc(i7) == 2 && op_is_reg(o0(i7), X86_REG_EAX) &&
              o1(i7).type == X86_OP_MEM && o1(i7).mem.base == X86_REG_RDI &&
              o1(i7).mem.index == X86_REG_RCX))
            continue;
        if (!(mn(i8, "cmp") && opc(i8) == 2 && o0(i8).type == X86_OP_MEM &&
              o0(i8).mem.base == X86_REG_RIP && op_is_reg(o1(i8), X86_REG_EAX)))
            continue;
        const int64_t epoch = static_cast<int64_t>(i8->address) + i8->size + o0(i8).mem.disp;
        if (epoch != guard - 8) continue;
        if (!mn_starts(i9, "jle")) continue;
        hits.push_back(static_cast<u32>(guard));
    }
    std::sort(hits.begin(), hits.end());
    hits.erase(std::unique(hits.begin(), hits.end()), hits.end());
    if (hits.size() == 1) {
        out.set("Misc.FakeDatamodelPOINTER", static_cast<u64>(hits[0]) + 8,
                "structural-static-guard");
    }
}

u32 sd_find_string_rva(const FlatImage& img, const char* needle) {
    const size_t n = std::strlen(needle);
    if (!n) return 0;
    auto scan = [&](u64 lo, u64 hi) -> u32 {
        if (lo >= img.bytes.size()) return 0;
        hi = std::min<u64>(hi, img.bytes.size());
        for (u64 p = lo; p + n <= hi; ++p) {
            if (std::memcmp(img.bytes.data() + p, needle, n) == 0) return static_cast<u32>(p);
        }
        return 0;
    };
    if (const SectionInfo* r = img.section(".rdata")) {
        if (u32 rva = scan(r->va, static_cast<u64>(r->va) + r->vsize)) return rva;
    }
    return scan(0, img.bytes.size());
}

std::vector<u32> sd_functions_referencing_rva(const FlatImage& img, const FuncTable& ft, u32 target) {
    std::vector<u32> out;
    if (!target) return out;
    const SectionInfo* text = img.section(".text");
    if (!text) return out;
    const u32 lo = text->va;
    const u32 hi = static_cast<u32>(
        std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
    for (u32 p = lo; p + 7 <= hi; ++p) {
        const u8 b0 = img.bytes[p];
        if ((b0 != 0x48 && b0 != 0x4C) || img.bytes[p + 1] != 0x8D) continue;
        if ((img.bytes[p + 2] & 0xC7) != 0x05) continue;
        int32_t disp = 0;
        std::memcpy(&disp, img.bytes.data() + p + 3, 4);
        const int64_t t = static_cast<int64_t>(p) + 7 + disp;
        if (t != static_cast<int64_t>(target)) continue;
        const u32 fs = img.func_start(p);
        if (fs) out.push_back(fs);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void detect_executor_helpers(csh cs, const FlatImage& img, const FuncTable& ft, OffsetsResult& out) {
    auto push_reg = [&](const cs_insn* i, x86_reg r) {
        return mn(i, "push") && opc(i) == 1 && op_is_reg(o0(i), r);
    };
    auto mov_st = [&](const cs_insn* i, x86_reg base, int64_t disp, x86_reg src) {
        return mn(i, "mov") && opc(i) == 2 && o0(i).type == X86_OP_MEM &&
               o0(i).mem.base == base && o0(i).mem.disp == disp && op_is_reg(o1(i), src);
    };
    auto mov_ld = [&](const cs_insn* i, x86_reg dst, x86_reg base, int64_t disp) {
        return mn(i, "mov") && opc(i) == 2 && op_is_reg(o0(i), dst) &&
               o1(i).type == X86_OP_MEM && o1(i).mem.base == base && o1(i).mem.disp == disp;
    };
    auto mov_rr = [&](const cs_insn* i, x86_reg dst, x86_reg src) {
        return mn(i, "mov") && opc(i) == 2 && op_is_reg(o0(i), dst) && op_is_reg(o1(i), src);
    };
    auto sub_rsp = [&](const cs_insn* i, int64_t imm) {
        return mn(i, "sub") && opc(i) == 2 && op_is_reg(o0(i), X86_REG_RSP) &&
               o1(i).type == X86_OP_IMM && o1(i).imm == imm;
    };
    auto sub_rsp_any = [&](const cs_insn* i) {
        return mn(i, "sub") && opc(i) == 2 && op_is_reg(o0(i), X86_REG_RSP) &&
               o1(i).type == X86_OP_IMM;
    };
    auto lea_mem = [&](const cs_insn* i, x86_reg dst, x86_reg base, int64_t disp) {
        return mn(i, "lea") && opc(i) == 2 && op_is_reg(o0(i), dst) &&
               o1(i).type == X86_OP_MEM && o1(i).mem.base == base && o1(i).mem.disp == disp;
    };
    auto cookie = [&](const Dis& d, size_t at) {
        if (at + 2 >= d.n) return false;
        const cs_insn* m = d[at];
        const cs_insn* x = d[at + 1];
        if (!(mn(m, "mov") && opc(m) == 2 && op_is_reg(o0(m), X86_REG_RAX) &&
              o1(m).type == X86_OP_MEM && o1(m).mem.base == X86_REG_RIP))
            return false;
        return mn(x, "xor") && opc(x) == 2 && op_is_reg(o0(x), X86_REG_RAX) &&
               op_is_reg(o1(x), X86_REG_RSP);
    };
    auto set_from_string = [&](const char* key, const char* needle, const char* source) {
        if (out.has(key)) return;
        const u32 s = sd_find_string_rva(img, needle);
        if (!s) return;
        const auto fns = sd_functions_referencing_rva(img, ft, s);
        if (fns.size() == 1) out.set(key, fns[0], source);
    };

    // String-anchored engine helpers.
    set_from_string("FFlags.SetFFlag", "_IXPValue", "structural-string");
    set_from_string("Actor.synchronize", "task.synchronize() may only be called", "structural-string");
    set_from_string("Actor.desynchronize", "task.desynchronize() may only be called", "structural-string");
    set_from_string("Raknet.RecvFromLoop", "RakNet::RecvFromLoop", "structural-string");

    // RbxTransport::Client::Send / SendStream share the "Trying to send on a not
    // ready channel!" literal; the raw Send has a frame-pointer lea before the
    // stack allocation while SendStream uses rsp-relative locals only.
    if (!out.has("RbxTransport.Client.Send") || !out.has("RbxTransport.Client.SendStream")) {
        const u32 s = sd_find_string_rva(img, "Trying to send on a not ready channel!");
        if (s) {
            for (u32 fb : sd_functions_referencing_rva(img, ft, s)) {
                Dis d(cs, img, fb, 0x80, 20);
                if (!d.ok(12)) continue;
                if (!mov_st(d[0], X86_REG_RSP, 0x20, X86_REG_RBX) ||
                    !mov_st(d[1], X86_REG_RSP, 0x18, X86_REG_R8) ||
                    !push_reg(d[2], X86_REG_RBP) || !push_reg(d[3], X86_REG_RSI) ||
                    !push_reg(d[4], X86_REG_RDI) || !push_reg(d[5], X86_REG_R14) ||
                    !push_reg(d[6], X86_REG_R15))
                    continue;
                if (mn(d[7], "lea") && op_is_reg(o0(d[7]), X86_REG_RBP) &&
                    o1(d[7]).type == X86_OP_MEM && o1(d[7]).mem.base == X86_REG_RSP &&
                    o1(d[7]).mem.disp < 0) {
                    out.set("RbxTransport.Client.Send", fb, "structural-semantic");
                } else if (sub_rsp(d[7], 0x230)) {
                    out.set("RbxTransport.Client.SendStream", fb, "structural-semantic");
                }
            }
        }
    }

    for (const Fn& f : ft.fns) {
        if (!sd_is_text(img, f.begin) || f.begin + 24 > img.bytes.size()) continue;
        const u8* b = img.bytes.data() + f.begin;
        if (!out.has("RbxTransport.App.Send") && b[0] == 0x48 && b[1] == 0x89 &&
            b[2] == 0x5C && b[3] == 0x24) {
            Dis d(cs, img, f.begin, 0x80, 20);
            if (d.ok(13) && mov_st(d[0], X86_REG_RSP, 0x10, X86_REG_RBX) &&
                mov_st(d[1], X86_REG_RSP, 0x18, X86_REG_RBP) &&
                mov_st(d[2], X86_REG_RSP, 0x20, X86_REG_RSI) &&
                push_reg(d[3], X86_REG_RDI) && push_reg(d[4], X86_REG_R12) &&
                push_reg(d[5], X86_REG_R13) && push_reg(d[6], X86_REG_R14) &&
                push_reg(d[7], X86_REG_R15) && sub_rsp_any(d[8]) &&
                mov_rr(d[9], X86_REG_R13, X86_REG_R9) &&
                mov_rr(d[10], X86_REG_EBX, X86_REG_R8D) &&
                mov_rr(d[11], X86_REG_RSI, X86_REG_RDX)) {
                out.set("RbxTransport.App.Send", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Requested.QueueParallel") && b[0] == 0x4C && b[1] == 0x8B &&
            b[2] == 0xDC && b[3] == 0x49) {
            Dis d(cs, img, f.begin, 0x60, 14);
            if (d.ok(8) && mov_rr(d[0], X86_REG_R11, X86_REG_RSP) &&
                mov_st(d[1], X86_REG_R11, 8, X86_REG_RBX) &&
                mov_st(d[2], X86_REG_R11, 0x18, X86_REG_RBP) &&
                mov_st(d[3], X86_REG_R11, 0x10, X86_REG_RDX) &&
                push_reg(d[4], X86_REG_RSI) && push_reg(d[5], X86_REG_RDI) &&
                push_reg(d[6], X86_REG_R12) && push_reg(d[7], X86_REG_R14)) {
                out.set("Requested.QueueParallel", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Requested.CreateThreadRef") && b[0] == 0x48 && b[1] == 0x89 &&
            b[2] == 0x5C && b[3] == 0x24 && b[4] == 0x18) {
            Dis d(cs, img, f.begin, 0x80, 20);
            if (d.ok(12) && mov_st(d[0], X86_REG_RSP, 0x18, X86_REG_RBX) &&
                mov_st(d[1], X86_REG_RSP, 0x20, X86_REG_RSI) &&
                mov_st(d[2], X86_REG_RSP, 0x10, X86_REG_RDX) &&
                mov_st(d[3], X86_REG_RSP, 8, X86_REG_RCX) &&
                push_reg(d[4], X86_REG_RDI) && sub_rsp(d[5], 0x40) &&
                mov_rr(d[6], X86_REG_RBX, X86_REG_RCX) &&
                mn(d[7], "xor") && opc(d[7]) == 2 && op_is_reg(o0(d[7]), X86_REG_EDI) &&
                op_is_reg(o1(d[7]), X86_REG_EDI) &&
                mov_st(d[8], X86_REG_RCX, 8, X86_REG_EDI) &&
                mn(d[9], "lea") && op_is_reg(o0(d[9]), X86_REG_RAX) &&
                o1(d[9]).type == X86_OP_MEM && o1(d[9]).mem.base == X86_REG_RIP &&
                mov_st(d[10], X86_REG_RCX, 0, X86_REG_RAX)) {
                out.set("Requested.CreateThreadRef", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Requested.LockThreadRef") && b[0] == 0x48 && b[1] == 0x89 &&
            b[2] == 0x5C && b[3] == 0x24 && b[4] == 0x08) {
            Dis d(cs, img, f.begin, 0x80, 20);
            if (d.ok(10) && mov_st(d[0], X86_REG_RSP, 8, X86_REG_RBX) &&
                mov_st(d[1], X86_REG_RSP, 0x10, X86_REG_RSI) &&
                push_reg(d[2], X86_REG_RDI) && sub_rsp(d[3], 0x30) &&
                mov_rr(d[4], X86_REG_RSI, X86_REG_RDX) &&
                mov_rr(d[5], X86_REG_RBX, X86_REG_RCX) &&
                mn(d[6], "xorps") && mn(d[7], "movdqu") && opc(d[7]) == 2 &&
                o0(d[7]).type == X86_OP_MEM && o0(d[7]).mem.base == X86_REG_RSP &&
                o0(d[7]).mem.disp == 0x20 &&
                mov_ld(d[8], X86_REG_RDX, X86_REG_RCX, 0x18)) {
                out.set("Requested.LockThreadRef", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Requested.DestroyThreadRef") && b[0] == 0x40 && b[1] == 0x53 &&
            b[2] == 0x48 && b[3] == 0x83 && b[4] == 0xEC && b[5] == 0x20) {
            Dis d(cs, img, f.begin, 0x80, 20);
            if (d.ok(11) && push_reg(d[0], X86_REG_RBX) && sub_rsp(d[1], 0x20) &&
                mov_rr(d[2], X86_REG_RBX, X86_REG_RCX) &&
                mn(d[3], "lea") && op_is_reg(o0(d[3]), X86_REG_RAX) &&
                o1(d[3]).type == X86_OP_MEM && o1(d[3]).mem.base == X86_REG_RIP &&
                mov_st(d[4], X86_REG_RCX, 0, X86_REG_RAX) && mn(d[5], "call") &&
                o0(d[5]).type == X86_OP_IMM &&
                o0(d[5]).imm >= static_cast<int64_t>(f.begin) &&
                o0(d[5]).imm <= static_cast<int64_t>(f.begin) + 0x100 &&
                mov_ld(d[6], X86_REG_RCX, X86_REG_RBX, 0x18) &&
                mn(d[7], "test") && opc(d[7]) == 2 && op_is_reg(o0(d[7]), X86_REG_RCX) &&
                op_is_reg(o1(d[7]), X86_REG_RCX) && mn_starts(d[8], "je")) {
                out.set("Requested.DestroyThreadRef", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Raknet.ReceivePop") && b[0] == 0x40 && b[1] == 0x53 &&
            b[2] == 0x56 && b[3] == 0x48 && b[4] == 0x83 && b[5] == 0xEC && b[6] == 0x38) {
            Dis d(cs, img, f.begin, 0x70, 18);
            if (d.ok(10) && push_reg(d[0], X86_REG_RBX) && push_reg(d[1], X86_REG_RSI) &&
                sub_rsp(d[2], 0x38) && mov_st(d[3], X86_REG_RSP, 0x68, X86_REG_RDI) &&
                lea_mem(d[4], X86_REG_RSI, X86_REG_RCX, 0x820) &&
                mov_rr(d[5], X86_REG_RDI, X86_REG_RCX) &&
                mov_st(d[6], X86_REG_RSP, 0x30, X86_REG_R14) &&
                mn(d[7], "xor") && opc(d[7]) == 2 && op_is_reg(o0(d[7]), X86_REG_R14D) &&
                op_is_reg(o1(d[7]), X86_REG_R14D) &&
                mov_rr(d[8], X86_REG_RCX, X86_REG_RSI) &&
                mov_st(d[9], X86_REG_RDX, 0, X86_REG_R14)) {
                out.set("Raknet.ReceivePop", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Raknet.Receive") && b[0] == 0x48 && b[1] == 0x8B && b[2] == 0xC4 &&
            b[3] == 0x55) {
            Dis d(cs, img, f.begin, 0x60, 20);
            if (d.ok(15) && mov_rr(d[0], X86_REG_RAX, X86_REG_RSP) &&
                push_reg(d[1], X86_REG_RBP) && push_reg(d[2], X86_REG_RBX) &&
                push_reg(d[3], X86_REG_RSI) && push_reg(d[4], X86_REG_RDI) &&
                push_reg(d[5], X86_REG_R12) && push_reg(d[6], X86_REG_R13) &&
                push_reg(d[7], X86_REG_R14) && push_reg(d[8], X86_REG_R15) &&
                mn(d[9], "lea") && op_is_reg(o0(d[9]), X86_REG_RBP) &&
                o1(d[9]).type == X86_OP_MEM && o1(d[9]).mem.base == X86_REG_RAX &&
                o1(d[9]).mem.disp < 0 && sub_rsp_any(d[10]) &&
                o1(d[10]).type == X86_OP_IMM && o1(d[10]).imm > 0xd00 &&
                mn(d[11], "movaps") && o0(d[11]).type == X86_OP_MEM &&
                o0(d[11]).mem.base == X86_REG_RAX && o0(d[11]).mem.disp == -0x58 &&
                mn(d[12], "movaps") && o0(d[12]).type == X86_OP_MEM &&
                o0(d[12]).mem.base == X86_REG_RAX && o0(d[12]).mem.disp == -0x68 &&
                cookie(d, 13)) {
                const u32 cluster = static_cast<u32>(out.value("Raknet.ProcessNetworkPacket", 0));
                if (cluster) {
                    bool near_call = false;
                    const u32 body_hi = static_cast<u32>(std::min<u64>(
                        f.begin + 0x1000, img.bytes.size()));
                    for (u32 q = f.begin; q + 5 <= body_hi; ++q) {
                        if (img.bytes[q] != 0xE8) continue;
                        int32_t rel = 0;
                        std::memcpy(&rel, img.bytes.data() + q + 1, 4);
                        const int64_t t = static_cast<int64_t>(q) + 5 + rel;
                        if (t > static_cast<int64_t>(cluster) - 0x40000 &&
                            t < static_cast<int64_t>(cluster) + 0x40000) {
                            near_call = true;
                            break;
                        }
                    }
                    if (near_call) out.set("Raknet.Receive", f.begin, "structural-semantic");
                }
            }
        }
        if (!out.has("Raknet.ProcessNetworkPacket") && b[0] == 0x48 && b[1] == 0x89 &&
            b[2] == 0x5C && b[3] == 0x24 && b[4] == 0x20) {
            Dis d(cs, img, f.begin, 0x70, 18);
            if (d.ok(13) && mov_st(d[0], X86_REG_RSP, 0x20, X86_REG_RBX) &&
                mov_st(d[1], X86_REG_RSP, 0x18, X86_REG_R8) &&
                mov_st(d[2], X86_REG_RSP, 0x10, X86_REG_RDX) &&
                push_reg(d[3], X86_REG_RBP) && push_reg(d[4], X86_REG_RSI) &&
                push_reg(d[5], X86_REG_RDI) && push_reg(d[6], X86_REG_R12) &&
                push_reg(d[7], X86_REG_R13) && push_reg(d[8], X86_REG_R14) &&
                push_reg(d[9], X86_REG_R15) &&
                lea_mem(d[10], X86_REG_RBP, X86_REG_RSP, -0x80) &&
                sub_rsp(d[11], 0x180)) {
                out.set("Raknet.ProcessNetworkPacket", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Raknet.SerializePing") && b[0] == 0x48 && b[1] == 0x89 &&
            b[2] == 0x54 && b[3] == 0x24 && b[4] == 0x10) {
            Dis d(cs, img, f.begin, 0x80, 20);
            if (d.ok(14) && mov_st(d[0], X86_REG_RSP, 0x10, X86_REG_RDX) &&
                mov_st(d[1], X86_REG_RSP, 8, X86_REG_RCX) &&
                push_reg(d[2], X86_REG_RBP) && push_reg(d[3], X86_REG_RBX) &&
                push_reg(d[4], X86_REG_RSI) && push_reg(d[5], X86_REG_RDI) &&
                push_reg(d[6], X86_REG_R12) && push_reg(d[7], X86_REG_R13) &&
                push_reg(d[8], X86_REG_R14) && push_reg(d[9], X86_REG_R15) &&
                lea_mem(d[10], X86_REG_RBP, X86_REG_RSP, -0x1f) &&
                sub_rsp_any(d[11]) && mov_rr(d[12], X86_REG_RBX, X86_REG_RCX) &&
                mn(d[13], "mov") && op_is_reg(o0(d[13]), X86_REG_ECX) &&
                o1(d[13]).type == X86_OP_IMM) {
                out.set("Raknet.SerializePing", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Raknet.SendRaw") && b[0] == 0x40 && b[1] == 0x53 &&
            b[2] == 0x55 && b[3] == 0x57) {
            Dis d(cs, img, f.begin, 0x90, 22);
            if (d.ok(16) && push_reg(d[0], X86_REG_RBX) && push_reg(d[1], X86_REG_RBP) &&
                push_reg(d[2], X86_REG_RDI) && push_reg(d[3], X86_REG_R12) &&
                push_reg(d[4], X86_REG_R14) && push_reg(d[5], X86_REG_R15) &&
                sub_rsp(d[6], 0xB8) && cookie(d, 7) &&
                mov_st(d[9], X86_REG_RSP, 0xA0, X86_REG_RAX) &&
                mov_ld(d[10], X86_REG_R14, X86_REG_RSP, 0x120) &&
                mov_rr(d[11], X86_REG_R12D, X86_REG_R9D) &&
                mov_rr(d[12], X86_REG_EBP, X86_REG_R8D) &&
                mov_rr(d[13], X86_REG_R15, X86_REG_RDX) &&
                mov_rr(d[14], X86_REG_RBX, X86_REG_RCX) &&
                mn(d[15], "test") && opc(d[15]) == 2 &&
                op_is_reg(o0(d[15]), X86_REG_RDX) && op_is_reg(o1(d[15]), X86_REG_RDX)) {
                out.set("Raknet.SendRaw", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Raknet.SendStream") && b[0] == 0x40 && b[1] == 0x53 &&
            b[2] == 0x41 && b[3] == 0x54) {
            Dis d(cs, img, f.begin, 0x90, 22);
            if (d.ok(16) && push_reg(d[0], X86_REG_RBX) && push_reg(d[1], X86_REG_R12) &&
                push_reg(d[2], X86_REG_R13) && push_reg(d[3], X86_REG_R14) &&
                push_reg(d[4], X86_REG_R15) && sub_rsp(d[5], 0xC0) &&
                cookie(d, 6) && mov_st(d[8], X86_REG_RSP, 0xA0, X86_REG_RAX) &&
                mov_ld(d[9], X86_REG_RAX, X86_REG_RDX, 0) &&
                mov_rr(d[10], X86_REG_R14, X86_REG_RCX) &&
                mov_ld(d[11], X86_REG_RBX, X86_REG_RSP, 0x118) &&
                mov_rr(d[12], X86_REG_RCX, X86_REG_RDX) &&
                mov_rr(d[13], X86_REG_R13D, X86_REG_R9D) &&
                mov_st(d[14], X86_REG_RSP, 0x98, X86_REG_R8D) &&
                mov_rr(d[15], X86_REG_R15, X86_REG_RDX)) {
                out.set("Raknet.SendStream", f.begin, "structural-semantic");
            }
        }
        if (!out.has("Raknet.SendShared") && b[0] == 0x40 && b[1] == 0x53 &&
            b[2] == 0x56 && b[3] == 0x41) {
            Dis d(cs, img, f.begin, 0x90, 24);
            if (d.ok(18) && push_reg(d[0], X86_REG_RBX) && push_reg(d[1], X86_REG_RSI) &&
                push_reg(d[2], X86_REG_R12) && push_reg(d[3], X86_REG_R13) &&
                push_reg(d[4], X86_REG_R14) && push_reg(d[5], X86_REG_R15) &&
                sub_rsp(d[6], 0xB8) && cookie(d, 7) &&
                mov_st(d[9], X86_REG_RSP, 0xA0, X86_REG_RAX) &&
                mov_ld(d[10], X86_REG_RBX, X86_REG_RSP, 0x118) &&
                mov_rr(d[11], X86_REG_RSI, X86_REG_RCX) &&
                mov_ld(d[12], X86_REG_RCX, X86_REG_RDX, 0) &&
                mov_rr(d[13], X86_REG_R12D, X86_REG_R9D) &&
                mov_rr(d[14], X86_REG_R13D, X86_REG_R8D) &&
                mov_rr(d[15], X86_REG_R15, X86_REG_RDX) &&
                mov_ld(d[16], X86_REG_RAX, X86_REG_RCX, 0) &&
                mov_ld(d[17], X86_REG_RAX, X86_REG_RAX, 0x10)) {
                out.set("Raknet.SendShared", f.begin, "structural-semantic");
            }
        }
    }

    // "Net Peer Send" job constructor stores the peer shared-pointer pair at
    // [job + disp] / [job + disp + 8]. That leading displacement is JobToPeerOff.
    if (!out.has("Raknet.JobToPeerOff")) {
        const u32 s = sd_find_string_rva(img, "Net Peer Send");
        if (s) {
            for (u32 fb : sd_functions_referencing_rva(img, ft, s)) {
                Dis d(cs, img, fb, 0x240, 96);
                x86_reg peer_lo = X86_REG_INVALID;
                x86_reg peer_hi = X86_REG_INVALID;
                u32 peer_disp = 0;
                for (size_t i = 0; i < d.n; ++i) {
                    const cs_insn* ins = d[i];
                    if (!mn(ins, "mov") || opc(ins) != 2) continue;
                    if (o1(ins).type == X86_OP_MEM && o1(ins).mem.base == X86_REG_RSI &&
                        o0(ins).type == X86_OP_REG) {
                        if (o1(ins).mem.disp == 0) peer_lo = o0(ins).reg;
                        if (o1(ins).mem.disp == 8) peer_hi = o0(ins).reg;
                    }
                    if (o0(ins).type == X86_OP_MEM && o0(ins).mem.base == X86_REG_RDI &&
                        o1(ins).type == X86_OP_REG) {
                        const int64_t disp = o0(ins).mem.disp;
                        if (peer_disp && disp == static_cast<int64_t>(peer_disp) + 8 &&
                            o1(ins).reg == peer_hi) {
                            out.set("Raknet.JobToPeerOff", peer_disp, "structural-semantic");
                            break;
                        }
                        if (disp >= 0x100 && disp <= 0x1000 && o1(ins).reg == peer_lo) {
                            peer_disp = static_cast<u32>(disp);
                        }
                    }
                }
                if (out.has("Raknet.JobToPeerOff")) break;
            }
        }
    }

    // Network::Client dispatch in RakPeer: locate the network object via a large
    // stable peer member near the RakPeer receive code and dispatch through its
    // vtable. This yields PeerClientOff and the ClientRecvSlot.
    if (out.has("Raknet.ReceivePop") && !out.has("Raknet.PeerClientOff")) {
        const SectionInfo* text = img.section(".text");
        if (text) {
            const u32 lo = text->va;
            const u32 hi = static_cast<u32>(
                std::min<u64>(static_cast<u64>(text->va) + text->vsize, img.bytes.size()));
            const u32 ref = static_cast<u32>(out.value("Raknet.ReceivePop"));
            for (u32 p = lo; p + 17 <= hi; ++p) {
                if (img.bytes[p] != 0x48 || img.bytes[p + 1] != 0x8B ||
                    img.bytes[p + 2] != 0x8B)
                    continue;
                const int64_t diff = static_cast<int64_t>(p) - static_cast<int64_t>(ref);
                if (diff < -0x10000 || diff > 0x10000) continue;
                u32 member = 0;
                std::memcpy(&member, img.bytes.data() + p + 3, 4);
                if (member < 0x400 || member > 0x4000) continue;
                if (img.bytes[p + 7] != 0x48 || img.bytes[p + 8] != 0x8B ||
                    img.bytes[p + 9] != 0x01)
                    continue;
                if (img.bytes[p + 10] != 0x48 || img.bytes[p + 11] != 0x8B ||
                    img.bytes[p + 12] != 0xD7)
                    continue;
                if (img.bytes[p + 13] != 0x48 || img.bytes[p + 14] != 0x8B ||
                    img.bytes[p + 15] != 0x40)
                    continue;
                if (img.bytes[p + 16] >= 0x80) continue;
                out.set("Raknet.PeerClientOff", member, "pattern");
                out.set("Raknet.ClientRecvSlot", img.bytes[p + 16], "pattern");
                break;
            }
        }
    }
}

}  // namespace

void detect_structural_offsets(const FlatImage& img, OffsetsResult& out) {
    const SectionInfo* text = img.section(".text");
    if (!text) return;
    FuncTable ft;
    ft.build(img);
    Cs cs;
    if (!cs.h) return;

    u32 assert_fn = 0, error_fn = 0, print_fn = 0, loadstring_fn = 0;
    populate_from_tables(img, out, assert_fn, error_fn, print_fn, loadstring_fn);
    (void)print_fn;
    detect_luau_core(cs.h, img, ft, out, assert_fn, error_fn, loadstring_fn);
    detect_vm_traps(cs.h, img, ft, out);
    detect_capabilities(cs.h, img, ft, out);
    detect_fflag_and_cast(cs.h, img, ft, out);
    detect_fire_helpers(cs.h, img, ft, out);
    detect_signal_helpers(cs.h, img, ft, out);
    detect_lua_vtables_and_streams(cs.h, img, ft, out);
    detect_executor_helpers(cs.h, img, ft, out);
    detect_taskscheduler_global(img, out);
    detect_fake_datamodel_guard(cs.h, img, ft, out);

    set_alias(out, "Identity.GetCapabilities", "RobloxThread.GetCapabilities", "structural-alias");
    set_alias(out, "Identity.GetTlsPointer", "RobloxThread.GetTssSlot", "structural-alias");
}

void detect_structural_followups(const FlatImage& img, OffsetsResult& out) {
    if (out.has("Luau.lua_settop")) return;
    const u32 lua_nil = static_cast<u32>(out.value("Luau.LuaNil", 0));
    if (!lua_nil) return;
    FuncTable ft;
    ft.build(img);
    Cs cs;
    if (!cs.h) return;
    for (const Fn& f : ft.fns) {
        const u32 len = f.end - f.begin;
        if (len < 0x40 || len > 0x500) continue;
        if (!has_u32_le(img, f.begin, f.end, 0xFFFFD8EEu)) continue;
        if (!has_u32_le(img, f.begin, f.end, 0xFFFFD8F0u)) continue;
        Dis d(cs.h, img, f.begin, std::min<u32>(len, 0x400), 160);
        bool refs_nil = false;
        for (size_t i = 0; i < d.n; ++i) {
            const cs_insn* ins = &d.ins[i];
            if (!mn(ins, "lea") || opc(ins) < 2) continue;
            const auto& op = o1(ins);
            if (op.type != X86_OP_MEM || op.mem.base != X86_REG_RIP) continue;
            const int64_t t = static_cast<int64_t>(ins->address) + ins->size + op.mem.disp;
            if (t == static_cast<int64_t>(lua_nil)) { refs_nil = true; break; }
        }
        if (refs_nil) {
            out.set("Luau.lua_settop", f.begin, "structural-semantic");
            break;
        }
    }
}

}  // namespace rbx
