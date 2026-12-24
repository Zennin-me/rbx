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

bool is_rex(uint8_t b) { return b >= 0x40 && b <= 0x4F; }
bool is_rex_w(uint8_t b) { return b >= 0x48 && b <= 0x4F; }

bool jcc_rel32_op(const FlatImage& img, uint32_t rva) {
    return in_section(img, rva, 6) && img.bytes[rva] == 0x0F &&
           (img.bytes[rva + 1] & 0xF0) == 0x80;
}

bool jcc_short_op(const FlatImage& img, uint32_t rva) {
    return in_section(img, rva, 2) && img.bytes[rva] >= 0x70 && img.bytes[rva] <= 0x7F;
}

bool rel32_jcc_target(const FlatImage& img, uint32_t branch_rva, uint32_t& target) {
    if (!jcc_rel32_op(img, branch_rva)) return false;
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
    g.entries.erase(std::unique(g.entries.begin(), g.entries.end(),
                                [](const PatchEntry& a, const PatchEntry& b) {
                                    return a.rva == b.rva;
                                }),
                    g.entries.end());
}

class OneIns {
public:
    cs_insn* ins = nullptr;
    size_t n = 0;
    OneIns(csh cs, const FlatImage& img, uint32_t rva, size_t max_bytes = 15) {
        if (rva >= img.bytes.size()) return;
        const size_t avail = std::min(max_bytes, img.bytes.size() - rva);
        if (!avail) return;
        n = cs_disasm(cs, img.bytes.data() + rva, avail, rva, 1, &ins);
        if (n != 1 || !ins) {
            if (ins) cs_free(ins, n);
            ins = nullptr;
            n = 0;
        }
    }
    ~OneIns() {
        if (ins) cs_free(ins, n);
    }
    OneIns(const OneIns&) = delete;
    OneIns& operator=(const OneIns&) = delete;
    bool ok() const { return ins != nullptr; }
    const cs_insn* operator->() const { return ins; }
    uint32_t size() const { return ins ? ins->size : 0; }
};

class Seq {
public:
    cs_insn* ins = nullptr;
    size_t n = 0;
    Seq(csh cs, const FlatImage& img, uint32_t rva, size_t max_bytes, size_t max_insns = 0) {
        if (rva >= img.bytes.size()) return;
        const size_t avail = std::min(max_bytes, img.bytes.size() - rva);
        if (!avail) return;
        n = cs_disasm(cs, img.bytes.data() + rva, avail, rva, max_insns, &ins);
        if (!ins) n = 0;
    }
    ~Seq() {
        if (ins) cs_free(ins, n);
    }
    Seq(const Seq&) = delete;
    Seq& operator=(const Seq&) = delete;
    const cs_insn* operator[](size_t i) const { return &ins[i]; }
};

bool mn(const cs_insn* i, const char* m) { return std::strcmp(i->mnemonic, m) == 0; }

const cs_x86_op& op0(const cs_insn* i) { return i->detail->x86.operands[0]; }
const cs_x86_op& op1(const cs_insn* i) { return i->detail->x86.operands[1]; }
int opc(const cs_insn* i) { return i->detail ? static_cast<int>(i->detail->x86.op_count) : 0; }

bool has_tf_clear(const FlatImage& img, uint32_t begin, uint32_t end) {
    static const uint8_t pat[10] = {0x9C, 0x48, 0x81, 0x24, 0x24,
                                    0xFF, 0xFE, 0xFF, 0xFF, 0x9D};
    end = static_cast<uint32_t>(std::min<uint64_t>(end, img.bytes.size()));
    if (end < begin + sizeof(pat)) return false;
    for (uint32_t p = begin; p + sizeof(pat) <= end; ++p) {
        if (std::memcmp(img.bytes.data() + p, pat, sizeof(pat)) == 0) return true;
    }
    return false;
}

bool find_direct_jmp_to(const FlatImage& img, uint32_t begin, uint32_t end,
                        uint32_t target) {
    end = static_cast<uint32_t>(std::min<uint64_t>(end, img.bytes.size()));
    if (end < begin + 5) return false;
    for (uint32_t p = begin; p + 5 <= end; ++p) {
        if (img.bytes[p] != 0xE9) continue;
        const int32_t rel = static_cast<int32_t>(read_u32(img, p + 1));
        if (static_cast<uint32_t>(p + 5 + rel) == target) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Instruction-semantic detectors
// ---------------------------------------------------------------------------

std::vector<uint32_t> find_cfg_guards(csh cs, const FlatImage& img) {
    std::vector<uint32_t> out;
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo; r + 16 <= hi; ++r) {
        // REX.W + B8+rd movabs reg, imm64.
        if ((img.bytes[r] & 0xF8) != 0x48 || (img.bytes[r + 1] & 0xF8) != 0xB8) continue;
        OneIns i0(cs, img, r);
        if (!i0.ok() || !mn(i0.ins, "movabs") || opc(i0.ins) < 2) continue;
        if (op1(i0.ins).type != X86_OP_IMM ||
            static_cast<uint64_t>(op1(i0.ins).imm) != 0x7FFFFFFFFFFFULL) continue;
        const uint32_t r1 = r + i0.size();
        OneIns i1(cs, img, r1);
        if (!i1.ok() || !mn(i1.ins, "cmp") || opc(i1.ins) != 2) continue;
        if (op0(i1.ins).type != X86_OP_REG || op1(i1.ins).type != X86_OP_REG) continue;
        const uint32_t r2 = r1 + i1.size();
        OneIns i2(cs, img, r2);
        if (!i2.ok() || i2->id != X86_INS_JA) continue;
        // Validate the bitmap probe that follows: shr ..., 0xf and an indirect
        // jmp through the checked register.
        bool has_shr = false, has_jmp_rax = false;
        const uint32_t scan_hi = std::min(hi, r + 0x80);
        Seq q(cs, img, r2 + i2.size(), scan_hi - (r2 + i2.size()), 28);
        for (size_t k = 0; k < q.n; ++k) {
            const cs_insn* in = q[k];
            if (mn(in, "shr") && opc(in) == 2 && op1(in).type == X86_OP_IMM &&
                op1(in).imm == 0xF)
                has_shr = true;
            if (mn(in, "jmp") && opc(in) == 1 && op0(in).type == X86_OP_REG &&
                op0(in).reg == X86_REG_RAX)
                has_jmp_rax = true;
        }
        if (has_shr && has_jmp_rax) out.push_back(r);
    }
    return out;
}

std::vector<std::pair<uint32_t, uint32_t>> find_remap_checks(csh cs, const FlatImage& img,
                                                              uint32_t fn_lo, uint32_t fn_hi) {
    std::vector<std::pair<uint32_t, uint32_t>> out;  // (branch, target)
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo; r + 16 <= hi; ++r) {
        if (!is_rex_w(img.bytes[r]) || img.bytes[r + 1] != 0x03) continue;
        if ((img.bytes[r + 2] & 0xC7) != 0x85) continue;
        OneIns add(cs, img, r);
        if (!add.ok() || !mn(add.ins, "add") || opc(add.ins) != 2) continue;
        if (op0(add.ins).type != X86_OP_REG || op1(add.ins).type != X86_OP_MEM ||
            op1(add.ins).mem.base != X86_REG_RBP)
            continue;
        const x86_reg reg = op0(add.ins).reg;
        Seq seq(cs, img, r + add.size(), std::min<uint32_t>(0x40, hi - (r + add.size())), 10);
        for (size_t k = 0; k + 1 < seq.n; ++k) {
            const cs_insn* cmp = seq[k];
            if (!mn(cmp, "cmp") || opc(cmp) != 2) continue;
            bool same = false, rbp_mem = false;
            for (int o = 0; o < 2; ++o) {
                const auto& op = cmp->detail->x86.operands[o];
                if (op.type == X86_OP_REG && op.reg == reg) same = true;
                if (op.type == X86_OP_MEM && op.mem.base == X86_REG_RBP) rbp_mem = true;
            }
            if (!same || !rbp_mem) continue;
            const uint32_t br = static_cast<uint32_t>(cmp->address + cmp->size);
            uint32_t target = 0;
            if (!rel32_jcc_target(img, br, target)) continue;
            OneIns jb(cs, img, br);
            if (!jb.ok() || !(jb->id == X86_INS_JAE || jb->id == X86_INS_JB)) continue;
            if (!in_section(img, target, 1)) continue;
            if (fn_lo && (br < fn_lo || br >= fn_hi)) continue;
            out.push_back({br, target});
            break;
        }
    }
    return out;
}

std::vector<uint32_t> find_external_syscalls(csh cs, const FlatImage& img) {
    std::vector<uint32_t> out;
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo; r + 16 <= hi; ++r) {
        if (img.bytes[r] != 0x0F || img.bytes[r + 1] != 0x05) continue;
        OneIns sys(cs, img, r);
        if (!sys.ok() || !mn(sys.ins, "syscall")) continue;
        const uint32_t after = r + sys.size();
        OneIns test(cs, img, after);
        if (!test.ok() || !mn(test.ins, "test") || opc(test.ins) != 2) continue;
        if (op0(test.ins).type != X86_OP_REG || op1(test.ins).type != X86_OP_REG ||
            op0(test.ins).reg != X86_REG_EAX || op1(test.ins).reg != X86_REG_EAX)
            continue;
        const uint32_t br = after + test.size();
        OneIns jcc(cs, img, br);
        if (!jcc.ok() || !(jcc->id == X86_INS_JS || jcc->id == X86_INS_JNS)) continue;
        uint32_t target = 0;
        if (!rel32_jcc_target(img, br, target) || !in_section(img, target, 1)) continue;
        // NtCreateThreadEx setup: xor r8d,r8d; mov r9,[rbp+disp];
        // lea r10,[rbp+disp] immediately before syscall. The variant that
        // computes r9 with lea instead of loading it is a different check.
        int xor_pos = -1, mov_r9_pos = -1, lea_r10_pos = -1;
        const uint32_t w0 = r > lo + 80 ? r - 80 : lo;
        for (uint32_t q = w0; q + 3 <= r; ++q) {
            if (img.bytes[q] == 0x45 && img.bytes[q + 1] == 0x31 &&
                img.bytes[q + 2] == 0xC0) {
                xor_pos = static_cast<int>(q);
                mov_r9_pos = -1;
                lea_r10_pos = -1;
            }
            if (xor_pos >= 0 && img.bytes[q] == 0x4C && img.bytes[q + 1] == 0x8B &&
                img.bytes[q + 2] == 0x8D)
                mov_r9_pos = static_cast<int>(q);
            if (xor_pos >= 0 && img.bytes[q] == 0x4C && img.bytes[q + 1] == 0x8D &&
                img.bytes[q + 2] == 0x95)
                lea_r10_pos = static_cast<int>(q);
        }
        if (xor_pos >= 0 && mov_r9_pos > xor_pos && lea_r10_pos > mov_r9_pos)
            out.push_back(r);
    }
    return out;
}

uint32_t find_dll_interceptor(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    uint32_t found = 0;
    for (const auto& f : img.functions) {
        if (f.BeginAddress < lo || f.BeginAddress >= hi) continue;
        uint32_t p = f.BeginAddress;
        int pushes = 0;
        x86_reg push_regs[8]{};
        while (pushes < 12) {
            OneIns pi(cs, img, p);
            if (!pi.ok() || !mn(pi.ins, "push") || opc(pi.ins) < 1 ||
                op0(pi.ins).type != X86_OP_REG)
                break;
            if (pushes < 8) push_regs[pushes] = op0(pi.ins).reg;
            p += pi.size();
            ++pushes;
        }
        if (pushes != 8) continue;
        // The module-load interceptor preserves frame pointer and first argument
        // register first; this distinguishes it from the other VM entry frames.
        if (push_regs[0] != X86_REG_RBP || push_regs[1] != X86_REG_RDI) continue;
        OneIns sub(cs, img, p);
        if (!sub.ok() || !mn(sub.ins, "sub") || opc(sub.ins) != 2) continue;
        if (op0(sub.ins).type != X86_OP_REG || op0(sub.ins).reg != X86_REG_RSP ||
            op1(sub.ins).type != X86_OP_IMM || op1(sub.ins).imm < 0x400)
            continue;
        p += sub.size();
        OneIns lea(cs, img, p);
        if (!lea.ok() || !mn(lea.ins, "lea") || opc(lea.ins) != 2) continue;
        if (op0(lea.ins).type != X86_OP_REG || op0(lea.ins).reg != X86_REG_RBP ||
            op1(lea.ins).type != X86_OP_MEM || op1(lea.ins).mem.base != X86_REG_RSP ||
            op1(lea.ins).mem.disp <= 0)
            continue;
        p += lea.size();
        int xmm_saves = 0;
        bool first_save_movaps = false;
        bool saw_first_save = false;
        Seq q(cs, img, p, std::min<uint32_t>(0x100, hi - p), 24);
        for (size_t k = 0; k < q.n; ++k) {
            const cs_insn* in = q[k];
            if ((mn(in, "movaps") || mn(in, "movdqa") || mn(in, "movapd")) &&
                opc(in) == 2 && op0(in).type == X86_OP_MEM &&
                op0(in).mem.base == X86_REG_RBP) {
                if (!saw_first_save) {
                    first_save_movaps = mn(in, "movaps");
                    saw_first_save = true;
                }
                ++xmm_saves;
            }
        }
        if (xmm_saves >= 4 && first_save_movaps) {
            found = f.BeginAddress;
            break;
        }
    }
    return found;
}

std::vector<uint32_t> find_nt_section_blocks(csh cs, const FlatImage& img) {
    std::vector<uint32_t> out;
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo; r + 16 <= hi; ++r) {
        const int rex = is_rex(img.bytes[r]) ? 1 : 0;
        if (img.bytes[r + rex] != 0xF7) continue;
        const uint8_t m = img.bytes[r + rex + 1];
        if ((m & 0xF8) != 0xC0) continue;  // test r/m32, imm32 (/0)
        const uint32_t imm = read_u32(img, r + rex + 2);
        if (imm != 0x01000000u) continue;
        OneIns test(cs, img, r);
        if (!test.ok() || !mn(test.ins, "test") || opc(test.ins) != 2 ||
            op1(test.ins).type != X86_OP_IMM || op1(test.ins).imm != 0x01000000)
            continue;
        const uint32_t br = r + test.size();
        OneIns jcc(cs, img, br);
        if (!jcc.ok() || jcc->id != X86_INS_JE) continue;
        uint32_t target = 0;
        if (!rel32_jcc_target(img, br, target) || !in_section(img, target, 1)) continue;
        out.push_back(br);
    }
    return out;
}

std::vector<uint32_t> find_whitelist_branches(csh cs, const FlatImage& img) {
    std::vector<uint32_t> out;
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo + 8; r + 4 <= hi; ++r) {
        if (img.bytes[r] != 0x48 || img.bytes[r + 1] != 0x31 || img.bytes[r + 2] != 0xE4)
            continue;
        const uint32_t p = r - 8;
        if (p < lo) continue;
        // Validate the stack-pivot probe loop:
        //   push rbp; push rax; mov r10,rsp; xor rbp,rsp; xor rsp,rsp;
        //   mov rsp,[r8]; add r8,8; cmp r9,r8; jne loop
        Seq q(cs, img, p, std::min<uint32_t>(0x60, hi - p), 14);
        if (q.n < 10) continue;
        if (!mn(q[0], "push") || !mn(q[1], "push") || !mn(q[2], "mov") ||
            !mn(q[3], "xor") || !mn(q[4], "xor") || !mn(q[5], "mov") ||
            !mn(q[6], "add") || !mn(q[7], "cmp") || q[8]->id != X86_INS_JNE)
            continue;
        const uint32_t loop_back = static_cast<uint32_t>(q[8]->detail->x86.operands[0].imm);
        if (loop_back != static_cast<uint32_t>(q[5]->address)) continue;
        uint32_t pos = static_cast<uint32_t>(q[8]->address + q[8]->size);
        // Keep decoding the short tail after the probe; reject if it does not
        // quickly reach a test reg,reg followed by a long forward je.
        Seq tail(cs, img, pos, std::min<uint32_t>(0x120, hi - pos), 40);
        bool last_was_self_test = false;
        for (size_t k = 0; k < tail.n; ++k) {
            const cs_insn* in = tail[k];
            if (mn(in, "test") && opc(in) == 2 && op0(in).type == X86_OP_REG &&
                op1(in).type == X86_OP_REG && op0(in).reg == op1(in).reg) {
                last_was_self_test = true;
                continue;
            }
            if (in->id == X86_INS_JE && last_was_self_test) {
                uint32_t target = 0;
                if (!rel32_jcc_target(img, static_cast<uint32_t>(in->address), target)) continue;
                if (!in_section(img, target, 1)) continue;
                const int64_t delta = static_cast<int64_t>(target) - static_cast<int64_t>(in->address);
                if (delta > 0x2000 && delta < 0x20000) out.push_back(static_cast<uint32_t>(in->address));
                break;
            }
            if (in->detail && in->detail->x86.eflags != 0) last_was_self_test = false;
        }
    }
    return out;
}

std::vector<uint32_t> find_console_checks(const FlatImage& img, const SectionInfo* sec) {
    std::vector<uint32_t> out;
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo; r + 8 <= hi; ++r) {
        if (!is_rex_w(img.bytes[r])) continue;
        if (img.bytes[r + 1] != 0x83) continue;
        const uint8_t m = img.bytes[r + 2];
        if ((m & 0xF8) != 0x78) continue;  // cmp r/m64, imm8 (/7)
        if ((m & 7) == 4) continue;        // SIB form
        if (img.bytes[r + 3] != 0x10 || img.bytes[r + 4] != 0x00) continue;
        bool found_setne = false;
        for (uint32_t k = 5; k < 28 && r + k + 2 < hi; ++k) {
            if (img.bytes[r + k] == 0x0F && img.bytes[r + k + 1] == 0x95) {
                const uint8_t sm = img.bytes[r + k + 2];
                if ((sm & 0xC0) != 0xC0) found_setne = true;
                break;
            }
        }
        if (found_setne) out.push_back(r);
    }
    return out;
}

uint32_t find_yara_caller(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (const auto& f : img.functions) {
        if (f.BeginAddress < lo || f.BeginAddress >= hi) continue;
        uint32_t p = f.BeginAddress;
        int pushes = 0;
        while (pushes < 12) {
            OneIns pi(cs, img, p);
            if (!pi.ok() || !mn(pi.ins, "push") || opc(pi.ins) < 1 ||
                op0(pi.ins).type != X86_OP_REG)
                break;
            p += pi.size();
            ++pushes;
        }
        if (pushes != 8) continue;
        OneIns sub(cs, img, p);
        if (!sub.ok() || !mn(sub.ins, "sub") || opc(sub.ins) != 2 ||
            op0(sub.ins).type != X86_OP_REG || op0(sub.ins).reg != X86_REG_RSP ||
            op1(sub.ins).type != X86_OP_IMM || op1(sub.ins).imm != 0x108)
            continue;
        p += sub.size();
        OneIns lea(cs, img, p);
        if (!lea.ok() || !mn(lea.ins, "lea") || opc(lea.ins) != 2 ||
            op0(lea.ins).type != X86_OP_REG || op0(lea.ins).reg != X86_REG_RBP ||
            op1(lea.ins).type != X86_OP_MEM || op1(lea.ins).mem.base != X86_REG_RSP ||
            op1(lea.ins).mem.disp != 0x80)
            continue;
        p += lea.size();
        bool xmm_save = false;
        Seq q(cs, img, p, std::min<uint32_t>(0x60, hi - p), 12);
        for (size_t k = 0; k < q.n; ++k) {
            const cs_insn* in = q[k];
            if ((mn(in, "movdqa") || mn(in, "movaps") || mn(in, "movups")) &&
                opc(in) == 2 && op0(in).type == X86_OP_MEM &&
                op0(in).mem.base == X86_REG_RBP) {
                xmm_save = true;
                break;
            }
        }
        if (!xmm_save) continue;
        const uint32_t fe = std::min<uint32_t>(f.EndAddress, hi);
        // Find the indirect call through the saved YARA function slot [rbp-neg].
        for (uint32_t c = f.BeginAddress; c + 3 < fe; ++c) {
            if (img.bytes[c] != 0xFF) continue;
            OneIns call(cs, img, c);
            if (!call.ok() || !mn(call.ins, "call") || opc(call.ins) != 1) continue;
            if (op0(call.ins).type != X86_OP_MEM || op0(call.ins).mem.base != X86_REG_RBP ||
                op0(call.ins).mem.disp >= 0)
                continue;
            // SIMD argument setup with paddq-like instructions precedes the call.
            bool simd = false;
            const uint32_t w0 = c > f.BeginAddress + 0x80 ? c - 0x80 : f.BeginAddress;
            for (uint32_t t = w0; t + 2 < c; ++t) {
                if (img.bytes[t] == 0x0F &&
                    (img.bytes[t + 1] == 0xD4 || img.bytes[t + 1] == 0xF4 ||
                     img.bytes[t + 1] == 0x73)) {
                    simd = true;
                    break;
                }
            }
            if (simd) return c;
        }
        break;
    }
    return 0;
}

uint32_t find_process_scan(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo; r + 16 <= hi; ++r) {
        if (img.bytes[r] != 0x45 || img.bytes[r + 1] != 0x31 || img.bytes[r + 2] != 0xC9)
            continue;
        OneIns xr(cs, img, r);
        if (!xr.ok() || !mn(xr.ins, "xor") || opc(xr.ins) != 2) continue;
        if (op0(xr.ins).type != X86_OP_REG || op1(xr.ins).type != X86_OP_REG ||
            op0(xr.ins).reg != X86_REG_R9D || op1(xr.ins).reg != X86_REG_R9D)
            continue;
        const uint32_t call_rva = r + xr.size();
        OneIns call(cs, img, call_rva);
        if (!call.ok() || !mn(call.ins, "call") || opc(call.ins) != 1 ||
            op0(call.ins).type != X86_OP_REG)
            continue;
        const uint32_t next = call_rva + call.size();
        OneIns store(cs, img, next);
        if (!store.ok() || !mn(store.ins, "mov") || opc(store.ins) != 2) continue;
        if (op0(store.ins).type != X86_OP_MEM || op0(store.ins).mem.base != X86_REG_RBP ||
            op1(store.ins).type != X86_OP_IMM)
            continue;
        const uint32_t tf0 = next + store.size();
        const uint32_t tf1 = std::min<uint32_t>(tf0 + 0x60, hi);
        if (has_tf_clear(img, tf0, tf1)) return call_rva;
    }
    return 0;
}

uint32_t find_block_encrypt(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t p = lo; p + 20 <= hi; ++p) {
        const int rex = is_rex(img.bytes[p]) ? 1 : 0;
        if (img.bytes[p + rex] != 0xF6) continue;
        const uint8_t m = img.bytes[p + rex + 1];
        if ((m & 0xF8) != 0xC0) continue;  // test r/m8, imm8
        if (img.bytes[p + rex + 2] != 2) continue;
        OneIns test(cs, img, p);
        if (!test.ok() || !mn(test.ins, "test") || opc(test.ins) != 2) continue;
        const uint32_t br = p + test.size();
        OneIns jcc(cs, img, br);
        if (!jcc.ok() || jcc->id != X86_INS_JE) continue;
        uint32_t target = 0;
        if (!rel32_jcc_target(img, br, target) || target >= br) continue;
        if (!in_section(img, target, 1)) continue;
        // Preceded by the opaque stack-slot write/read pair:
        //   mov dword ptr [rbp+disp], imm32 ; mov eax, dword ptr [rbp+disp]
        if (p < lo + 16) continue;
        const uint8_t* b = img.bytes.data();
        if (b[p - 16] != 0xC7 || b[p - 15] != 0x85 || b[p - 6] != 0x8B ||
            b[p - 5] != 0x85)
            continue;
        if (read_u32(img, p - 14) != read_u32(img, p - 4)) continue;
        return br;
    }
    return 0;
}

uint32_t find_nop4_site(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t p = lo; p + 20 <= hi; ++p) {
        if (img.bytes[p] != 0x3D) continue;  // cmp eax, imm32
        OneIns cmp(cs, img, p);
        if (!cmp.ok() || !mn(cmp.ins, "cmp") || opc(cmp.ins) != 2 ||
            cmp.size() != 5 || op0(cmp.ins).type != X86_OP_REG ||
            op0(cmp.ins).reg != X86_REG_EAX || op1(cmp.ins).type != X86_OP_IMM)
            continue;
        const uint32_t br = p + cmp.size();
        OneIns jb(cs, img, br);
        if (!jb.ok() || !mn(jb.ins, "jb") || opc(jb.ins) != 1 ||
            op0(jb.ins).type != X86_OP_IMM)
            continue;
        const uint32_t target = static_cast<uint32_t>(jb.ins->detail->x86.operands[0].imm);
        if (target != br + 5 || target >= hi) continue;
        OneIns add(cs, img, target);
        if (!add.ok() || !mn(add.ins, "add") || opc(add.ins) != 2 ||
            add.size() != 4 || op0(add.ins).type != X86_OP_REG ||
            op0(add.ins).reg != X86_REG_RSP || op1(add.ins).type != X86_OP_IMM)
            continue;
        return target;
    }
    return 0;
}

uint32_t find_trampoline_guard(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo + 12; r + 4 <= hi; ++r) {
        if (img.bytes[r] != 0x74 || img.bytes[r + 1] != 2) continue;  // je +2
        OneIns trap(cs, img, r + 2);
        if (!trap.ok() || !mn(trap.ins, "push") || opc(trap.ins) != 1 ||
            trap.size() != 2 || op0(trap.ins).type != X86_OP_REG ||
            op0(trap.ins).reg != X86_REG_R14)
            continue;
        // Preceded by cmp reg, qword ptr [rbp+disp].
        bool found_cmp = false;
        for (int back = 3; back <= 10; ++back) {
            if (r < lo + static_cast<uint32_t>(back)) break;
            const uint32_t s = r - static_cast<uint32_t>(back);
            OneIns c(cs, img, s);
            if (!c.ok() || s + c.size() != r || !mn(c.ins, "cmp") || opc(c.ins) != 2)
                continue;
            bool mem_rbp = (op0(c.ins).type == X86_OP_MEM &&
                            op0(c.ins).mem.base == X86_REG_RBP) ||
                           (op1(c.ins).type == X86_OP_MEM &&
                            op1(c.ins).mem.base == X86_REG_RBP);
            if (mem_rbp) {
                found_cmp = true;
                break;
            }
        }
        if (found_cmp) return r;
    }
    return 0;
}

struct DllSigSites {
    uint32_t call = 0;
    uint32_t branch = 0;
};

DllSigSites find_dll_sig_check(csh cs, const FlatImage& img) {
    DllSigSites out;
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo + 8; r + 12 <= hi; ++r) {
        if (img.bytes[r] != 0xFF || img.bytes[r + 1] != 0xD0) continue;  // call rax
        if (img.bytes[r + 2] != 0x45 || img.bytes[r + 3] != 0x84 ||
            img.bytes[r + 4] != 0xD2)
            continue;  // test r10b,r10b
        if (img.bytes[r + 5] != 0x0F || img.bytes[r + 6] != 0x84) continue;
        // Immediate call index before the call: mov r9d, imm32.
        if (img.bytes[r - 6] != 0x41 || img.bytes[r - 5] != 0xB9) continue;
        OneIns call(cs, img, r);
        if (!call.ok() || !mn(call.ins, "call") || opc(call.ins) != 1 ||
            op0(call.ins).type != X86_OP_REG || call.size() != 2)
            continue;
        OneIns test(cs, img, r + 2);
        if (!test.ok() || !mn(test.ins, "test") || opc(test.ins) != 2) continue;
        uint32_t target = 0;
        if (!rel32_jcc_target(img, r + 5, target) || !in_section(img, target, 1)) continue;
        if (!out.call || r < out.call) {
            out.call = r;
            out.branch = r + 5;
        }
    }
    return out;
}

uint32_t find_dll_check_new(csh cs, const FlatImage& img) {
    const auto* sec = code_section(img);
    if (!sec) return 0;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    for (uint32_t r = lo + 24; r + 24 <= hi; ++r) {
        if (img.bytes[r] != 0xFF || img.bytes[r + 1] != 0xD1) continue;  // call rcx
        if (img.bytes[r + 2] != 0x45 || img.bytes[r + 3] != 0x84 ||
            img.bytes[r + 4] != 0xC9)
            continue;  // test r9b,r9b
        OneIns call(cs, img, r);
        if (!call.ok() || !mn(call.ins, "call") || opc(call.ins) != 1 ||
            op0(call.ins).type != X86_OP_REG || call.size() != 2)
            continue;
        OneIns test(cs, img, r + 2);
        if (!test.ok() || !mn(test.ins, "test") || opc(test.ins) != 2) continue;
        // Must be preceded by init r10d,1 / r9d,1 before the call.
        bool mov_r10 = false, mov_r9 = false;
        for (uint32_t q = r > lo + 24 ? r - 24 : lo; q + 5 <= r; ++q) {
            if (img.bytes[q] == 0x41 && img.bytes[q + 1] == 0xBA &&
                read_u32(img, q + 2) == 1)
                mov_r10 = true;
            if (img.bytes[q] == 0x41 && img.bytes[q + 1] == 0xB9 &&
                read_u32(img, q + 2) == 1)
                mov_r9 = true;
        }
        if (!mov_r10 || !mov_r9) continue;
        const uint32_t after = r + 5;
        Seq seq(cs, img, after, std::min<uint32_t>(0x30, hi - after), 8);
        bool movdqa = false;
        bool jne_ok = false;
        for (size_t k = 0; k < seq.n; ++k) {
            const cs_insn* in = seq[k];
            if (mn(in, "movdqa")) movdqa = true;
            if (in->id == X86_INS_JNE && movdqa) {
                uint32_t target = 0;
                if (rel32_jcc_target(img, static_cast<uint32_t>(in->address), target) &&
                    in_section(img, target, 1))
                    jne_ok = true;
                break;
            }
        }
        if (movdqa && jne_ok) return r;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Integrity / opaque predicate guards
// ---------------------------------------------------------------------------

bool is_trap_insn(const cs_insn* in) {
    const std::string m = in->mnemonic;
    const std::string o = in->op_str;
    if (m == "push" || m == "pop" || m == "hlt" || m == "int3" || m == "enter" ||
        m == "popfq" || m == "pushfq" || m == "ud2" || m == "iret" || m == "iretd" ||
        m == "iretq")
        return true;
    if (m == "ret" && !o.empty()) return true;
    if ((m == "add" || m == "sub") && o.rfind("rsp", 0) == 0) return true;
    return false;
}

std::vector<uint32_t> find_slot7_stores(csh cs, const FlatImage& img, uint32_t lo, uint32_t hi) {
    std::vector<uint32_t> out;
    for (uint32_t p = lo; p + 8 <= hi; ++p) {
        const int rex = is_rex(img.bytes[p]) ? 1 : 0;
        if (img.bytes[p + rex] != 0x88) continue;
        const uint8_t m = img.bytes[p + rex + 1];
        if ((m & 0xC7) != 0x85) continue;
        if (read_u32(img, p + rex + 2) != 0x3A7) continue;
        OneIns st(cs, img, p);
        if (!st.ok() || !mn(st.ins, "mov") || opc(st.ins) != 2) continue;
        if (op0(st.ins).type != X86_OP_MEM || op0(st.ins).mem.base != X86_REG_RBP ||
            op0(st.ins).mem.disp != 0x3A7)
            continue;
        out.push_back(p);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool has_store_before(const std::vector<uint32_t>& stores, uint32_t lo, uint32_t r) {
    auto it = std::lower_bound(stores.begin(), stores.end(), lo);
    return it != stores.end() && *it < r;
}

std::vector<PatchEntry> find_integrity_branches(csh cs, const FlatImage& img) {
    std::vector<PatchEntry> out;
    const auto* sec = code_section(img);
    if (!sec) return out;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size()));
    const auto stores = find_slot7_stores(cs, img, lo, hi);
    for (uint32_t r = lo; r + 6 <= hi; ++r) {
        if (!jcc_rel32_op(img, r)) continue;
        if (!(img.bytes[r + 1] == 0x84 || img.bytes[r + 1] == 0x85)) continue;
        uint32_t target = 0;
        if (!rel32_jcc_target(img, r, target) || !in_section(img, target, 1)) continue;
        const uint32_t fall = r + 6;
        const uint32_t win_hi = std::min<uint32_t>(target + 0x100, hi);
        const uint32_t wlo = r > lo + 64 ? r - 64 : lo;
        // Ten stack-slot guards: a byte store to [rbp+slot+7] precedes the
        // compare, and the taken target is an out-of-line thunk that clears TF
        // and jumps back to the fallthrough instruction.
        if (has_store_before(stores, wlo, r) && has_tf_clear(img, target, win_hi) &&
            find_direct_jmp_to(img, target, win_hi, fall)) {
            out.push_back({r, {0x90, 0x90, 0x90, 0x90, 0x90, 0x90}, "",
                           "integrity guard jne -> out-of-line TF-clear thunk -> nop x6"});
            continue;
        }
        // Special stack-frame reload thunk: sub rsp,imm; mov rdx,[rdi];
        // mov rbx,[rdi+8]; jmp fallthrough.
        if (img.bytes[r + 1] == 0x84 && target + 16 <= hi &&
            img.bytes[target] == 0x48 && img.bytes[target + 1] == 0x83 &&
            img.bytes[target + 2] == 0xEC) {
            OneIns s0(cs, img, target);
            if (s0.ok() && mn(s0.ins, "sub") && opc(s0.ins) == 2 &&
                op0(s0.ins).type == X86_OP_REG && op0(s0.ins).reg == X86_REG_RSP &&
                op1(s0.ins).type == X86_OP_IMM) {
                Seq t(cs, img, target + s0.size(), std::min<uint32_t>(0x40, hi - (target + s0.size())), 8);
                int mem_loads = 0;
                bool back = false;
                for (size_t k = 0; k < t.n; ++k) {
                    const cs_insn* in = t[k];
                    if (mn(in, "mov") && opc(in) == 2 && op0(in).type == X86_OP_REG &&
                        op1(in).type == X86_OP_MEM && op1(in).mem.base == X86_REG_RDI)
                        ++mem_loads;
                    if (in->id == X86_INS_JMP && opc(in) == 1 &&
                        op0(in).type == X86_OP_IMM) {
                        if (static_cast<uint32_t>(op0(in).imm) == fall) back = true;
                        break;
                    }
                }
                if (mem_loads >= 2 && back) {
                    out.push_back({r, {0x90, 0x90, 0x90, 0x90, 0x90, 0x90}, "",
                                   "integrity guard je -> out-of-line reload thunk -> nop x6"});
                }
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Short-branch guard detectors
// ---------------------------------------------------------------------------

// Decode the forward block skipped by a short conditional branch. A guard is
// recognized when the skipped block is a single stack/control trap or a long
// epilogue trap ending in a stack adjustment.
bool decode_short_trap(csh cs, const FlatImage& img, uint32_t branch_rva, int disp) {
    const uint32_t start = branch_rva + 2;
    if (!in_section(img, start, static_cast<size_t>(disp))) return false;
    Seq q(cs, img, start, static_cast<size_t>(disp), 0);
    if (q.n == 0) return false;
    uint32_t off = 0;
    for (size_t i = 0; i < q.n; ++i) {
        if (q[i]->address != static_cast<uint64_t>(start) + off) return false;
        off += q[i]->size;
        if (off >= static_cast<uint32_t>(disp)) break;
    }
    if (off != static_cast<uint32_t>(disp)) return false;
    if (q.n == 1) return is_trap_insn(q[0]);
    if (q.n > 1) {
        const cs_insn* last = q[q.n - 1];
        const bool zero_mov = img.bytes[start] == 0x49 && img.bytes[start + 1] == 0xC7 &&
                              img.bytes[start + 2] >= 0xC0 && img.bytes[start + 2] <= 0xC7 &&
                              img.bytes[start + 3] == 0 && img.bytes[start + 4] == 0 &&
                              img.bytes[start + 5] == 0 && img.bytes[start + 6] == 0;
        const std::string lm = last->mnemonic;
        const std::string lo = last->op_str;
        const bool final_stack =
            ((lm == "add" || lm == "sub") && lo.rfind("rsp", 0) == 0) || lm == "push" ||
            lm == "pop";
        if (zero_mov && final_stack) return true;
    }
    return false;
}

// Verifies the last flag-writing instruction before a branch is cmp/test.
bool has_cmp_test_predicate(csh cs, const FlatImage& img, uint32_t branch_rva) {
    const auto* sec = code_section(img);
    if (!sec) return false;
    const uint32_t sec_begin = sec->va;
    for (int back = 3; back <= 40; ++back) {
        if (branch_rva < sec_begin + static_cast<uint32_t>(back)) break;
        const uint32_t s = branch_rva - static_cast<uint32_t>(back);
        if (!in_section(img, s, static_cast<size_t>(back) + 1)) continue;
        Seq seq(cs, img, s, static_cast<size_t>(back) + 1, 32);
        if (seq.n == 0) continue;
        uint32_t off = 0;
        int last_flag_idx = -1;
        bool bad = false;
        for (size_t i = 0; i < seq.n; ++i) {
            if (seq[i]->address != static_cast<uint64_t>(s) + off) {
                bad = true;
                break;
            }
            const uint32_t next = off + seq[i]->size;
            if (seq[i]->detail && seq[i]->detail->x86.eflags != 0)
                last_flag_idx = static_cast<int>(i);
            if (next > static_cast<uint32_t>(back)) {
                bad = true;
                break;
            }
            off = next;
            if (off == static_cast<uint32_t>(back)) break;
        }
        if (!bad && off == static_cast<uint32_t>(back) && last_flag_idx >= 0) {
            const char* m = seq[last_flag_idx]->mnemonic;
            if (std::strcmp(m, "cmp") == 0 || std::strcmp(m, "test") == 0) return true;
        }
    }
    return false;
}

std::vector<PatchEntry> find_o400_guards(csh cs, const FlatImage& img, uint32_t lo,
                                         uint32_t hi) {
    std::vector<PatchEntry> out;
    std::set<uint32_t> seen;
    for (uint32_t imm = lo + 5; imm + 4 <= hi; ++imm) {
        if (read_u32(img, imm) != 0x400) continue;
        const uint32_t start_lim = imm > lo + 10 ? imm - 10 : lo;
        uint32_t test_rva = 0;
        for (uint32_t s = imm; s-- > start_lim;) {
            const uint8_t op = img.bytes[s];
            if (op != 0xF7 && op != 0xA9) continue;
            OneIns test(cs, img, s);
            if (!test.ok() || !mn(test.ins, "test") || opc(test.ins) != 2) continue;
            if (op1(test.ins).type != X86_OP_IMM || op1(test.ins).imm != 0x400) continue;
            if (static_cast<uint32_t>(test.ins->address + test.ins->size) != imm + 4) continue;
            test_rva = s;
            break;
        }
        if (!test_rva) continue;
        uint32_t pos = imm + 4;
        for (int step = 0; step < 4 && pos + 2 <= hi; ++step) {
            OneIns nx(cs, img, pos);
            if (!nx.ok()) break;
            if (jcc_short_op(img, pos)) {
                const int8_t d = static_cast<int8_t>(img.bytes[pos + 1]);
                if (d > 0 && pos + 2 + static_cast<uint32_t>(d) <= hi &&
                    seen.insert(pos).second) {
                    out.push_back({pos, {0xEB}, "",
                                   "opaque flag-slot test (imm 0x400) guard -> jmp short"});
                }
                break;
            }
            if (nx->detail && nx->detail->x86.eflags != 0) break;
            pos += nx.size();
        }
    }
    return out;
}

std::vector<PatchEntry> find_static_trap_guards(csh cs, const FlatImage& img, uint32_t lo,
                                                uint32_t hi) {
    std::vector<PatchEntry> out;
    for (uint32_t rva = lo; rva + 2 <= hi; ++rva) {
        const uint8_t op = img.bytes[rva];
        if (op < 0x70 || op > 0x7F) continue;
        const int8_t sd = static_cast<int8_t>(img.bytes[rva + 1]);
        if (sd < 1) continue;
        if (rva + 2 + static_cast<uint32_t>(sd) > hi) continue;
        if (!decode_short_trap(cs, img, rva, sd)) continue;
        if (!has_cmp_test_predicate(cs, img, rva)) continue;
        out.push_back({rva, {0xEB}, "", "static opaque stack/control trap guard -> jmp short"});
    }
    return out;
}

}  // namespace

PatchScanResult scan_hyperion_patches(const FlatImage& dll, const std::string& version) {
    PatchScanResult result;
    result.version = version;
    const auto* sec = code_section(dll);
    if (!sec) return result;
    const uint32_t lo = sec->va;
    const uint32_t hi = static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, dll.bytes.size()));

    csh cs = 0;
    if (cs_open(CS_ARCH_X86, CS_MODE_64, &cs) != CS_ERR_OK) return result;
    cs_option(cs, CS_OPT_DETAIL, CS_OPT_ON);
    cs_option(cs, CS_OPT_SYNTAX, CS_OPT_SYNTAX_INTEL);

    const std::vector<uint32_t> console_checks = find_console_checks(dll, sec);
    uint32_t console_fn_lo = 0, console_fn_hi = 0;
    if (!console_checks.empty()) {
        for (const auto& f : dll.functions) {
            if (console_checks[0] >= f.BeginAddress && console_checks[0] < f.EndAddress) {
                console_fn_lo = f.BeginAddress;
                console_fn_hi = f.EndAddress;
                break;
            }
        }
    }

    // 1. Control Flow Guard.
    {
        PatchGroup g{"Control Flow Guard", {}};
        for (uint32_t r : find_cfg_guards(cs, dll)) {
            g.entries.push_back({r, {0xFF, 0xE0}, "",
                                 "CFG bitmap check entry -> jmp rax"});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 2. Remap Check.
    {
        PatchGroup g{"Remap Check", {}};
        for (auto [br, target] : find_remap_checks(cs, dll, console_fn_lo, console_fn_hi)) {
            g.entries.push_back({br, {0x90, 0xE9}, "",
                                 "remap pointer bounds check -> forced branch to " +
                                     hex_u32(target)});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 3. NtCreateThreadEx syscall sites (external checks only, not direct stubs).
    {
        PatchGroup g{"NtCreateThreadEx for External Checks", {}};
        for (uint32_t r : find_external_syscalls(cs, dll)) {
            g.entries.push_back({r, {0x31, 0xC0}, "",
                                 "external-check syscall -> xor eax,eax (STATUS_SUCCESS)"});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 4. DLL interceptor.
    {
        PatchGroup g{"DLL Intercept", {}};
        if (uint32_t r = find_dll_interceptor(cs, dll)) {
            g.entries.push_back({r, {0xC3}, "", "module-load interceptor entry -> ret"});
        }
        result.groups.push_back(std::move(g));
    }

    // 5. NtCreateSection block.
    {
        PatchGroup g{"NtCreateSection Block", {}};
        for (uint32_t br : find_nt_section_blocks(cs, dll)) {
            uint32_t target = 0;
            rel32_jcc_target(dll, br, target);
            g.entries.push_back({br, {0x90, 0xE9}, "",
                                 "SEC_IMAGE test -> forced branch to " + hex_u32(target)});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 6. Whitelist check.
    {
        PatchGroup g{"Whitelist Check", {}};
        for (uint32_t br : find_whitelist_branches(cs, dll)) {
            uint32_t target = 0;
            rel32_jcc_target(dll, br, target);
            g.entries.push_back({br, {0x90, 0xE9}, "",
                                 "whitelist/page check after stack probe -> forced branch to " +
                                     hex_u32(target)});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 7. Console check.
    {
        PatchGroup g{"Console Check", {}};
        for (uint32_t r : console_checks) {
            g.entries.push_back({r, {0x38, 0xC0, 0x90, 0x90, 0x90}, "",
                                 "console presence compare -> cmp al,al; nop x3"});
        }
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 8. Yara caller.
    {
        PatchGroup g{"Yara Caller", {}};
        if (uint32_t c = find_yara_caller(cs, dll)) {
            OneIns call(cs, dll, c);
            size_t len = call.ok() ? call.size() : 3;
            g.entries.push_back({c, std::vector<uint8_t>(len, 0x90), "",
                                 "Yara scan indirect call -> nop x" + std::to_string(len)});
        }
        result.groups.push_back(std::move(g));
    }

    // 9. Process scan.
    {
        PatchGroup g{"Process Scan", {}};
        if (uint32_t c = find_process_scan(cs, dll)) {
            OneIns call(cs, dll, c);
            size_t len = call.ok() ? call.size() : 2;
            g.entries.push_back({c, std::vector<uint8_t>(len, 0x90), "",
                                 "process scan indirect call -> nop x" + std::to_string(len)});
        }
        result.groups.push_back(std::move(g));
    }

    // 10. Block encrypt guard.
    {
        PatchGroup g{"Block Encrypt", {}};
        if (uint32_t br = find_block_encrypt(cs, dll)) {
            uint32_t target = 0;
            rel32_jcc_target(dll, br, target);
            g.entries.push_back({br, {0x90, 0xE9}, "",
                                 "block-encrypt state test -> forced branch to " +
                                     hex_u32(target)});
        }
        result.groups.push_back(std::move(g));
    }

    // 11. Four-byte stack-adjust trap targeted by jb +3.
    {
        PatchGroup g{"NOP 4 Bytes", {}};
        if (uint32_t r = find_nop4_site(cs, dll)) {
            g.entries.push_back({r, {0x90, 0x90, 0x90, 0x90}, "",
                                 "stack-adjust trap targeted by jb +3 -> nop x4"});
        }
        result.groups.push_back(std::move(g));
    }

    // 12. Trampolines short guard.
    {
        PatchGroup g{"Trampolines Check", {}};
        if (uint32_t r = find_trampoline_guard(cs, dll)) {
            g.entries.push_back({r, {0xEB}, "",
                                 "trampoline integrity compare -> jmp short over push"});
        }
        result.groups.push_back(std::move(g));
    }

    // 13/14. DLL signature checks.
    const DllSigSites sig_sites = find_dll_sig_check(cs, dll);
    {
        PatchGroup g{"DLL Signature Check", {}};
        if (sig_sites.call) {
            g.entries.push_back({sig_sites.call, {0x90, 0x90}, "",
                                 "DLL signature check indirect call -> nop x2"});
        }
        result.groups.push_back(std::move(g));
    }
    {
        PatchGroup g{"DLL Check New", {}};
        if (uint32_t r = find_dll_check_new(cs, dll)) {
            g.entries.push_back({r, {0x90, 0x90}, "",
                                 "DLL check call rcx -> nop x2"});
        }
        result.groups.push_back(std::move(g));
    }

    // 15. Integrity checks (six-byte near-branch bypasses).
    {
        PatchGroup g{"Integrity Checks", {}};
        auto entries = find_integrity_branches(cs, dll);
        if (sig_sites.branch) {
            entries.push_back({sig_sites.branch, {0x90, 0x90, 0x90, 0x90, 0x90, 0x90}, "",
                               "DLL signature check branch -> nop x6"});
        }
        g.entries = std::move(entries);
        sort_group(g);
        result.groups.push_back(std::move(g));
    }

    // 16. Static short-branch guards.
    {
        PatchGroup g{"Static Checks", {}};
        auto o400 = find_o400_guards(cs, dll, lo, hi);
        auto traps = find_static_trap_guards(cs, dll, lo, hi);
        g.entries = std::move(o400);
        g.entries.insert(g.entries.end(), traps.begin(), traps.end());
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

    cs_close(&cs);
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
                out << "0x" << std::uppercase << std::hex << std::setw(2)
                    << std::setfill('0') << static_cast<int>(e.bytes[i]);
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
