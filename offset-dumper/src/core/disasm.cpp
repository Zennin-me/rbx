#include "disasm.hpp"

#include <capstone/capstone.h>

#include <algorithm>
#include <cstring>

namespace rbx {

Disassembler::Disassembler() {
    csh h = 0;
    if (cs_open(CS_ARCH_X86, CS_MODE_64, &h) == CS_ERR_OK) {
        cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
        cs_option(h, CS_OPT_SYNTAX, CS_OPT_SYNTAX_INTEL);
        handle_ = reinterpret_cast<size_t>(h);
    }
}

Disassembler::~Disassembler() {
    if (handle_) cs_close(reinterpret_cast<csh*>(&handle_));
}

std::vector<DecodedInsn> Disassembler::disasm(const FlatImage& img, uint32_t rva,
                                              size_t max_insns, size_t max_bytes) const {
    std::vector<DecodedInsn> out;
    if (!handle_ || rva >= img.bytes.size()) return out;
    const size_t avail = std::min<size_t>(max_bytes, img.bytes.size() - rva);
    cs_insn* insn = nullptr;
    const size_t n = cs_disasm(reinterpret_cast<csh>(handle_), img.bytes.data() + rva, avail,
                               rva, max_insns, &insn);
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        DecodedInsn d;
        d.rva = static_cast<uint32_t>(insn[i].address);
        d.size = static_cast<uint8_t>(insn[i].size);
        d.mnemonic = insn[i].mnemonic;
        d.op_str = insn[i].op_str;
        out.push_back(std::move(d));
    }
    if (insn) cs_free(insn, n);
    return out;
}

std::vector<uint32_t> find_rip_refs(const FlatImage& img, uint32_t target_rva, size_t max_hits) {
    std::vector<uint32_t> out;
    const auto* sec = img.section(".text");
    if (!sec) return out;
    const uint64_t start = sec->va;
    const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size());
    const uint8_t* data = img.bytes.data();

    auto push_if = [&](uint64_t pos, int len, int disp_off) -> bool {
        int32_t disp = 0;
        std::memcpy(&disp, data + pos + disp_off, 4);
        const int64_t tgt = static_cast<int64_t>(pos) + len + disp;
        if (tgt == static_cast<int64_t>(target_rva)) {
            out.push_back(static_cast<uint32_t>(pos));
            if (out.size() >= max_hits) return true;
        }
        return false;
    };

    for (uint64_t pos = start; pos + 6 <= end; ++pos) {
        const uint8_t b0 = data[pos];
        // REX.W + opcode + modrm(mod=00, rm=101) + disp32
        if ((b0 == 0x48 || b0 == 0x4C) && pos + 7 <= end) {
            const uint8_t op = data[pos + 1];
            const uint8_t modrm = data[pos + 2];
            if ((op == 0x8D || op == 0x8B || op == 0x89 || op == 0x3B || op == 0x39 ||
                 op == 0x03 || op == 0x2B || op == 0x33) &&
                (modrm & 0xC7) == 0x05) {
                if (push_if(pos, 7, 3)) break;
                continue;
            }
        }
        // No-REX 32-bit form: opcode + modrm(mod=00, rm=101) + disp32
        {
            const uint8_t op = b0;
            const uint8_t modrm = data[pos + 1];
            if ((op == 0x8B || op == 0x89 || op == 0x3B || op == 0x39 || op == 0x03 ||
                 op == 0x2B || op == 0x33) &&
                (modrm & 0xC7) == 0x05) {
                if (push_if(pos, 6, 2)) break;
            }
        }
    }
    return out;
}

std::vector<uint32_t> find_direct_calls(const FlatImage& img, uint32_t target_rva, size_t max_hits) {
    std::vector<uint32_t> out;
    const auto* sec = img.section(".text");
    if (!sec) return out;
    const uint64_t start = sec->va;
    const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(sec->va) + sec->vsize, img.bytes.size());
    const uint8_t* data = img.bytes.data();
    for (uint64_t pos = start; pos + 5 <= end; ++pos) {
        if (data[pos] != 0xE8) continue;
        int32_t rel = 0;
        std::memcpy(&rel, data + pos + 1, 4);
        const int64_t tgt = static_cast<int64_t>(pos) + 5 + rel;
        if (tgt == static_cast<int64_t>(target_rva)) {
            out.push_back(static_cast<uint32_t>(pos));
            if (out.size() >= max_hits) break;
        }
    }
    return out;
}

}  // namespace rbx
