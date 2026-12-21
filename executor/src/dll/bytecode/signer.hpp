#pragma once
#include <cstdint>
#include <string>

// Bytecode trailer signer for 0.751. The loader verifies payloads >= 280 bytes:
//   [16-byte quadratic signature][sig[0..3]^Key][sig[0..3]^Marker]
// where Evaluate(signature)[0..11] == BLAKE3(payload)[4..16).
class BytecodeSigner {
public:
    void Init(uint64_t exe);
    bool Prepare();
    bool Ready() const { return m_Ready; }
    size_t LayerCount() const;
    bool Sign(std::string& bytecode);

private:
    struct Impl;
    Impl* m_Impl = nullptr;
    bool m_Ready = false;
};

extern BytecodeSigner g_signer;
