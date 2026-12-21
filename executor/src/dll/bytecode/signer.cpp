#include "signer.hpp"
#include "../roblox/config.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>
#include "blake3.h"
#include "../logging/logging.hpp"

namespace {

inline int hb64(uint64_t x) { int n = -1; while (x) { ++n; x >>= 1; } return n; }
inline int pc64(uint64_t x) { int c = 0; while (x) { x &= x - 1; ++c; } return c; }

struct Bits {
    uint64_t Low = 0, High = 0;
    bool Test(int i) const { return ((i < 64 ? Low : High) >> (i & 63)) & 1; }
    void Set(int i) { (i < 64 ? Low : High) |= (uint64_t)1 << (i & 63); }
    int Top() const { return High ? 64 + hb64(High) : hb64(Low); }
    bool Empty() const { return !(Low | High); }
    bool operator==(const Bits& o) const { return Low == o.Low && High == o.High; }
    Bits& operator^=(Bits o) { Low ^= o.Low; High ^= o.High; return *this; }
};
inline Bits operator^(Bits a, Bits b) { return a ^= b; }

struct Basis {
    std::array<Bits, 128> Rows{};
    int Count = 0;
    void Insert(Bits v) {
        while (!v.Empty()) {
            int p = v.Top();
            if (Rows[p].Empty()) { Rows[p] = v; ++Count; return; }
            v ^= Rows[p];
        }
    }
    Bits Reduce(Bits v) const {
        for (int p = 127; p >= 0; --p) if (v.Test(p)) v ^= Rows[p];
        return v;
    }
    std::vector<Bits> Kernel() const {
        std::vector<Bits> res;
        for (int f = 0; f < 128; ++f) {
            if (!Rows[f].Empty()) continue;
            Bits v; v.Set(f);
            for (int p = 0; p < 128; ++p) {
                const Bits& r = Rows[p];
                if ((pc64(r.Low & v.Low) + pc64(r.High & v.High)) & 1) v.Set(p);
            }
            res.push_back(v);
        }
        return res;
    }
};

struct Solver {
    struct Layer {
        Basis Previous;
        std::array<Bits, 96> Images{};
        std::array<Bits, 96> Directions{};
    };
    Bits m_Constant{};
    const Bits* m_LinearA = nullptr;
    const Bits* m_LinearB = nullptr;
    const Bits* m_Table = nullptr;
    std::array<Bits, 128> m_Linear{};
    std::vector<Bits> m_Quadratic;
    std::vector<Layer> m_Layers;

    static int PairIndex(int Left, int Right) {
        return Left + 15 * Right - Right * (Right + 1) / 2 - 1;
    }
    Bits ByteTerm(int Index, uint8_t Value) const {
        return Value ? (m_LinearA[Index * 256 + Value] ^ m_LinearB[Index * 256 + Value]) : Bits{};
    }
    void Init(uint64_t exe) {
        m_Constant = *(const Bits*)(exe + R::SignerConstant);
        m_LinearA = (const Bits*)(exe + R::SignerLinearA);
        m_LinearB = (const Bits*)(exe + R::SignerLinearB);
        m_Table = (const Bits*)(exe + R::SignerTable);
        m_Quadratic.assign(128 * 128, Bits{});
        for (int Left = 0; Left < 128; ++Left) {
            m_Linear[Left] = ByteTerm(Left / 8, (uint8_t)(1 << (Left % 8)));
            for (int Right = 0; Right < Left; ++Right) {
                Bits Coeff;
                if (Left / 8 == Right / 8) {
                    Coeff = ByteTerm(Left / 8, (uint8_t)((1 << (Left % 8)) | (1 << (Right % 8)))) ^ m_Linear[Left] ^ m_Linear[Right];
                } else {
                    Coeff = m_Table[(PairIndex(Left / 8, Right / 8) * 8 + 7 - Left % 8) * 256 + (1 << (Right % 8))];
                }
                m_Quadratic[Left * 128 + Right] = Coeff;
                m_Quadratic[Right * 128 + Left] = Coeff;
            }
        }
    }
    Bits Evaluate(Bits Value) const {
        uint8_t B[16];
        for (int i = 0; i < 16; ++i) B[i] = (uint8_t)((i < 8 ? Value.Low : Value.High) >> ((i & 7) * 8));
        Bits R = m_Constant;
        for (int Left = 0; Left < 16; ++Left) {
            R ^= ByteTerm(Left, B[Left]);
            for (int Right = 0; Right < Left; ++Right) {
                if (!B[Right]) continue;
                for (int Bit = 0; Bit < 8; ++Bit) {
                    if (B[Left] & (128 >> Bit)) R ^= m_Table[(PairIndex(Left, Right) * 8 + Bit) * 256 + B[Right]];
                }
            }
        }
        return R;
    }
    Bits Polynomial(Bits Value) const {
        Bits R = m_Constant;
        for (int L = 0; L < 128; ++L) {
            if (!Value.Test(L)) continue;
            R ^= m_Linear[L];
            for (int Rt = 0; Rt < L; ++Rt) if (Value.Test(Rt)) R ^= m_Quadratic[L * 128 + Rt];
        }
        return R;
    }
    bool Prepare() {
        Basis Images;
        for (int Step = 0; Step < 16 && Images.Count < 96; ++Step) {
            std::vector<Bits> Projected(m_Quadratic.size());
            for (size_t i = 0; i < Projected.size(); ++i) Projected[i] = Images.Reduce(m_Quadratic[i]);
            Basis Equations;
            for (int Output = 0; Output < 96; ++Output) for (int Left = 0; Left < 128; ++Left) {
                Bits Row;
                for (int Right = 0; Right < 128; ++Right) if (Projected[Left * 128 + Right].Test(Output)) Row.Set(Right);
                Equations.Insert(Row);
            }
            const auto Kernel = Equations.Kernel();
            Basis Expanded = Images;
            Layer Current;
            Current.Previous = Images;
            for (Bits Direction : Kernel) {
                Bits Image = Polynomial(Direction) ^ m_Constant;
                Expanded.Insert(Image);
                Image = Images.Reduce(Image);
                while (!Image.Empty()) {
                    int Pivot = Image.Top();
                    if (Current.Images[Pivot].Empty()) {
                        Current.Images[Pivot] = Image;
                        Current.Directions[Pivot] = Direction;
                        break;
                    }
                    Image ^= Current.Images[Pivot];
                    Direction ^= Current.Directions[Pivot];
                }
            }
            if (Expanded.Count <= Images.Count) { logf("signer prepare failed at step %d", Step); return false; }
            m_Layers.push_back(Current);
            Images = Expanded;
        }
        if (Images.Count != 96) { logf("signer prepare incomplete: %d", Images.Count); return false; }
        return true;
    }
    Bits Solve(Bits Target) const {
        Bits Value;
        for (auto It = m_Layers.rbegin(); It != m_Layers.rend(); ++It) {
            Bits Remaining = It->Previous.Reduce(Target ^ Polynomial(Value));
            for (int Pivot = 95; Pivot >= 0; --Pivot) {
                if (Remaining.Test(Pivot)) {
                    Remaining ^= It->Images[Pivot];
                    Value ^= It->Directions[Pivot];
                }
            }
            if (!Remaining.Empty()) { logf("signer: target outside layer image"); break; }
        }
        return Value;
    }
};

const uint8_t kTrailerKey[4] = { 0x70, 0x18, 0x17, 0x74 };
const uint8_t kTrailerMarker[4] = { 0x32, 0xC4, 0x6A, 0x01 };

} // namespace

struct BytecodeSigner::Impl {
    Solver solver;
};

BytecodeSigner g_signer;

void BytecodeSigner::Init(uint64_t exe) {
    if (!m_Impl) m_Impl = new Impl();
    m_Impl->solver.Init(exe);
}

bool BytecodeSigner::Prepare() {
    if (!m_Impl) return false;
    m_Ready = m_Impl->solver.Prepare();
    return m_Ready;
}

size_t BytecodeSigner::LayerCount() const {
    return m_Impl ? m_Impl->solver.m_Layers.size() : 0;
}

bool BytecodeSigner::Sign(std::string& bytecode) {
    if (!m_Ready || !m_Impl || bytecode.empty()) return m_Ready;
    uint8_t hash[32];
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);
    blake3_hasher_update(&hasher, bytecode.data(), bytecode.size());
    blake3_hasher_finalize(&hasher, hash, sizeof(hash));
    Bits target{};
    for (int i = 0; i < 8; ++i) target.Low |= (uint64_t)hash[4 + i] << (8 * i);
    for (int i = 0; i < 4; ++i) target.High |= (uint64_t)hash[12 + i] << (8 * i);
    Bits sig = m_Impl->solver.Solve(target);
    if (!(m_Impl->solver.Evaluate(sig) == target)) { logf("signer: preimage verification failed"); return false; }
    uint8_t sb[16];
    memcpy(sb, &sig.Low, 8);
    memcpy(sb + 8, &sig.High, 8);
    bytecode.append((const char*)sb, 16);
    for (int i = 0; i < 4; ++i) bytecode.push_back((char)(sb[i] ^ kTrailerKey[i]));
    for (int i = 0; i < 4; ++i) bytecode.push_back((char)(sb[i] ^ kTrailerMarker[i]));
    return true;
}
