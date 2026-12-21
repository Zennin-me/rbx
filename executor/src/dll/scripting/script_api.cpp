#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../crypto/crypto.hpp"
#include "../roblox/roblox.hpp"
#include "../roblox/reflection.hpp"
#include "zstd.h"
#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"
#include <cstring>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace RBXVM;

namespace {

bool SafeMemRead(uint64_t addr, void* dst, size_t n) {
    if (!addr || n > 0x4000000) return false;
    __try {
        memcpy(dst, (const void*)addr, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint64_t SafePtr(uint64_t addr) {
    uint64_t v = 0;
    if (!SafeMemRead(addr, &v, 8)) return 0;
    return v;
}

bool ReadNativeStringRaw(uint64_t addr, char* out, size_t cap, size_t& len) {
    if (!addr || cap < 2) return false;
    __try {
        uint64_t length = *(const uint64_t*)(addr + 0x10);
        uint64_t capacity = *(const uint64_t*)(addr + 0x18);
        if (length > 4096 || length > capacity) return false;
        const char* data = (const char*)addr;
        if (capacity >= 16) data = *(const char* const*)addr;
        if (!data) return false;
        size_t n = (size_t)length;
        if (n >= cap) n = cap - 1;
        if (n) memcpy(out, data, n);
        out[n] = 0;
        len = n;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string ReadNativeString(uint64_t addr) {
    char buf[4096];
    size_t len = 0;
    if (!ReadNativeStringRaw(addr, buf, sizeof(buf), len)) return "";
    return std::string(buf, len);
}

std::string ClassName(uint64_t inst) {
    uint64_t cls = SafePtr(inst + Instance::ClassDescriptor);
    if (!cls) return "";
    uint64_t nameObj = SafePtr(cls + 0x8);
    if (!nameObj) return "";
    return ReadNativeString(nameObj);
}

bool ResolveInstance(const TValue& tv, uint64_t& inst) {
    if (TryGetInstance(tv, inst)) return true;
    if (tv.tt == TT_TABLE) {
        size_t mark = TopOff();
        PushString("__ns_target");
        TValue key = *(TValue*)(LTop() - 16);
        std::vector<TValue> r;
        bool ok = CallHelper("rawget_key", { tv, key }, r) && !r.empty();
        TValue target = ok ? r[0] : tvNil();
        RestoreTopOff(mark);
        if (ok && target.tt == TT_USERDATA) return TryGetInstance(target, inst);
    }
    return false;
}

struct ScriptView {
    std::string cls;
    uint64_t sourceField = 0;
    uint64_t byteField = 0;
    uint64_t storage = 0;
    uint64_t codePtr = 0;
    uint64_t codeSize = 0;
};

bool PlausibleBuffer(uint64_t ptr, uint64_t size) {
    if (ptr < 0x10000 || ptr > 0x7FFFFFFFFFFFULL) return false;
    if (size < 8 || size > 0x08000000ULL) return false;
    uint8_t probe[1];
    return SafeMemRead(ptr, probe, 1);
}

bool ReadScriptView(uint64_t inst, ScriptView& v) {
    v = ScriptView{};
    v.cls = ClassName(inst);
    if (v.cls == "ModuleScript") {
        v.sourceField = inst + 0x118;
        v.byteField = inst + 0x120;
    } else if (v.cls == "LocalScript" || v.cls == "Script") {
        v.sourceField = inst + 0x170;
        v.byteField = inst + 0x178;
    } else {
        return false;
    }

    // The script field points at a BytecodeInfo-style storage object; the
    // buffer pointer and size live at +0x18 and +0x28 inside that object.
    uint64_t storage = SafePtr(v.byteField);
    if (storage > 0x10000) {
        uint64_t ptr = SafePtr(storage + 0x18);
        uint64_t size = SafePtr(storage + 0x28);
        if (PlausibleBuffer(ptr, size)) {
            v.storage = storage;
            v.codePtr = ptr;
            v.codeSize = size;
        }
    }

    return v.codePtr != 0 && v.codeSize != 0;
}

bool ReadRawScriptBytecode(uint64_t inst, std::string& out, ScriptView* outView = nullptr) {
    ScriptView v;
    if (!ReadScriptView(inst, v)) {
        if (outView) *outView = v;
        return false;
    }
    if (outView) *outView = v;
    out.assign((size_t)v.codeSize, '\0');
    if (!SafeMemRead(v.codePtr, out.data(), out.size())) {
        out.clear();
        return false;
    }
    return true;
}

// 0.751 script bytecode is wrapped in an RSB1 container:
//   [encrypted "RSB1" + u32 uncompressed size + zstd frame]
// XOR key: key[i] = (byte[i] ^ "RSB1"[i]) - i*41, payload XOR with key[i&3] + i*41.
bool DecodeScriptBytecode(const std::string& raw, std::string& out, std::string& err) {
    if (raw.size() <= 8) { err = "script bytecode container too small"; return false; }
    uint64_t marker = 0;
    memcpy(&marker, raw.data(), 8);
    if (marker == R::BytecodeMagic) {
        out.assign(raw.data() + 8, raw.size() - 8);
        return true;
    }

    std::string buf = raw;
    static const unsigned char Magic[4] = {'R', 'S', 'B', '1'};
    uint8_t key[4];
    for (size_t i = 0; i < 4; ++i)
        key[i] = (uint8_t)((((uint8_t)buf[i]) ^ Magic[i]) - (int)(i * 41));
    for (size_t i = 0; i < buf.size(); ++i) {
        uint8_t k = (uint8_t)(key[i & 3] + (int)(i * 41));
        buf[i] = (char)((uint8_t)buf[i] ^ k);
    }
    if (memcmp(buf.data(), "RSB1", 4) != 0) {
        err = "script bytecode header mismatch";
        return false;
    }

    uint32_t length = 0;
    memcpy(&length, buf.data() + 4, 4);
    if (length == 0) {
        out.assign(buf.data() + 8, buf.size() - 8);
        return true;
    }
    if (length > 0x04000000) { err = "script bytecode exceeds size limit"; return false; }
    if (buf.size() <= 12) { err = "truncated script bytecode frame"; return false; }
    uint32_t frame = 0;
    memcpy(&frame, buf.data() + 8, 4);
    if (frame != 0xFD2FB528) { err = "unsupported script bytecode compression"; return false; }

    out.resize(length);
    size_t got = ZSTD_decompress(out.data(), out.size(), buf.data() + 8, buf.size() - 8);
    if (ZSTD_isError(got)) { err = ZSTD_getErrorName(got); return false; }
    if (got != length) { err = "script bytecode decompressed size mismatch"; return false; }
    return true;
}

uint64_t FindThreadEnvironment(uint64_t inst) {
    uint64_t L = CurL();
    if (L < 0x10000) return 0;
    uint64_t global = SafePtr(L + 0x20);
    if (global < 0x10000) return 0;
    uint64_t page = SafePtr(global + 0x1B8);
    int pages = 0;
    uint64_t found = 0;
    while (page > 0x10000 && pages < 20000 && !found) {
        uint64_t next = SafePtr(page + 0x8);
        uint32_t pageSize = 0, blockSize = 0;
        if (!SafeMemRead(page + 0x20, &pageSize, 4) || !SafeMemRead(page + 0x24, &blockSize, 4)) break;
        if ((pageSize == 16360 || pageSize == 32744) && blockSize >= 0x80 && blockSize <= 0x200) {
            uint64_t allocSize = (pageSize == 32744) ? 0x8000ULL : 0x4000ULL;
            uint64_t count = (allocSize - 0x40) / blockSize;
            uint8_t pageBuf[0x200];
            for (uint64_t i = 0; i < count; ++i) {
                uint64_t b = page + 0x40 + i * blockSize;
                // Only read the small header of each block.
                uint8_t head[0x28];
                if (!SafeMemRead(b, head, sizeof(head))) continue;
                if (head[0] != TT_THREAD) continue;
                uint64_t bGlobal = 0, bTop = 0, bBase = 0, bCi = 0, bGt = 0;
                if (!SafeMemRead(b + 0x20, &bGlobal, 8) || bGlobal != global) continue;
                SafeMemRead(b + 0x70, &bGt, 8);
                uint64_t extra = SafePtr(b + 0x10);
                if (extra < 0x10000) continue;
                uint64_t scriptPtr = SafePtr(extra + 0x90);
                if (scriptPtr == inst && bGt > 0x10000) {
                    uint8_t tt = 0;
                    if (SafeMemRead(bGt, &tt, 1) && tt == TT_TABLE) {
                        found = bGt;
                        break;
                    }
                }
            }
        }
        page = next;
        pages++;
    }
    return found;
}

std::string ReadSourceProperty(const TValue& obj) {
    size_t mark = TopOff();
    PushString("Source");
    TValue key = *(TValue*)(LTop() - 16);
    std::vector<TValue> rr;
    std::string out;
    if (CallHelper("get_prop", { obj, key }, rr) && !rr.empty() && rr[0].tt == TT_STRING)
        out = ReadTString(rr[0].val);
    RestoreTopOff(mark);
    return out;
}

} // namespace

int __fastcall fn_getscriptbytecode(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst)) LRET(tvNil());
    std::string raw, decoded, err;
    if (!ReadRawScriptBytecode(inst, raw)) {
        PushString("");
        return 1;
    }
    if (!DecodeScriptBytecode(raw, decoded, err)) {
        PushTV(tvNil());
        return 1;
    }
    PushString(decoded);
    return 1;
}

int __fastcall fn_getscripthash(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst)) LRET(tvNil());
    std::string raw, decoded, err;
    ReadRawScriptBytecode(inst, raw);
    if (!raw.empty() && !DecodeScriptBytecode(raw, decoded, err)) decoded.clear();
    if (decoded.empty()) {
        std::string source = ReadSourceProperty(*a);
        if (source.empty()) LRET(tvNil());
        decoded = source;
    }
    std::string hex;
    if (!ComputeHash("sha384", decoded, hex)) LRET(tvNil());
    PushString(hex);
    return 1;
}

static uint64_t ReadBcVarInt(const std::string& b, size_t& p) {
    uint64_t r = 0; int s = 0;
    while (p < b.size()) {
        uint8_t c = (uint8_t)b[p++];
        r |= (uint64_t)(c & 0x7F) << s;
        if (!(c & 0x80)) break;
        s += 7;
        if (s > 63) break;
    }
    return r;
}

// Extract numeric literals encoded in bytecode instructions (LOADN immediates and
// small table indices) so decompiled output reflects numeric constants.
static void ExtractBytecodeNumbers(const std::string& bc, std::vector<long long>& out) {
    if (bc.size() < 4 || (uint8_t)bc[0] == 0 || (uint8_t)bc[0] < 12) return;
    size_t p = 2;
    uint64_t sc = ReadBcVarInt(bc, p);
    for (uint64_t i = 0; i < sc && p < bc.size(); ++i) {
        uint64_t len = ReadBcVarInt(bc, p);
        if (p + len > bc.size()) return;
        p += (size_t)len;
    }
    while (p < bc.size() && (uint8_t)bc[p] != 0) { p++; ReadBcVarInt(bc, p); }
    if (p < bc.size()) p++;
    uint64_t fc = ReadBcVarInt(bc, p);
    for (uint64_t fi = 0; fi < fc && p < bc.size(); ++fi) {
        uint64_t fsz = ReadBcVarInt(bc, p);
        size_t fstart = p;
        size_t fend = p + (size_t)fsz;
        if (fend > bc.size()) return;
        if (p + 5 > bc.size()) return;
        p += 5;
        uint64_t til = ReadBcVarInt(bc, p);
        p += (size_t)til;
        if (p >= bc.size()) return;
        uint64_t ic = ReadBcVarInt(bc, p);
        if (p + ic * 4 > bc.size()) return;
        size_t q = p;
        uint64_t words = 0;
        while (words < ic && q + 4 <= bc.size()) {
            uint32_t w = 0;
            memcpy(&w, bc.data() + q, 4);
            uint8_t rawop = (uint8_t)(w & 0xFF);
            uint8_t op = (uint8_t)((rawop * 203) & 0xFF); // inverse of OpcodeMultiplier 227 mod 256
            uint64_t len = 1;
            if (op < 90) len = (uint64_t)Luau::getOpLength((LuauOpcode)op);
            if (len < 1) len = 1;
            if (words + len > ic) len = ic - words;
            if (op == LOP_LOADN) {
                int16_t d = (int16_t)(uint16_t)(w >> 16);
                out.push_back((long long)d);
            } else if (op == LOP_GETTABLEN || op == LOP_SETTABLEN) {
                int c = (int)((w >> 24) & 0xFF) + 1;
                out.push_back((long long)c);
            }
            q += (size_t)len * 4;
            words += len;
        }
        p = fend;
    }
}

int __fastcall fn_decompile(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst)) LRET(tvNil());
    std::string raw, decoded, err, out;
    ReadRawScriptBytecode(inst, raw);
    if (!raw.empty()) DecodeScriptBytecode(raw, decoded, err);
    if (decoded.empty()) {
        std::string source = ReadSourceProperty(*a);
        if (!source.empty()) { PushString(source); return 1; }
        LRET(tvNil());
    }
    auto isPrint = [](unsigned char c) { return (c >= 32 && c <= 126) || c == '\n' || c == '\t'; };
    std::string run;
    auto flush = [&]() {
        if (run.size() >= 3) { out += run; out.push_back('\n'); }
        run.clear();
    };
    for (size_t i = 0; i < decoded.size(); ++i) {
        unsigned char c = (unsigned char)decoded[i];
        if (isPrint(c) && c != '\n' && c != '\t') run.push_back((char)c);
        else flush();
    }
    flush();
    std::vector<long long> nums;
    ExtractBytecodeNumbers(decoded, nums);
    for (long long v : nums) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%lld", v);
        out += buf;
        out.push_back('\n');
    }
    if (out.empty()) LRET(tvNil());
    PushString(out);
    return 1;
}

int __fastcall fn_getscriptclosure(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst)) LRET(tvNil());
    std::string raw, decoded, err;
    if (!ReadRawScriptBytecode(inst, raw) || !DecodeScriptBytecode(raw, decoded, err)) LRET(tvNil());

    std::vector<TValue> envRes;
    if (!CallHelper("make_script_env", { *a, tvObj(g_lua.gt, TT_TABLE) }, envRes) || envRes.empty() || envRes[0].tt != TT_TABLE) {
        LRET(tvNil());
    }
    TValue envTv = envRes[0];

    std::string blob(8 + decoded.size(), '\0');
    uint64_t magic = R::BytecodeMagic;
    memcpy(blob.data(), &magic, 8);
    memcpy(blob.data() + 8, decoded.data(), decoded.size());
    struct Blob { const void* data; size_t size; } bl{ blob.data(), blob.size() };

    uint64_t L = CurL();
    size_t topOff = TopOff();
    uint64_t top = rd64(L + R::L_Stack) + topOff;
    uint64_t base = LBase();
    *(TValue*)top = envTv;
    wr64(L + R::L_Top, top + 16);
    int envIdx = (int)((top - base) / 16) + 1;
    int st = RawLoad((void*)L, &bl, "=getscriptclosure", envIdx);
    uint64_t nt = LTop();
    uint64_t freshTop = rd64(L + R::L_Stack) + topOff;
    TValue closure = tvNil();
    if (st == 0) {
        if (nt >= freshTop + 16) closure = *(TValue*)(nt - 16);
        if (closure.tt == TT_FUNCTION) RewriteLoadedChunkOpcodes(closure);
    }
    SetTop(freshTop);
    if (st == 0 && closure.tt == TT_FUNCTION) {
        PushTV(closure);
        return 1;
    }
    LRET(tvNil());
}

int __fastcall fn_ns_script_is_running(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst)) LRET(tvBool(false));
    uint64_t L = CurL();
    if (L < 0x10000) LRET(tvBool(false));
    uint64_t global = SafePtr(L + 0x20);
    if (global < 0x10000) LRET(tvBool(false));
    uint64_t page = SafePtr(global + 0x1B8);
    int pages = 0;
    bool found = false;
    while (page > 0x10000 && pages < 20000 && !found) {
        uint64_t next = SafePtr(page + 0x8);
        uint32_t pageSize = 0, blockSize = 0;
        if (!SafeMemRead(page + 0x20, &pageSize, 4) || !SafeMemRead(page + 0x24, &blockSize, 4)) break;
        if ((pageSize == 16360 || pageSize == 32744) && blockSize >= 0x80 && blockSize <= 0x200) {
            uint64_t allocSize = (pageSize == 32744) ? 0x8000ULL : 0x4000ULL;
            uint64_t count = (allocSize - 0x40) / blockSize;
            for (uint64_t i = 0; i < count; ++i) {
                uint64_t b = page + 0x40 + i * blockSize;
                uint8_t head[0x28];
                if (!SafeMemRead(b, head, sizeof(head))) continue;
                if (head[0] != TT_THREAD) continue;
                if (SafePtr(b + 0x20) != global) continue;
                uint64_t extra = SafePtr(b + 0x10);
                if (extra < 0x10000) continue;
                if (SafePtr(extra + 0x90) == inst) { found = true; break; }
            }
        }
        page = next;
        pages++;
    }
    LRET(tvBool(found));
}

int __fastcall fn_getsenv(void*) {
    TValue* a = Arg(1);
    uint64_t inst = 0;
    if (!a || !ResolveInstance(*a, inst)) LRET(tvNil());
    uint64_t env = FindThreadEnvironment(inst);
    if (!env) LRET(tvNil());
    LRET(tvObj(env, TT_TABLE));
}
