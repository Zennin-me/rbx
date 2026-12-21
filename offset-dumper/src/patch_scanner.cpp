#include "patch_scanner.hpp"

#include <capstone/capstone.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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

const SectionInfo* code_section(const FlatImage& img) {
    if (const auto* s = img.section(".byfron")) return s;
    if (const auto* s = img.section(".text")) return s;
    return nullptr;
}

std::vector<uint32_t> scan_code(const FlatImage& img, const std::string& hex, size_t max_hits = 16) {
    const auto* sec = code_section(img);
    if (!sec) return {};
    const Pattern pat = Pattern::parse(hex);
    return scan_section(img, sec, pat, max_hits);
}

bool in_section(const FlatImage& img, uint32_t rva, size_t len) {
    const auto* sec = code_section(img);
    if (!sec) return false;
    const uint64_t start = sec->va;
    const uint64_t end = start + sec->vsize;
    return rva >= start && static_cast<uint64_t>(rva) + len <= end &&
           static_cast<uint64_t>(rva) + len <= img.bytes.size();
}

uint32_t read_u32(const FlatImage& img, uint32_t rva) {
    uint32_t v = 0;
    if (img.in_image(rva, 4)) std::memcpy(&v, img.bytes.data() + rva, 4);
    return v;
}

// Verifies a branch is a rel32 jcc and computes its target RVA (for reporting).
bool rel32_jcc_target(const FlatImage& img, uint32_t branch_rva, uint32_t& target) {
    if (!in_section(img, branch_rva, 6)) return false;
    const uint8_t b0 = img.bytes[branch_rva];
    const uint8_t b1 = img.bytes[branch_rva + 1];
    if (b0 != 0x0F || (b1 != 0x84 && b1 != 0x85 && b1 != 0x83 && b1 != 0x82 &&
                       b1 != 0x86 && b1 != 0x87)) {
        return false;
    }
    const int32_t rel = static_cast<int32_t>(read_u32(img, branch_rva + 2));
    target = static_cast<uint32_t>(branch_rva + 6 + rel);
    return true;
}

std::string hex_bytes(const std::vector<uint8_t>& bytes, bool spaced = true) {
    std::ostringstream out;
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (spaced && i) out << ' ';
        out << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
            << static_cast<int>(bytes[i]);
    }
    return out.str();
}

std::string hex_u32(uint32_t v) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << v;
    return out.str();
}

void sort_group(PatchGroup& g) {
    std::sort(g.entries.begin(), g.entries.end(),
              [](const PatchEntry& a, const PatchEntry& b) { return a.rva < b.rva; });
}

// Checks for the integrity-check stack-slot compare instruction ending at or before `branch`.
// Recognizes (48|4C) (39|3B) modrm(mod=10, rm=101) disp32, i.e. cmp reg, [rbp+disp32]
// or cmp [rbp+disp32], reg. Returns true and the displacement when found.
bool find_stack_slot_compare(const FlatImage& img, uint32_t branch_rva, int max_back,
                             uint32_t& out_disp) {
    const auto* sec = code_section(img);
    if (!sec) return false;
    const uint32_t sec_begin = sec->va;
    for (int back = 7; back <= max_back; ++back) {
        if (branch_rva < sec_begin + static_cast<uint32_t>(back)) break;
        const uint32_t p = branch_rva - static_cast<uint32_t>(back);
        if (p + 7 > img.bytes.size()) continue;
        const uint8_t b0 = img.bytes[p];
        const uint8_t b1 = img.bytes[p + 1];
        const uint8_t b2 = img.bytes[p + 2];
        if ((b0 == 0x48 || b0 == 0x4C) && (b1 == 0x39 || b1 == 0x3B) && (b2 & 0xC7) == 0x85) {
            uint32_t disp = 0;
            std::memcpy(&disp, img.bytes.data() + p + 3, 4);
            if (p + 7 <= branch_rva) {
                out_disp = disp;
                return true;
            }
        }
    }
    return false;
}

struct TrapMatch {
    bool ok = false;
    std::string kind;
    std::string detail;
};

// Decodes the forward block skipped by a short conditional branch and recognizes the
// opaque stack/control-flow traps Hyperion inserts:
//   - push/pop reg (one stack-corruption instruction)
//   - add/sub rsp, imm8
//   - hlt / enter / popfq / pushfq / ud2 / int3
//   - ret imm16 (absurd stack cleanup on return; plain ret is intentionally not matched)
//   - long epilogue trap: mov r8-r15, 0; optional nop; lea ...; nop; add rsp,imm / push / pop
TrapMatch decode_short_trap(csh cs, const FlatImage& img, uint32_t branch_rva, int disp) {
    TrapMatch out;
    const uint32_t start = branch_rva + 2;
    const uint32_t end = start + static_cast<uint32_t>(disp);
    if (!in_section(img, start, static_cast<size_t>(disp))) return out;

    cs_insn* ins = nullptr;
    const size_t n = cs_disasm(cs, img.bytes.data() + start, static_cast<size_t>(disp),
                               start, 0, &ins);
    if (n == 0 || !ins) {
        if (ins) cs_free(ins, n);
        return out;
    }

    std::vector<std::string> mnemonics;
    std::vector<std::string> operands;
    uint32_t off = 0;
    bool valid = true;
    for (size_t i = 0; i < n; ++i) {
        if (ins[i].address != static_cast<uint64_t>(start) + off) {
            valid = false;
            break;
        }
        off += ins[i].size;
        mnemonics.emplace_back(ins[i].mnemonic);
        operands.emplace_back(ins[i].op_str);
        if (off >= static_cast<uint32_t>(disp)) break;
    }
    if (!valid || off != static_cast<uint32_t>(disp) || mnemonics.empty()) {
        cs_free(ins, n);
        return out;
    }

    const std::string& first_m = mnemonics.front();
    const std::string& first_o = operands.front();
    const std::string& last_m = mnemonics.back();
    const std::string& last_o = operands.back();

    if (mnemonics.size() == 1) {
        bool ok = false;
        if (first_m == "push" || first_m == "pop") {
            ok = true;
        } else if ((first_m == "add" || first_m == "sub") && first_o.rfind("rsp", 0) == 0) {
            ok = true;
        } else if (first_m == "enter" || first_m == "hlt" || first_m == "popfq" ||
                   first_m == "pushfq" || first_m == "ud2" || first_m == "int3") {
            ok = true;
        } else if (first_m == "ret" && !first_o.empty()) {
            // ret imm16: return with a nonsensical stack adjustment is a trap.
            ok = true;
        }
        if (ok) {
            out.ok = true;
            out.kind = first_m;
            out.detail = first_m + (first_o.empty() ? "" : " " + first_o);
        }
    } else {
        // Long epilogue trap: mov r8..r15, 0 (49 C7 C0..C7 00 00 00 00) ... stack trap.
        const bool zero_mov = img.bytes[start] == 0x49 && img.bytes[start + 1] == 0xC7 &&
                              img.bytes[start + 2] >= 0xC0 && img.bytes[start + 2] <= 0xC7 &&
                              img.bytes[start + 3] == 0 && img.bytes[start + 4] == 0 &&
                              img.bytes[start + 5] == 0 && img.bytes[start + 6] == 0;
        const bool final_stack =
            ((last_m == "add" || last_m == "sub") && last_o.rfind("rsp", 0) == 0) ||
            last_m == "push" || last_m == "pop";
        if (zero_mov && final_stack) {
            out.ok = true;
            out.kind = "long_epilogue";
            out.detail = "long epilogue trap (" + std::to_string(disp) + " bytes, " + last_m +
                         " " + last_o + ")";
        }
    }

    cs_free(ins, n);
    return out;
}

// Validates that the short conditional branch at `branch_rva` is a real instruction boundary
// whose flags were produced by a cmp/test. This filters out byte sequences that merely look
// like `74/75 xx push/pop` but are actually ModRM/SIB/displacement bytes of another instruction
// (for example `lea rax,[rip+...]` or `xor r14b,[r9+rax+imm8]`), as well as unreachable data.
bool has_cmp_test_predicate(csh cs, const FlatImage& img, uint32_t branch_rva) {
    const uint8_t* base = img.bytes.data();
    for (int back = 3; back <= 24; ++back) {
        if (branch_rva < static_cast<uint32_t>(back)) break;
        const uint32_t s = branch_rva - static_cast<uint32_t>(back);
        if (!in_section(img, s, static_cast<size_t>(back) + 1)) continue;

        cs_insn* ins = nullptr;
        const size_t n = cs_disasm(cs, base + s, static_cast<size_t>(back) + 1, s, 0, &ins);
        if (n == 0 || !ins) {
            if (ins) cs_free(ins, n);
            continue;
        }

        uint32_t off = 0;
        int last_flag_idx = -1;
        bool bad = false;
        for (size_t i = 0; i < n; ++i) {
            if (ins[i].address != static_cast<uint64_t>(s) + off) {
                bad = true;
                break;
            }
            const uint32_t next = off + ins[i].size;
            if (ins[i].detail && ins[i].detail->x86.eflags != 0) {
                last_flag_idx = static_cast<int>(i);
            }
            if (next > static_cast<uint32_t>(back)) {
                // The instruction would overlap/consume the branch byte: not a boundary.
                bad = true;
                break;
            }
            off = next;
            if (off == static_cast<uint32_t>(back)) break;
        }

        bool ok = false;
        if (!bad && off == static_cast<uint32_t>(back) && last_flag_idx >= 0) {
            const char* m = ins[last_flag_idx].mnemonic;
            if (std::strcmp(m, "cmp") == 0 || std::strcmp(m, "test") == 0) ok = true;
        }
        cs_free(ins, n);
        if (ok) return true;
    }
    return false;
}

}  // namespace

PatchScanResult scan_hyperion_patches(const FlatImage& dll, const std::string& version) {
    PatchScanResult result;
    result.version = version;
    const auto* sec = code_section(dll);
    if (!sec) return result;

    // ------------------------------------------------------------------
    // 1. Control Flow Guard bypass.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Control Flow Guard", {}};
        const auto hits = scan_code(dll, "49 BB FF FF FF FF FF 7F 00 00 4C 39 D8 77", 8);
        for (uint32_t hit : hits) {
            g.entries.push_back({hit, {0xFF, 0xE0, 0xC3}, "",
                                 "CFG bitmap check prologue -> jmp rax; ret"});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 2. Remap Check: add r13,[rbp+a]; cmp r13,[rbp+b]; jae target
    //    -> NOP + E9 rel32 (force the branch, preserving its target).
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Remap Check", {}};
        const auto hits = scan_code(dll, "4C 03 AD ?? ?? ?? ?? 4C 3B AD ?? ?? ?? ?? 0F 83", 8);
        for (uint32_t hit : hits) {
            const uint32_t branch = hit + 14;
            uint32_t target = 0;
            if (!rel32_jcc_target(dll, branch, target)) continue;
            g.entries.push_back({branch, {0x90, 0xE9}, "",
                                 "remap check jae -> forced branch to " + hex_u32(target)});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 3. NtCreateThreadEx syscall sites (external check paths + direct stub).
    //    Patch `syscall` (0F 05) -> xor eax,eax (STATUS_SUCCESS).
    // ------------------------------------------------------------------
    {
        PatchGroup g{"NtCreateThreadEx for External Checks", {}};
        std::set<uint32_t> seen;
        auto add_syscall = [&](uint32_t syscall_rva, const char* detail) {
            if (!in_section(dll, syscall_rva, 2)) return;
            if (dll.bytes[syscall_rva] != 0x0F || dll.bytes[syscall_rva + 1] != 0x05) return;
            if (!seen.insert(syscall_rva).second) return;
            g.entries.push_back({syscall_rva, {0x31, 0xC0}, "", detail});
        };

        // Variant A: lea r10,[rbp+slot]; xor r8d,r8d; syscall; test eax,eax; jns ...
        for (uint32_t hit : scan_code(dll,
                "4C 8D 95 ?? ?? ?? ?? 45 31 C0 0F 05 85 C0 0F 89", 8)) {
            add_syscall(hit + 10, "NtCreateThreadEx syscall (external check, jns status path)");
        }
        // Variant B: xor r8d,r8d; lea r10,[rbp+slot]; syscall; mov edi,eax; test eax,eax; js ...
        for (uint32_t hit : scan_code(dll,
                "45 31 C0 4C 8D 95 ?? ?? ?? ?? 0F 05 89 ?? 85 C0 0F 88", 8)) {
            add_syscall(hit + 10, "NtCreateThreadEx syscall (external check, js status path)");
        }
        // Variant C: mov eax,[rcx+disp]; lea r8,[rsp+0x30]; syscall; mov r10,rdi; lea rcx,...
        for (uint32_t hit : scan_code(dll,
                "8B 81 ?? ?? ?? ?? 4C 8D 44 24 30 0F 05 49 89 FA 48 8D 0D", 8)) {
            add_syscall(hit + 11, "NtCreateThreadEx syscall (direct stub path)");
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 4. LoadLibrary interceptor: stub to ret.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"LoadLibrary", {}};
        const auto hits = scan_code(
            dll,
            "55 57 56 41 55 53 41 56 41 57 41 54 48 81 EC B8 04 00 00 48 8D AC 24 80 00 00 00 "
            "66 44 0F 7F 95 20 04 00 00",
            8);
        for (uint32_t hit : hits) {
            g.entries.push_back({hit, {0xC3}, "",
                                 "module load interceptor prologue -> ret"});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 5. Signature check: mov r9d,1; call rax -> mov r8b,1; nops.
    //    The following test r8b,r8b consumes the forced success value.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Signature Check", {}};
        const auto hits = scan_code(dll, "BA 01 00 00 00 41 B9 01 00 00 00 FF D0", 8);
        for (uint32_t hit : hits) {
            const uint32_t patch_rva = hit + 5;  // start of `mov r9d, 1; call rax`
            if (!in_section(dll, patch_rva, 8)) continue;
            g.entries.push_back({patch_rva,
                                 {0x41, 0xB0, 0x01, 0x90, 0x90, 0x90, 0x90, 0x90}, "",
                                 "signature check bypass: mov r8b,1; nop x5"});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 6. NtCreateSection block: xor r13d,r13d; test eax,0x100; je target.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"NtCreateSection Block", {}};
        const auto hits = scan_code(dll, "45 31 ED A9 00 01 00 00 0F 84", 8);
        for (uint32_t hit : hits) {
            const uint32_t branch = hit + 8;
            uint32_t target = 0;
            if (!rel32_jcc_target(dll, branch, target)) continue;
            g.entries.push_back({branch, {0x90, 0xE9}, "",
                                 "NtCreateSection/SEC_IMAGE check je -> forced branch to " +
                                     hex_u32(target)});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 7. Whitelist check: test rax,rax; mov r10,[rbp+slot]; je target.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Whitelist Check", {}};
        const auto hits = scan_code(dll, "48 85 C0 4C 8B 95 ?? ?? ?? ?? 0F 84", 8);
        for (uint32_t hit : hits) {
            const uint32_t branch = hit + 10;
            uint32_t target = 0;
            if (!rel32_jcc_target(dll, branch, target)) continue;
            g.entries.push_back({branch, {0x90, 0xE9}, "",
                                 "whitelist/page-permission check je -> forced branch to " +
                                     hex_u32(target)});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 8. Console check: cmp [rax+0x10],0; movsx r8,r11w; setne [rcx+r8]
    //    Force ZF=1 with `cmp cl,cl` so the console-present flag is false.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Console Check", {}};
        const auto hits = scan_code(dll, "48 83 78 10 00 4D 0F BF C3 42 0F 95 04 01", 8);
        for (uint32_t hit : hits) {
            g.entries.push_back({hit, {0x38, 0xC9, 0x90, 0x90, 0x90}, "",
                                 "console check cmp [rax+0x10],0 -> cmp cl,cl; nop x3"});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 9. Yara caller: SIMD argument setup followed by call rdx -> nop x2.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Yara Caller", {}};
        const auto hits = scan_code(
            dll,
            "66 49 0F 6E E8 66 0F 70 E5 44 66 0F D4 25 ?? ?? ?? ?? FF D2",
            8);
        for (uint32_t hit : hits) {
            const uint32_t call_rva = hit + 18;
            if (!in_section(dll, call_rva, 2) || dll.bytes[call_rva] != 0xFF ||
                dll.bytes[call_rva + 1] != 0xD2) {
                continue;
            }
            g.entries.push_back({call_rva, {0x90, 0x90}, "",
                                 "Yara caller call rdx -> nop x2"});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 10. Process scan: add r8,r13; xor eax,eax; call r10; clear TF.
    //     Patch call r10 -> nop x3.
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Process Scan", {}};
        const auto hits = scan_code(
            dll,
            "4D 01 E8 31 C0 41 FF D2 9C 48 81 24 24 FF FE FF FF 9D",
            8);
        for (uint32_t hit : hits) {
            const uint32_t call_rva = hit + 5;
            if (!in_section(dll, call_rva, 3) || dll.bytes[call_rva] != 0x41 ||
                dll.bytes[call_rva + 1] != 0xFF || dll.bytes[call_rva + 2] != 0xD2) {
                continue;
            }
            g.entries.push_back({call_rva, {0x90, 0x90, 0x90}, "",
                                 "process scan call r10 -> nop x3"});
        }
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 11. Trampolines/integrity slot guards.
    //     - AC31CA-style: cmp rbx,[rbp+slot]; je +4; add rsp,0x10.
    //       Force the short branch with EB so the stack-corruption trap is skipped.
    //     - BB5DD4-style: cmp rdx,[rbp+slot]; movdqa; mov; je rel32.
    //       Force the rel32 branch with NOP;JMP (NOP+E9 preserving rel32 target).
    // ------------------------------------------------------------------
    std::set<uint32_t> trampoline_branches;
    {
        PatchGroup g{"Trampolines Integrity Check", {}};
        const auto hits = scan_code(dll, "48 3B 9D ?? ?? ?? ?? 74 04 48 83 C4 10", 8);
        for (uint32_t hit : hits) {
            const uint32_t branch = hit + 7;
            if (!in_section(dll, branch, 2) || dll.bytes[branch] != 0x74 ||
                dll.bytes[branch + 1] != 0x04) {
                continue;
            }
            trampoline_branches.insert(branch);
            g.entries.push_back({branch, {0xEB}, "",
                                 "trampoline integrity stack-corruption guard -> jmp +4"});
        }
        const auto slot_je = scan_code(
            dll,
            "48 3B 95 ?? ?? ?? ?? 66 0F 6F AD ?? ?? ?? ?? 4C 8B AD ?? ?? ?? ?? 0F 84",
            8);
        for (uint32_t hit : slot_je) {
            const uint32_t branch = hit + 22;
            uint32_t target = 0;
            if (!rel32_jcc_target(dll, branch, target)) continue;
            trampoline_branches.insert(branch);
            g.entries.push_back({branch, {0x90, 0xE9}, "",
                                 "integrity-slot guard je -> forced branch to " + hex_u32(target)});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 12. Integrity checks: cmp [rbp+slot], reg; jne rel32 -> nop x6.
    //     The dominant slot is identified by the slot that also guards the
    //     stack-corruption branches (0x870 in this build).
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Integrity Checks", {}};
        struct Cand {
            uint32_t branch;
            uint32_t disp;
            int kind;  // 0 = jne rel32 (nop x6), 1 = je +4 stack trap
        };
        std::vector<Cand> cands;
        std::map<uint32_t, int> freq;
        std::map<uint32_t, int> stack_freq;

        if (sec) {
            const auto jne_hits = scan_section(dll, sec, Pattern::parse("0F 85"), 1000000);
            for (uint32_t hit : jne_hits) {
                uint32_t disp = 0;
                if (find_stack_slot_compare(dll, hit, 28, disp)) {
                    cands.push_back({hit, disp, 0});
                    freq[disp]++;
                }
            }
            for (const char* pat_str : {"74 04 48 83 EC 10", "74 04 48 83 C4 10"}) {
                const auto hits = scan_section(dll, sec, Pattern::parse(pat_str), 64);
                for (uint32_t hit : hits) {
                    uint32_t disp = 0;
                    if (find_stack_slot_compare(dll, hit, 28, disp)) {
                        cands.push_back({hit, disp, 1});
                        freq[disp]++;
                        stack_freq[disp]++;
                    }
                }
            }
        }

        uint32_t best_disp = 0;
        int best_count = 0;
        for (const auto& [disp, count] : stack_freq) {
            if (count > best_count) {
                best_count = count;
                best_disp = disp;
            }
        }
        if (best_disp == 0) {
            for (const auto& [disp, count] : freq) {
                if (count > best_count) {
                    best_count = count;
                    best_disp = disp;
                }
            }
        }

        if (std::getenv("RBX_PATCH_DEBUG")) {
            std::fprintf(stderr, "[debug] integrity candidate slots:\n");
            for (const auto& [disp, count] : freq)
                std::fprintf(stderr, "  slot=0x%X count=%d stack=%d\n", disp, count,
                             stack_freq.count(disp) ? stack_freq.at(disp) : 0);
        }

        if (best_disp != 0) {
            const int nop_count = freq.count(best_disp) ? freq[best_disp] : 0;
            if (nop_count >= 4) {
                for (const auto& c : cands) {
                    if (c.disp != best_disp || c.kind != 0) continue;
                    g.entries.push_back({c.branch, {0x90, 0x90, 0x90, 0x90, 0x90, 0x90}, "",
                                         "stack-slot integrity check (slot=" +
                                             hex_u32(best_disp) + ") -> nop x6"});
                }
            }
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // ------------------------------------------------------------------
    // 13. Static checks: short conditional branches guarding opaque
    //     stack/control-flow corruption traps. Patch the branch byte to EB
    //     (unconditional jump over the trap).
    // ------------------------------------------------------------------
    {
        PatchGroup g{"Static Checks", {}};
        csh cs = 0;
        if (cs_open(CS_ARCH_X86, CS_MODE_64, &cs) == CS_ERR_OK) {
            cs_option(cs, CS_OPT_DETAIL, CS_OPT_ON);
            const uint32_t begin = sec->va;
            const uint32_t end = sec->va + sec->vsize;
            for (uint32_t rva = begin; rva + 2 <= end; ++rva) {
                const uint8_t op = dll.bytes[rva];
                if (op != 0x74 && op != 0x75) continue;  // je / jne rel8
                const int8_t sd = static_cast<int8_t>(dll.bytes[rva + 1]);
                if (sd < 1) continue;
                const int disp = sd;
                if (rva + 2 + static_cast<uint32_t>(disp) > end) continue;

                TrapMatch trap = decode_short_trap(cs, dll, rva, disp);
                if (!trap.ok) continue;
                if (!has_cmp_test_predicate(cs, dll, rva)) continue;
                if (trampoline_branches.count(rva)) continue;  // emitted in group 11

                g.entries.push_back({rva, {0xEB}, "",
                                     "static trap guard (skip " + trap.detail + ")"});
            }
            cs_close(&cs);
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    if (std::getenv("RBX_PATCH_DEBUG")) {
        std::fprintf(stderr, "[debug] patch groups:\n");
        for (const auto& g : result.groups) {
            std::fprintf(stderr, "  %-38s %zu\n", g.name.c_str(), g.entries.size());
            for (const auto& e : g.entries) {
                std::fprintf(stderr, "    %08X  [%s]  %s\n", e.rva,
                             hex_bytes(e.bytes).c_str(), e.detail.c_str());
            }
        }
    }

    return result;
}

bool write_patches_header(const std::string& path, const PatchScanResult& result) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    out << "#pragma once\n\n";
    out << "#include <Windows.h>\n";
    out << "#include <cstdint>\n";
    out << "#include <vector>\n\n\n";
    out << "// build " << result.version << "\n\n";
    out << "struct PatchInformation {\n";
    out << "    uintptr_t rva;\n";
    out << "    std::vector<uint8_t> patch;\n";
    out << "};\n\n\n";
    out << "inline PatchInformation Patches[] = {\n";

    for (size_t gi = 0; gi < result.groups.size(); ++gi) {
        const auto& g = result.groups[gi];
        if (gi != 0) out << "\n";
        out << "    // " << g.name << "\n";
        if (g.entries.empty()) {
            out << "    // NOT DETECTED\n";
            continue;
        }
        for (const auto& e : g.entries) {
            std::ostringstream rva;
            rva << "0x" << std::uppercase << std::hex << e.rva;
            out << "    { " << rva.str() << ", { ";
            for (size_t i = 0; i < e.bytes.size(); ++i) {
                if (i) out << ", ";
                std::ostringstream b;
                b << "0x" << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                  << static_cast<int>(e.bytes[i]);
                out << b.str();
            }
            out << " } },";
            if (!e.inline_comment.empty()) out << "   // " << e.inline_comment;
            out << "\n";
        }
    }
    out << "};\n";
    return static_cast<bool>(out);
}

bool write_patches_report(const std::string& path, const PatchScanResult& result,
                          const std::string& dll_path) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    out << "Hyperion Patch Scan Report\n";
    out << "Version: " << result.version << "\n";
    if (!dll_path.empty()) out << "DLL: " << dll_path << "\n";
    out << "Total: " << result.total_entries() << " patch sites across "
        << result.groups.size() << " groups\n";

    for (const auto& g : result.groups) {
        out << "\n[" << g.name << "] " << g.entries.size() << " site(s)\n";
        if (g.entries.empty()) {
            out << "  NOT DETECTED\n";
            continue;
        }
        for (const auto& e : g.entries) {
            out << "  RVA " << hex_u32(e.rva) << "  patch: " << hex_bytes(e.bytes);
            if (!e.detail.empty()) out << "  -- " << e.detail;
            out << "\n";
        }
    }
    return static_cast<bool>(out);
}

}  // namespace rbx
