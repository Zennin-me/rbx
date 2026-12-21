#include "crypto.hpp"
#include <bcrypt.h>
#include <algorithm>
#include <cstring>
#include <vector>

static const char* B64Tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string B64Encode(const std::string& in) {
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= in.size()) {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) | (uint8_t)in[i + 2];
        out += B64Tbl[(v >> 18) & 63];
        out += B64Tbl[(v >> 12) & 63];
        out += B64Tbl[(v >> 6) & 63];
        out += B64Tbl[v & 63];
        i += 3;
    }
    if (i + 1 == in.size()) {
        uint32_t v = (uint8_t)in[i] << 16;
        out += B64Tbl[(v >> 18) & 63];
        out += B64Tbl[(v >> 12) & 63];
        out += "==";
    } else if (i + 2 == in.size()) {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8);
        out += B64Tbl[(v >> 18) & 63];
        out += B64Tbl[(v >> 12) & 63];
        out += B64Tbl[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

std::string B64Decode(const std::string& in) {
    static int8_t rev[256];
    static bool init = false;
    if (!init) {
        memset(rev, -1, sizeof(rev));
        for (int i = 0; i < 64; i++) rev[(uint8_t)B64Tbl[i]] = (int8_t)i;
        init = true;
    }
    std::string out;
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (c == '=') break;
        int8_t v = rev[c];
        if (v < 0) continue;
        buf = (buf << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((buf >> bits) & 0xFF);
        }
    }
    return out;
}

std::string Hex(const uint8_t* d, size_t n) {
    static const char* h = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s += h[d[i] >> 4];
        s += h[d[i] & 15];
    }
    return s;
}

std::string HexEncode(const std::string& s) {
    return Hex((const uint8_t*)s.data(), s.size());
}

std::string HexDecode(const std::string& h) {
    std::string out;
    if (h.size() % 2) return out;
    out.reserve(h.size() / 2);
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i + 1 < h.size(); i += 2) {
        int a = nib(h[i]), b = nib(h[i + 1]);
        if (a < 0 || b < 0) return "";
        out += (char)((a << 4) | b);
    }
    return out;
}

bool RandomBytes(uint8_t* out, size_t n) {
    return BCryptGenRandom(nullptr, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

static bool BCryptHash(LPCWSTR alg, const std::string& data, std::vector<uint8_t>& out) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, alg, nullptr, 0) != 0) return false;
    DWORD objLen = 0, cb = 0, hashLen = 0;
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0);
    BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0);
    std::vector<uint8_t> obj(objLen);
    out.resize(hashLen);
    bool ok = BCryptCreateHash(hAlg, &hHash, obj.data(), objLen, nullptr, 0, 0) == 0
           && BCryptHashData(hHash, (PUCHAR)data.data(), (ULONG)data.size(), 0) == 0
           && BCryptFinishHash(hHash, out.data(), hashLen, 0) == 0;
    if (hHash) BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

// Keccak-f[1600] for SHA3.
static void KeccakF(uint64_t st[25]) {
    static const uint64_t RC[24] = {
        0x0000000000000001ULL,0x0000000000008082ULL,0x800000000000808aULL,0x8000000080008000ULL,
        0x000000000000808bULL,0x0000000080000001ULL,0x8000000080008081ULL,0x8000000000008009ULL,
        0x000000000000008aULL,0x0000000000000088ULL,0x0000000080008009ULL,0x000000008000000aULL,
        0x000000008000808bULL,0x800000000000008bULL,0x8000000000008089ULL,0x8000000000008003ULL,
        0x8000000000008002ULL,0x8000000000000080ULL,0x000000000000800aULL,0x800000008000000aULL,
        0x8000000080008081ULL,0x8000000000008080ULL,0x0000000080000001ULL,0x8000000080008008ULL
    };
    static const int rotc[24] = {1,3,6,10,15,21,28,36,45,55,2,14,27,41,56,8,25,43,62,18,39,61,20,44};
    static const int piln[24] = {10,7,11,17,18,3,5,16,8,21,24,4,15,23,19,13,12,2,20,14,22,9,6,1};
    for (int round = 0; round < 24; ++round) {
        uint64_t bc[5];
        for (int i = 0; i < 5; i++) bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
        for (int i = 0; i < 5; i++) {
            uint64_t t = bc[(i + 4) % 5] ^ ((bc[(i + 1) % 5] << 1) | (bc[(i + 1) % 5] >> 63));
            for (int j = 0; j < 25; j += 5) st[j + i] ^= t;
        }
        uint64_t t = st[1];
        for (int i = 0; i < 24; i++) {
            int j = piln[i];
            bc[0] = st[j];
            st[j] = (t << rotc[i]) | (t >> (64 - rotc[i]));
            t = bc[0];
        }
        for (int j = 0; j < 25; j += 5) {
            for (int i = 0; i < 5; i++) bc[i] = st[j + i];
            for (int i = 0; i < 5; i++) st[j + i] = bc[i] ^ ((~bc[(i + 1) % 5]) & bc[(i + 2) % 5]);
        }
        st[0] ^= RC[round];
    }
}

static std::vector<uint8_t> SHA3(const std::string& data, size_t outlen) {
    size_t rate = 200 - 2 * outlen;
    std::vector<uint8_t> msg(data.begin(), data.end());
    msg.push_back(0x06);
    while (msg.size() % rate) msg.push_back(0);
    msg.back() |= 0x80;
    uint64_t st[25] = {0};
    for (size_t off = 0; off < msg.size(); off += rate) {
        for (size_t i = 0; i < rate / 8; ++i) {
            uint64_t v;
            memcpy(&v, msg.data() + off + i * 8, 8);
            st[i] ^= v;
        }
        KeccakF(st);
    }
    std::vector<uint8_t> out(outlen);
    memcpy(out.data(), st, outlen);
    return out;
}

static void Sha256Block(uint32_t s[8], const uint8_t* p) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) | ((uint32_t)p[i*4+2] << 8) | p[i*4+3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = (w[i-15] >> 7 | w[i-15] << 25) ^ (w[i-15] >> 18 | w[i-15] << 14) ^ (w[i-15] >> 3);
        uint32_t s1 = (w[i-2] >> 17 | w[i-2] << 15) ^ (w[i-2] >> 19 | w[i-2] << 13) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=s[0], b=s[1], c=s[2], d=s[3], e=s[4], f=s[5], g=s[6], h=s[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = (e >> 6 | e << 26) ^ (e >> 11 | e << 21) ^ (e >> 25 | e << 7);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = (a >> 2 | a << 30) ^ (a >> 13 | a << 19) ^ (a >> 22 | a << 10);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    s[0]+=a; s[1]+=b; s[2]+=c; s[3]+=d; s[4]+=e; s[5]+=f; s[6]+=g; s[7]+=h;
}

static std::vector<uint8_t> Sha224(const std::string& data) {
    uint32_t s[8] = {0xc1059ed8,0x367cd507,0x3070dd17,0xf70e5939,0xffc00b31,0x68581511,0x64f98fa7,0xbefa4fa4};
    std::string msg = data;
    uint64_t bitlen = (uint64_t)data.size() * 8;
    msg.push_back((char)0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    for (int i = 7; i >= 0; --i) msg.push_back((char)((bitlen >> (i * 8)) & 0xFF));
    for (size_t off = 0; off < msg.size(); off += 64) Sha256Block(s, (const uint8_t*)msg.data() + off);
    std::vector<uint8_t> out(28);
    for (int i = 0; i < 7; ++i) {
        out[i*4] = (uint8_t)(s[i] >> 24); out[i*4+1] = (uint8_t)(s[i] >> 16);
        out[i*4+2] = (uint8_t)(s[i] >> 8); out[i*4+3] = (uint8_t)s[i];
    }
    return out;
}

bool ComputeHash(const std::string& algo, const std::string& data, std::string& hexOut) {
    std::string a = algo;
    for (auto& c : a) c = (char)tolower((unsigned char)c);
    std::vector<uint8_t> out;
    bool ok = false;
    if (a == "md5") ok = BCryptHash(BCRYPT_MD5_ALGORITHM, data, out);
    else if (a == "sha1") ok = BCryptHash(BCRYPT_SHA1_ALGORITHM, data, out);
    else if (a == "sha224") { out = Sha224(data); ok = true; }
    else if (a == "sha256") ok = BCryptHash(BCRYPT_SHA256_ALGORITHM, data, out);
    else if (a == "sha384") ok = BCryptHash(BCRYPT_SHA384_ALGORITHM, data, out);
    else if (a == "sha512") ok = BCryptHash(BCRYPT_SHA512_ALGORITHM, data, out);
    else if (a == "sha3-224") { out = SHA3(data, 28); ok = true; }
    else if (a == "sha3-256") { out = SHA3(data, 32); ok = true; }
    else if (a == "sha3-384") { out = SHA3(data, 48); ok = true; }
    else if (a == "sha3-512") { out = SHA3(data, 64); ok = true; }
    if (!ok) return false;
    hexOut = Hex(out.data(), out.size());
    return true;
}

bool ComputeHmac(const std::string& algo, const std::string& key, const std::string& data, std::string& b64Out) {
    std::string a = algo;
    for (auto& c : a) c = (char)tolower((unsigned char)c);
    LPCWSTR alg = nullptr;
    if (a == "md5") alg = BCRYPT_MD5_ALGORITHM;
    else if (a == "sha1") alg = BCRYPT_SHA1_ALGORITHM;
    else if (a == "sha256") alg = BCRYPT_SHA256_ALGORITHM;
    else if (a == "sha384") alg = BCRYPT_SHA384_ALGORITHM;
    else if (a == "sha512") alg = BCRYPT_SHA512_ALGORITHM;
    if (!alg) return false;
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, alg, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return false;
    DWORD hashLen = 0, cb = 0, objLen = 0;
    BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0);
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0);
    std::vector<uint8_t> obj(objLen);
    std::vector<uint8_t> out(hashLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool ok = BCryptCreateHash(hAlg, &hHash, obj.data(), objLen, (PUCHAR)key.data(), (ULONG)key.size(), 0) == 0
           && BCryptHashData(hHash, (PUCHAR)data.data(), (ULONG)data.size(), 0) == 0
           && BCryptFinishHash(hHash, out.data(), hashLen, 0) == 0;
    if (hHash) BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!ok) return false;
    b64Out = B64Encode(std::string((char*)out.data(), out.size()));
    return true;
}

bool AesCbc(bool encrypt, const std::string& input, const std::string& keyIn,
            const std::string& ivIn, const std::string& mode, std::string& out) {
    std::vector<uint8_t> key(keyIn.begin(), keyIn.end());
    if (key.size() != 16 && key.size() != 24 && key.size() != 32) {
        std::vector<uint8_t> h;
        if (!BCryptHash(BCRYPT_SHA256_ALGORITHM, keyIn, h)) return false;
        key = h;
    }
    uint8_t iv[16] = {0};
    size_t ivn = std::min<size_t>(16, ivIn.size());
    memcpy(iv, ivIn.data(), ivn);
    std::string m = mode;
    for (auto& c : m) c = (char)toupper((unsigned char)c);
    bool ecb = (m == "ECB");
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;
    if (!ecb) BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC, sizeof(BCRYPT_CHAIN_MODE_CBC), 0);
    bool ok = false;
    if (BCryptGenerateSymmetricKey(hAlg, &hKey, nullptr, 0, key.data(), (ULONG)key.size(), 0) == 0) {
        std::string data = input;
        if (encrypt) {
            uint8_t pad = (uint8_t)(16 - (data.size() % 16));
            data.append(pad, (char)pad);
            ULONG cb = 0;
            out.resize(data.size() + 16);
            if (BCryptEncrypt(hKey, (PUCHAR)data.data(), (ULONG)data.size(), nullptr, ecb ? nullptr : iv, 16,
                              (PUCHAR)out.data(), (ULONG)out.size(), &cb, 0) == 0) {
                out.resize(cb);
                ok = true;
            }
        } else {
            ULONG cb = 0;
            out.resize(data.size() + 16);
            if (data.size() >= 16 && BCryptDecrypt(hKey, (PUCHAR)data.data(), (ULONG)data.size(), nullptr, ecb ? nullptr : iv, 16,
                                                   (PUCHAR)out.data(), (ULONG)out.size(), &cb, 0) == 0) {
                out.resize(cb);
                if (!out.empty()) {
                    uint8_t pad = (uint8_t)out.back();
                    if (pad >= 1 && pad <= 16 && pad <= out.size()) out.resize(out.size() - pad);
                }
                ok = true;
            }
        }
    }
    if (hKey) BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ok;
}

std::string LZ4Compress(const std::string& in) {
    std::string out;
    size_t n = in.size();
    if (n == 0) return out;
    const int HASH_LOG = 12, HASH_SIZE = 1 << HASH_LOG;
    std::vector<int> table(HASH_SIZE, -1);
    auto emit = [&](size_t litStart, size_t litLen, int offset, size_t matchLen) {
        size_t tokenPos = out.size();
        out.push_back(0);
        uint8_t token = 0;
        if (litLen >= 15) {
            token |= 0xF0;
            size_t l = litLen - 15;
            while (l >= 255) { out.push_back((char)255); l -= 255; }
            out.push_back((char)l);
        } else {
            token |= (uint8_t)(litLen << 4);
        }
        out.append(in, litStart, litLen);
        if (offset > 0) {
            out.push_back((char)(offset & 0xFF));
            out.push_back((char)((offset >> 8) & 0xFF));
            size_t ml = matchLen - 4;
            if (ml >= 15) {
                token |= 0x0F;
                size_t l = ml - 15;
                while (l >= 255) { out.push_back((char)255); l -= 255; }
                out.push_back((char)l);
            } else {
                token |= (uint8_t)ml;
            }
        }
        out[tokenPos] = (char)token;
    };
    size_t anchor = 0, ip = 0;
    auto hash = [&](size_t p) -> uint32_t {
        uint32_t v;
        memcpy(&v, in.data() + p, 4);
        return (v * 2654435761u) >> (32 - HASH_LOG);
    };
    while (ip + 12 <= n) {
        uint32_t h = hash(ip);
        int ref = table[h];
        table[h] = (int)ip;
        if (ref >= 0 && ip - (size_t)ref <= 65535 && memcmp(in.data() + ref, in.data() + ip, 4) == 0) {
            size_t mlen = 4;
            while (ip + mlen < n - 5 && in[ref + mlen] == in[ip + mlen]) ++mlen;
            emit(anchor, ip - anchor, (int)(ip - ref), mlen);
            ip += mlen;
            anchor = ip;
        } else ++ip;
    }
    emit(anchor, n - anchor, 0, 0);
    return out;
}

bool LZ4Decompress(const std::string& in, size_t rawSize, std::string& out) {
    out.clear();
    out.reserve(rawSize);
    size_t p = 0, n = in.size();
    while (p < n) {
        uint8_t token = (uint8_t)in[p++];
        size_t litLen = token >> 4;
        if (litLen == 15) {
            uint8_t b;
            do { if (p >= n) return false; b = (uint8_t)in[p++]; litLen += b; } while (b == 255);
        }
        if (p + litLen > n || out.size() + litLen > rawSize) return false;
        out.append(in, p, litLen);
        p += litLen;
        if (p >= n) break;
        if (p + 2 > n) return false;
        uint16_t off = (uint16_t)((uint8_t)in[p] | ((uint8_t)in[p + 1] << 8));
        p += 2;
        if (off == 0 || off > out.size()) return false;
        size_t mlen = token & 0x0F;
        if (mlen == 15) {
            uint8_t b;
            do { if (p >= n) return false; b = (uint8_t)in[p++]; mlen += b; } while (b == 255);
        }
        mlen += 4;
        if (out.size() + mlen > rawSize) return false;
        size_t start = out.size() - off;
        for (size_t i = 0; i < mlen; ++i) out.push_back(out[start + i]);
    }
    return out.size() == rawSize;
}
