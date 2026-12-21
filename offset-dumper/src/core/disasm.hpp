#pragma once

#include "pe.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rbx {

struct DecodedInsn {
    uint32_t rva = 0;
    uint8_t size = 0;
    std::string mnemonic;
    std::string op_str;
};

class Disassembler {
public:
    Disassembler();
    ~Disassembler();
    Disassembler(const Disassembler&) = delete;
    Disassembler& operator=(const Disassembler&) = delete;

    bool ok() const { return handle_ != 0; }
    std::vector<DecodedInsn> disasm(const FlatImage& img, uint32_t rva,
                                    size_t max_insns, size_t max_bytes = 0x200) const;

private:
    size_t handle_ = 0;
};

// Fast scan of .text for RIP-relative references (6-byte and 7-byte forms) whose target is target_rva.
std::vector<uint32_t> find_rip_refs(const FlatImage& img, uint32_t target_rva, size_t max_hits = 64);
// Fast scan of .text for direct E8 rel32 calls to target_rva.
std::vector<uint32_t> find_direct_calls(const FlatImage& img, uint32_t target_rva, size_t max_hits = 64);

}  // namespace rbx
