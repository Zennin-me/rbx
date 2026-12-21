#include "../vm/api.hpp"
#include "crypto.hpp"
#include <cstring>

int __fastcall fn_b64enc(void*) { PushString(B64Encode(ArgStr(1))); return 1; }
int __fastcall fn_b64dec(void*) { PushString(B64Decode(ArgStr(1))); return 1; }

int __fastcall fn_crypt_hash(void*) {
    std::string data = ArgStr(1), algo = ArgStr(2), hex;
    if (!ComputeHash(algo, data, hex)) { PushTV(tvNil()); return 1; }
    PushString(hex);
    return 1;
}

int __fastcall fn_crypt_random(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_NUMBER) return RaiseLuaError("length expected");
    double d = 0; memcpy(&d, &a->val, 8);
    int n = (int)d;
    if (n < 0) return RaiseLuaError("length must be non-negative");
    if (n > 0x100000) n = 0x100000;
    std::string raw((size_t)n, '\0');
    if (n) RandomBytes((uint8_t*)raw.data(), (size_t)n);
    PushString(raw);
    return 1;
}

int __fastcall fn_crypt_hmac(void*) {
    std::string key = ArgStr(1), data = ArgStr(2), algo = ArgStr(3);
    std::string out;
    if (!ComputeHmac(algo, key, data, out)) LRET(tvNil());
    PushString(out);
    return 1;
}

int __fastcall fn_crypt_generatekey(void*) {
    uint8_t b[32];
    if (!RandomBytes(b, 32)) return 0;
    PushString(B64Encode(std::string((char*)b, 32)));
    return 1;
}

int __fastcall fn_crypt_generatebytes(void*) {
    TValue* a = Arg(1);
    int n = 0;
    if (a && a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); n = (int)d; }
    if (n < 0) n = 0;
    if (n > 0x100000) n = 0x100000;
    std::string raw((size_t)n, '\0');
    if (n) RandomBytes((uint8_t*)raw.data(), (size_t)n);
    PushString(B64Encode(raw));
    return 1;
}

int __fastcall fn_crypt_encrypt(void*) {
    std::string data = ArgStr(1), key = B64Decode(ArgStr(2));
    bool hasIv = !ArgIsNil(3);
    std::string iv = hasIv ? B64Decode(ArgStr(3)) : "";
    std::string mode = ArgIsNil(4) ? "CBC" : ArgStr(4);
    if (!hasIv) {
        uint8_t b[16];
        RandomBytes(b, 16);
        iv.assign((char*)b, 16);
    }
    std::string out;
    if (!AesCbc(true, data, key, iv, mode, out)) { PushTV(tvNil()); return 1; }
    PushString(B64Encode(out));
    PushString(B64Encode(iv));
    return 2;
}

int __fastcall fn_crypt_decrypt(void*) {
    std::string data = B64Decode(ArgStr(1)), key = B64Decode(ArgStr(2));
    std::string iv = ArgIsNil(3) ? "" : B64Decode(ArgStr(3));
    std::string mode = ArgIsNil(4) ? "CBC" : ArgStr(4);
    std::string out;
    if (!AesCbc(false, data, key, iv, mode, out)) { PushTV(tvNil()); return 1; }
    PushString(out);
    return 1;
}

int __fastcall fn_lz4compress(void*) {
    PushString(LZ4Compress(ArgStr(1)));
    return 1;
}

int __fastcall fn_lz4decompress(void*) {
    TValue* a = Arg(2);
    size_t sz = 0;
    if (a && a->tt == TT_NUMBER) { double d; memcpy(&d, &a->val, 8); sz = (size_t)d; }
    if (sz > 0x4000000) sz = 0x4000000;
    std::string out;
    if (!LZ4Decompress(ArgStr(1), sz, out)) { PushTV(tvNil()); return 1; }
    PushString(out);
    return 1;
}
