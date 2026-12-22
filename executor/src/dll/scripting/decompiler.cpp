#include "decompiler.hpp"
#include "decompiler_bytecode.hpp"
#include "decompiler_source.hpp"
#include "../vm/lua.hpp"
#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

// LBC tags (kept local so the parser also understands blobs produced by newer
// compilers than the bundled header copy).
enum : uint8_t {
    BC_CONST_NIL = 0,
    BC_CONST_BOOLEAN = 1,
    BC_CONST_NUMBER = 2,
    BC_CONST_STRING = 3,
    BC_CONST_IMPORT = 4,
    BC_CONST_TABLE = 5,
    BC_CONST_CLOSURE = 6,
    BC_CONST_VECTOR = 7,
    BC_CONST_TABLE_WITH_CONSTANTS = 8,
    BC_CONST_INTEGER = 9,
    BC_CONST_CLASS_SHAPE = 10,
    BC_CONST_VECTORD = 11,
};

struct BcReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool Ok(size_t n = 1) const { return n <= size && pos <= size - n; }
    uint8_t U8() { return Ok() ? data[pos++] : 0; }
    uint32_t U32() {
        if (!Ok(4)) { pos = size; return 0; }
        uint32_t v = 0;
        memcpy(&v, data + pos, 4);
        pos += 4;
        return v;
    }
    int32_t I32() { return (int32_t)U32(); }
    float F32() {
        if (!Ok(4)) { pos = size; return 0; }
        float v = 0;
        memcpy(&v, data + pos, 4);
        pos += 4;
        return v;
    }
    double F64() {
        if (!Ok(8)) { pos = size; return 0; }
        double v = 0;
        memcpy(&v, data + pos, 8);
        pos += 8;
        return v;
    }
    uint64_t VarInt() {
        uint64_t r = 0;
        int shift = 0;
        while (Ok()) {
            uint8_t c = data[pos++];
            if (shift < 64) r |= (uint64_t)(c & 0x7F) << shift;
            if (!(c & 0x80)) break;
            shift += 7;
            if (shift > 70) break;
        }
        return r;
    }
    void Skip(size_t n) {
        if (n > size - (pos <= size ? pos : size)) pos = size;
        else pos += n;
    }
    std::string Str(size_t n) {
        if (!Ok(n)) { pos = size; return std::string(); }
        std::string s((const char*)data + pos, n);
        pos += n;
        return s;
    }
};

struct BcConstant {
    uint8_t type = BC_CONST_NIL;
    bool boolean = false;
    double number = 0;
    uint64_t integer = 0;
    bool integerNeg = false;
    uint32_t stringRef = 0;
    uint32_t importId = 0;
    uint32_t closureId = 0;
    float vf[4] = {};
    double vd[4] = {};
    std::vector<uint32_t> keys;
    std::vector<std::pair<uint32_t, int32_t>> tableValues;
    uint32_t classNameRef = 0;
    std::vector<uint32_t> propNames;
    std::vector<uint32_t> methodNames;
};

struct BcLocal {
    uint32_t nameRef = 0;
    uint32_t startPc = 0;
    uint32_t endPc = 0;
    uint8_t reg = 0;
};

struct BcProto {
    uint8_t maxStack = 0;
    uint8_t numParams = 0;
    uint8_t numUpvalues = 0;
    uint8_t isVararg = 0;
    uint8_t flags = 0;
    std::vector<uint32_t> code;
    std::vector<BcConstant> constants;
    std::vector<uint32_t> children;
    uint32_t lineDefined = 0;
    uint32_t debugNameRef = 0;
    std::vector<int32_t> lines;
    std::vector<BcLocal> locals;
    std::vector<uint32_t> upvalueNames;
    std::vector<uint32_t> feedbackPcs;
    uint64_t cost = 0;
    bool hasCost = false;
};

struct BcChunk {
    uint8_t version = 0;
    uint8_t typesVersion = 0;
    std::vector<std::string> strings;
    std::vector<BcProto> protos;
    uint32_t mainFunction = 0;
};

const char* kOpNames[] = {
    "NOP", "BREAK", "LOADNIL", "LOADB", "LOADN", "LOADK", "MOVE", "GETGLOBAL", "SETGLOBAL", "GETUPVAL",
    "SETUPVAL", "CLOSEUPVALS", "GETIMPORT", "GETTABLE", "SETTABLE", "GETTABLEKS", "SETTABLEKS", "GETTABLEN",
    "SETTABLEN", "NEWCLOSURE", "NAMECALL", "CALL", "RETURN", "JUMP", "JUMPBACK", "JUMPIF", "JUMPIFNOT",
    "JUMPIFEQ", "JUMPIFLE", "JUMPIFLT", "JUMPIFNOTEQ", "JUMPIFNOTLE", "JUMPIFNOTLT", "ADD", "SUB", "MUL",
    "DIV", "MOD", "POW", "ADDK", "SUBK", "MULK", "DIVK", "MODK", "POWK", "AND", "OR", "ANDK", "ORK", "CONCAT",
    "NOT", "MINUS", "LENGTH", "NEWTABLE", "DUPTABLE", "SETLIST", "FORNPREP", "FORNLOOP", "FORGLOOP",
    "FORGPREP_INEXT", "FASTCALL3", "FORGPREP_NEXT", "NATIVECALL", "GETVARARGS", "DUPCLOSURE", "PREPVARARGS",
    "LOADKX", "JUMPX", "FASTCALL", "COVERAGE", "CAPTURE", "SUBRK", "DIVRK", "FASTCALL1", "FASTCALL2",
    "FASTCALL2K", "FORGPREP", "JUMPXEQKNIL", "JUMPXEQKB", "JUMPXEQKN", "JUMPXEQKS", "IDIV", "IDIVK",
    "GETUDATAKS", "SETUDATAKS", "NAMECALLUDATA", "NEWCLASSMEMBER", "CALLFB", "CMPPROTO", "NEWCLASS",
};

const char* OpName(int op) {
    if (op >= 0 && op < (int)(sizeof(kOpNames) / sizeof(kOpNames[0]))) return kOpNames[op];
    return nullptr;
}

int RawToCanonical(uint8_t raw) {
    // Engine bytecode ops are serialized as canonical*227 and mapped through
    // the client's opcode lookup table on load. Build the reverse map from
    // that table when it is available so shifted client builds still decode.
    static int table[256];
    static bool init = false;
    if (!init) {
        init = true;
        for (int i = 0; i < 256; ++i) table[i] = -1;
        if (g_exe) {
            const volatile uint8_t* lookup = nullptr;
            __try {
                lookup = (const volatile uint8_t*)(g_exe + R::OpcodeLookup);
                int rev[256];
                for (int i = 0; i < 256; ++i) rev[i] = -1;
                for (int v = 0; v < (int)LOP__COUNT; ++v) {
                    uint8_t encoded = (uint8_t)((uint32_t)v * 227u);
                    uint8_t internal = lookup[encoded];
                    rev[internal & 0xFF] = v;
                }
                for (int rawByte = 0; rawByte < 256; ++rawByte) {
                    uint8_t internal = lookup[rawByte];
                    if (rev[internal & 0xFF] >= 0) table[rawByte] = rev[internal & 0xFF];
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        for (int i = 0; i < 256; ++i) {
            if (table[i] < 0) {
                int v = (i * 203) & 0xFF;
                if (v < (int)LOP__COUNT) table[i] = v;
            }
        }
    }
    int op = table[raw & 0xFF];
    if (op < 0) op = (int)(((uint32_t)raw * 203u) & 0xFFu);
    return op;
}

int OpLength(int op) {
    if (op < 0 || op >= (int)LOP__COUNT) return 1;
    // Production bytecode does not emit the experimental class opcodes; the
    // client's slot at LOP_NEWCLASS is a single-word instruction.
    if (op == LOP_NEWCLASS) return 1;
    int len = Luau::getOpLength((LuauOpcode)op);
    return len < 1 ? 1 : len;
}

std::string Quote(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7F) {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\%03u", (unsigned)c);
                out += buf;
            } else {
                out.push_back((char)c);
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

std::string NumberRepr(double v) {
    if (std::isnan(v)) return "0/0";
    if (std::isinf(v)) return v < 0 ? "-1e9999" : "1e9999";
    if (v == 0) return std::signbit(v) ? "-0" : "0";
    if (std::floor(v) == v && std::fabs(v) < 9007199254740992.0) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%.0f", v);
        return buf;
    }
    char buf[40];
    snprintf(buf, sizeof(buf), "%.17g", v);
    return buf;
}

const std::string& ChunkString(const BcChunk& chunk, uint32_t ref) {
    static const std::string kEmpty;
    if (ref == 0 || ref > chunk.strings.size()) return kEmpty;
    return chunk.strings[(size_t)ref - 1];
}

std::string ProtoLabel(const BcChunk& chunk, uint32_t id) {
    if (id >= chunk.protos.size()) return "proto" + std::to_string(id);
    const BcProto& p = chunk.protos[id];
    const std::string& dbg = ChunkString(chunk, p.debugNameRef);
    std::string label = "proto" + std::to_string(id);
    if (!dbg.empty()) label += "(" + Quote(dbg) + ")";
    return label;
}

std::string ConstRepr(const BcChunk& chunk, const BcProto& proto, uint32_t index, int depth);

std::string ImportRepr(const BcChunk& chunk, const BcProto& proto, uint32_t importId) {
    int count = (int)(importId >> 30);
    if (count <= 0 || count > 3) {
        char buf[32];
        snprintf(buf, sizeof(buf), "import#%08X", importId);
        return buf;
    }
    std::string path;
    for (int i = 0; i < count; ++i) {
        uint32_t id = 0;
        if (i == 0) id = (importId >> 20) & 1023u;
        else if (i == 1) id = (importId >> 10) & 1023u;
        else id = importId & 1023u;
        std::string part;
        if (id < proto.constants.size() && proto.constants[id].type == BC_CONST_STRING) {
            part = ChunkString(chunk, proto.constants[id].stringRef);
        }
        if (part.empty()) {
            char buf[24];
            snprintf(buf, sizeof(buf), "K%u", id);
            part = buf;
        }
        if (!path.empty()) path.push_back('.');
        path += part;
    }
    return path;
}

std::string ConstRepr(const BcChunk& chunk, const BcProto& proto, uint32_t index, int depth) {
    if (index >= proto.constants.size()) return "K?" + std::to_string(index);
    if (depth > 8) return "...";
    const BcConstant& c = proto.constants[index];
    switch (c.type) {
    case BC_CONST_NIL: return "nil";
    case BC_CONST_BOOLEAN: return c.boolean ? "true" : "false";
    case BC_CONST_NUMBER: return NumberRepr(c.number);
    case BC_CONST_INTEGER: {
        if (c.integerNeg) {
            uint64_t mag = c.integer;
            if (mag == 0) return "0LL";
            return "-" + std::to_string(mag) + "LL";
        }
        return std::to_string(c.integer) + "LL";
    }
    case BC_CONST_STRING: return Quote(ChunkString(chunk, c.stringRef));
    case BC_CONST_IMPORT: return ImportRepr(chunk, proto, c.importId);
    case BC_CONST_CLOSURE: return "function<" + ProtoLabel(chunk, c.closureId) + ">";
    case BC_CONST_VECTOR: {
        char buf[128];
        snprintf(buf, sizeof(buf), "<%g, %g, %g, %g>", (double)c.vf[0], (double)c.vf[1], (double)c.vf[2], (double)c.vf[3]);
        return buf;
    }
    case BC_CONST_VECTORD: {
        char buf[192];
        snprintf(buf, sizeof(buf), "<%g, %g, %g, %g>", c.vd[0], c.vd[1], c.vd[2], c.vd[3]);
        return buf;
    }
    case BC_CONST_TABLE: {
        std::string s = "{";
        for (size_t i = 0; i < c.keys.size(); ++i) {
            if (i) s += ", ";
            s += Quote(ChunkString(chunk, c.keys[i]));
        }
        s += "}";
        return s;
    }
    case BC_CONST_TABLE_WITH_CONSTANTS: {
        std::string s = "{";
        for (size_t i = 0; i < c.keys.size(); ++i) {
            if (i) s += ", ";
            s += Quote(ChunkString(chunk, c.keys[i]));
            s += " = ";
            int32_t ci = i < c.tableValues.size() ? c.tableValues[i].second : -1;
            if (ci >= 0) s += ConstRepr(chunk, proto, (uint32_t)ci, depth + 1);
            else s += "?";
        }
        s += "}";
        return s;
    }
    case BC_CONST_CLASS_SHAPE: {
        std::string s = "class<" + Quote(ChunkString(chunk, c.classNameRef)) + ">{";
        for (size_t i = 0; i < c.propNames.size(); ++i) {
            if (i) s += ", ";
            s += Quote(ChunkString(chunk, c.propNames[i]));
        }
        if (!c.propNames.empty() && !c.methodNames.empty()) s += "; ";
        for (size_t i = 0; i < c.methodNames.size(); ++i) {
            if (i) s += ", ";
            s += Quote(ChunkString(chunk, c.methodNames[i]));
        }
        s += "}";
        return s;
    }
    default: {
        char buf[40];
        snprintf(buf, sizeof(buf), "<const type %u>", (unsigned)c.type);
        return buf;
    }
    }
}

bool ParseChunk(const std::string& blob, BcChunk& chunk, std::string& err) {
    if (blob.size() < 2) {
        err = "bytecode blob too small";
        return false;
    }
    BcReader r{(const uint8_t*)blob.data(), blob.size(), 0};
    chunk = BcChunk{};
    chunk.version = r.U8();
    chunk.typesVersion = r.U8();
    if (chunk.version == 0 || chunk.version > 30) {
        err = "unsupported bytecode version " + std::to_string((int)chunk.version);
        return false;
    }
    uint64_t stringCount = r.VarInt();
    if (stringCount > 1000000 || !r.Ok(0)) {
        err = "invalid string table";
        return false;
    }
    chunk.strings.reserve((size_t)stringCount);
    for (uint64_t i = 0; i < stringCount; ++i) {
        uint64_t len = r.VarInt();
        if (len > 16 * 1024 * 1024 || len > blob.size() - (r.pos <= blob.size() ? r.pos : blob.size())) {
            err = "truncated string table";
            return false;
        }
        chunk.strings.push_back(r.Str((size_t)len));
    }
    if (chunk.typesVersion >= 3) {
        while (r.Ok()) {
            uint8_t tag = r.U8();
            if (tag == 0) break;
            r.VarInt();
        }
    }
    uint64_t functionCount = r.VarInt();
    if (functionCount > 500000) {
        err = "invalid function count";
        return false;
    }
    chunk.protos.reserve((size_t)functionCount);
    for (uint64_t fi = 0; fi < functionCount; ++fi) {
        size_t protoEnd = blob.size();
        bool hasSize = chunk.version >= 12;
        if (hasSize) {
            uint64_t psize = r.VarInt();
            if (psize > blob.size() - (r.pos <= blob.size() ? r.pos : blob.size())) {
                err = "truncated proto " + std::to_string(fi);
                return false;
            }
            protoEnd = r.pos + (size_t)psize;
        }
        BcProto p;
        p.maxStack = r.U8();
        p.numParams = r.U8();
        p.numUpvalues = r.U8();
        p.isVararg = r.U8();
        p.flags = chunk.version >= 4 ? r.U8() : 0;
        if (chunk.version >= 4) {
            uint64_t tiSize = r.VarInt();
            if (tiSize > blob.size() - (r.pos <= blob.size() ? r.pos : blob.size())) {
                err = "truncated type info";
                return false;
            }
            r.Skip((size_t)tiSize);
        }
        uint64_t insnCount = r.VarInt();
        if (insnCount > 0x2000000u || insnCount * 4 > blob.size() - (r.pos <= blob.size() ? r.pos : blob.size())) {
            err = "invalid instruction count";
            return false;
        }
        p.code.resize((size_t)insnCount);
        for (uint64_t i = 0; i < insnCount; ++i) p.code[(size_t)i] = r.U32();
        uint64_t constCount = r.VarInt();
        if (constCount > 0x100000u) {
            err = "invalid constant count";
            return false;
        }
        p.constants.reserve((size_t)constCount);
        for (uint64_t ci = 0; ci < constCount; ++ci) {
            BcConstant c;
            c.type = r.U8();
            switch (c.type) {
            case BC_CONST_NIL:
                break;
            case BC_CONST_BOOLEAN:
                c.boolean = r.U8() != 0;
                break;
            case BC_CONST_NUMBER:
                c.number = r.F64();
                break;
            case BC_CONST_INTEGER: {
                uint8_t neg = r.U8();
                uint64_t mag = r.VarInt();
                c.integerNeg = neg != 0;
                if (c.integerNeg && mag > 0) {
                    // stored as two's complement magnitude (neg flag + (~v)+1)
                    c.integer = mag;
                } else {
                    c.integer = mag;
                }
                break;
            }
            case BC_CONST_STRING:
                c.stringRef = (uint32_t)r.VarInt();
                break;
            case BC_CONST_IMPORT:
                c.importId = r.U32();
                break;
            case BC_CONST_TABLE: {
                uint64_t n = r.VarInt();
                if (n > 100000) { err = "invalid table constant"; return false; }
                c.keys.reserve((size_t)n);
                for (uint64_t k = 0; k < n; ++k) c.keys.push_back((uint32_t)r.VarInt());
                break;
            }
            case BC_CONST_TABLE_WITH_CONSTANTS: {
                uint64_t n = r.VarInt();
                if (n > 100000) { err = "invalid table constant"; return false; }
                c.keys.reserve((size_t)n);
                c.tableValues.reserve((size_t)n);
                for (uint64_t k = 0; k < n; ++k) {
                    uint32_t key = (uint32_t)r.VarInt();
                    int32_t val = r.I32();
                    c.keys.push_back(key);
                    c.tableValues.push_back({ key, val });
                }
                break;
            }
            case BC_CONST_CLOSURE:
                c.closureId = (uint32_t)r.VarInt();
                break;
            case BC_CONST_VECTOR:
                for (int k = 0; k < 4; ++k) c.vf[k] = r.F32();
                break;
            case BC_CONST_VECTORD:
                for (int k = 0; k < 4; ++k) c.vd[k] = r.F64();
                break;
            case BC_CONST_CLASS_SHAPE: {
                c.classNameRef = (uint32_t)r.VarInt();
                uint64_t pn = r.VarInt();
                uint64_t mn = r.VarInt();
                if (pn + mn > 100000) { err = "invalid class shape"; return false; }
                for (uint64_t k = 0; k < pn; ++k) c.propNames.push_back((uint32_t)r.VarInt());
                for (uint64_t k = 0; k < mn; ++k) c.methodNames.push_back((uint32_t)r.VarInt());
                break;
            }
            default:
                err = "unknown constant tag " + std::to_string((int)c.type) + " in proto " + std::to_string(fi);
                return false;
            }
            if (r.pos > protoEnd) {
                err = "constant data overran proto";
                return false;
            }
            p.constants.push_back(std::move(c));
        }
        uint64_t childCount = r.VarInt();
        if (childCount > 500000) { err = "invalid child proto count"; return false; }
        p.children.reserve((size_t)childCount);
        for (uint64_t i = 0; i < childCount; ++i) p.children.push_back((uint32_t)r.VarInt());
        if (chunk.version >= 2) p.lineDefined = (uint32_t)r.VarInt();
        p.debugNameRef = (uint32_t)r.VarInt();
        uint8_t hasLines = r.U8();
        if (hasLines) {
            uint8_t logSpan = r.U8();
            if (logSpan > 30) logSpan = 30;
            size_t span = (size_t)1 << logSpan;
            if (!r.Ok((size_t)insnCount)) {
                err = "truncated line info";
                return false;
            }
            p.lines.resize((size_t)insnCount);
            std::vector<uint8_t> deltas((size_t)insnCount);
            for (uint64_t i = 0; i < insnCount; ++i) deltas[(size_t)i] = r.U8();
            size_t baselineCount = (size_t)((insnCount + span - 1) / span);
            std::vector<int32_t> baselines(baselineCount);
            for (size_t i = 0; i < baselineCount; ++i) baselines[i] = r.I32();
            uint8_t last = 0;
            for (uint64_t i = 0; i < insnCount; ++i) {
                last = (uint8_t)(last + deltas[(size_t)i]);
                int32_t base = baselines[(size_t)i / span];
                p.lines[(size_t)i] = base + (int32_t)last;
            }
        }
        uint8_t hasDbg = r.U8();
        if (hasDbg) {
            uint64_t localCount = r.VarInt();
            if (localCount > 1000000) { err = "invalid local count"; return false; }
            p.locals.reserve((size_t)localCount);
            for (uint64_t i = 0; i < localCount; ++i) {
                BcLocal l;
                l.nameRef = (uint32_t)r.VarInt();
                l.startPc = (uint32_t)r.VarInt();
                l.endPc = (uint32_t)r.VarInt();
                l.reg = r.U8();
                p.locals.push_back(l);
            }
            uint64_t upCount = r.VarInt();
            if (upCount > 1000000) { err = "invalid upvalue count"; return false; }
            p.upvalueNames.reserve((size_t)upCount);
            for (uint64_t i = 0; i < upCount; ++i) p.upvalueNames.push_back((uint32_t)r.VarInt());
        }
        if (chunk.version >= 11) {
            uint64_t fbCount = r.VarInt();
            if (fbCount > 1000000) { err = "invalid feedback count"; return false; }
            p.feedbackPcs.reserve((size_t)fbCount);
            for (uint64_t i = 0; i < fbCount; ++i) {
                uint8_t kind = r.U8();
                uint64_t pc = r.VarInt();
                (void)kind;
                p.feedbackPcs.push_back((uint32_t)pc);
            }
        }
        if (chunk.version >= 12 && (p.flags & 8) && r.pos < protoEnd) {
            p.hasCost = true;
            p.cost = r.VarInt();
        }
        if (hasSize) r.pos = protoEnd;
        chunk.protos.push_back(std::move(p));
    }
    chunk.mainFunction = (uint32_t)r.VarInt();
    if (chunk.protos.empty()) {
        err = "bytecode contains no protos";
        return false;
    }
    return true;
}

std::string BranchTarget(int32_t pc, int32_t offset) {
    int64_t target = (int64_t)pc + (int64_t)offset + 1;
    if (target < 0) target = 0;
    return "@" + std::to_string(target);
}

std::string InstructionRepr(const BcChunk& chunk, const BcProto& p, size_t pc, uint32_t word, uint32_t aux, bool hasAux) {
    int raw = (int)(word & 0xFF);
    int op = RawToCanonical((uint8_t)raw);
    const char* opName = OpName(op);
    const char* name = opName ? opName : nullptr;
    int A = (int)((word >> 8) & 0xFF);
    int B = (int)((word >> 16) & 0xFF);
    int C = (int)((word >> 24) & 0xFF);
    int D = (int)(int16_t)((word >> 16) & 0xFFFF);
    int E = (int)((int32_t)word >> 8);

    char head[160];
    snprintf(head, sizeof(head), "pc%-4zu %s", pc, name ? name : ("OP_" + std::to_string(op)).c_str());
    std::string out = head;
    char args[256];
    auto k = [&](uint32_t idx) -> std::string { return ConstRepr(chunk, p, idx, 0); };
    auto strK = [&](uint32_t idx) -> std::string {
        if (idx >= p.constants.size()) return "K?" + std::to_string(idx);
        const BcConstant& c = p.constants[idx];
        if (c.type == BC_CONST_STRING) return Quote(ChunkString(chunk, c.stringRef));
        return k(idx);
    };

    if (!opName) {
        snprintf(args, sizeof(args), " A=%d B=%d C=%d D=%d", A, B, C, D);
        out += args;
        return out;
    }

    switch ((LuauOpcode)op) {
    case LOP_LOADNIL:
        snprintf(args, sizeof(args), " R%d..R%d", A, A + B);
        out += args;
        break;
    case LOP_LOADB:
        snprintf(args, sizeof(args), " R%d = %s (skip %d)", A, B ? "true" : "false", C);
        out += args;
        break;
    case LOP_LOADN:
        snprintf(args, sizeof(args), " R%d = %d", A, D);
        out += args;
        break;
    case LOP_LOADK:
        out += " R" + std::to_string(A) + " = " + k((uint32_t)D);
        break;
    case LOP_LOADKX:
        out += " R" + std::to_string(A) + " = " + k(aux);
        break;
    case LOP_MOVE:
        snprintf(args, sizeof(args), " R%d = R%d", A, B);
        out += args;
        break;
    case LOP_GETGLOBAL:
        out += " R" + std::to_string(A) + " = _ENV." + strK(aux);
        break;
    case LOP_SETGLOBAL:
        out += " _ENV." + strK(aux) + " = R" + std::to_string(A);
        break;
    case LOP_GETUPVAL:
        snprintf(args, sizeof(args), " R%d = U%d", A, B);
        out += args;
        break;
    case LOP_SETUPVAL:
        snprintf(args, sizeof(args), " U%d = R%d", B, A);
        out += args;
        break;
    case LOP_CLOSEUPVALS:
        snprintf(args, sizeof(args), " >= R%d", A);
        out += args;
        break;
    case LOP_GETIMPORT: {
        uint32_t iid = aux;
        if ((uint32_t)D < p.constants.size() && p.constants[(uint32_t)D].type == BC_CONST_IMPORT)
            iid = p.constants[(uint32_t)D].importId;
        out += " R" + std::to_string(A) + " = " + ImportRepr(chunk, p, iid);
        break;
    }
    case LOP_GETTABLE:
        snprintf(args, sizeof(args), " R%d = R%d[R%d]", A, B, C);
        out += args;
        break;
    case LOP_SETTABLE:
        snprintf(args, sizeof(args), " R%d[R%d] = R%d", B, C, A);
        out += args;
        break;
    case LOP_GETTABLEKS:
        out += " R" + std::to_string(A) + " = R" + std::to_string(B) + "." + strK(aux);
        break;
    case LOP_SETTABLEKS:
        out += " R" + std::to_string(B) + "." + strK(aux) + " = R" + std::to_string(A);
        break;
    case LOP_GETTABLEN:
        snprintf(args, sizeof(args), " R%d = R%d[%d]", A, B, C + 1);
        out += args;
        break;
    case LOP_SETTABLEN:
        snprintf(args, sizeof(args), " R%d[%d] = R%d", B, C + 1, A);
        out += args;
        break;
    case LOP_NEWCLOSURE:
        out += " R" + std::to_string(A) + " = closure<" + ProtoLabel(chunk, (uint32_t)D) + ">";
        break;
    case LOP_DUPCLOSURE:
        out += " R" + std::to_string(A) + " = " + k((uint32_t)D);
        break;
    case LOP_NAMECALL:
        out += " R" + std::to_string(A) + " = R" + std::to_string(B) + ":" + strK(aux);
        break;
    case LOP_CALL: {
        char buf[96];
        int nargs = B > 0 ? B - 1 : -1;
        int nres = C > 0 ? C - 1 : -1;
        snprintf(buf, sizeof(buf), " R%d(%s) -> %s", A,
                 nargs < 0 ? "..." : std::to_string(nargs).c_str(),
                 nres < 0 ? "..." : (std::to_string(nres) + " results").c_str());
        out += buf;
        if (nargs >= 0) {
            char more[128];
            snprintf(more, sizeof(more), " (R%d..R%d)", A + 1, A + nargs);
            out += more;
        }
        break;
    }
    case LOP_CALLFB: {
        char buf[128];
        int nargs = B > 0 ? B - 1 : -1;
        int nres = C > 0 ? C - 1 : -1;
        snprintf(buf, sizeof(buf), " R%d(%s) -> %s [fbSlot=%u]", A,
                 nargs < 0 ? "..." : std::to_string(nargs).c_str(),
                 nres < 0 ? "..." : (std::to_string(nres) + " results").c_str(), aux);
        out += buf;
        break;
    }
    case LOP_RETURN: {
        char buf[96];
        if (B == 0) snprintf(buf, sizeof(buf), " return R%d..top", A);
        else if (B == 1) snprintf(buf, sizeof(buf), " return");
        else if (B == 2) snprintf(buf, sizeof(buf), " return R%d", A);
        else snprintf(buf, sizeof(buf), " return R%d..R%d", A, A + B - 2);
        out += buf;
        break;
    }
    case LOP_JUMP:
    case LOP_JUMPBACK:
        out += " -> " + BranchTarget((int32_t)pc, D);
        break;
    case LOP_JUMPX:
        out += " -> " + BranchTarget((int32_t)pc, E);
        break;
    case LOP_JUMPIF:
        out += " if R" + std::to_string(A) + " then goto " + BranchTarget((int32_t)pc, D);
        break;
    case LOP_JUMPIFNOT:
        out += " if not R" + std::to_string(A) + " then goto " + BranchTarget((int32_t)pc, D);
        break;
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT: {
        static const char* cmp[] = { "==", "<=", "<", "~=", ">", ">=" };
        int ci = op - (int)LOP_JUMPIFEQ;
        snprintf(args, sizeof(args), " R%d %s R%d then goto ", A, ci >= 0 && ci < 6 ? cmp[ci] : "?", (int)aux);
        out += args;
        out += BranchTarget((int32_t)pc, D);
        break;
    }
    case LOP_JUMPXEQKNIL:
        snprintf(args, sizeof(args), " R%d == nil%s then goto ", A, (aux >> 31) ? " (not)" : "");
        out += args;
        out += BranchTarget((int32_t)pc, D);
        break;
    case LOP_JUMPXEQKB:
        snprintf(args, sizeof(args), " R%d == %s%s then goto ", A, (aux & 1) ? "true" : "false", (aux >> 31) ? " (not)" : "");
        out += args;
        out += BranchTarget((int32_t)pc, D);
        break;
    case LOP_JUMPXEQKN:
        snprintf(args, sizeof(args), " R%d == %s%s then goto ", A, k(aux & 0xFFFFFFu).c_str(), (aux >> 31) ? " (not)" : "");
        out += args;
        out += BranchTarget((int32_t)pc, D);
        break;
    case LOP_JUMPXEQKS:
        snprintf(args, sizeof(args), " R%d == %s%s then goto ", A, strK(aux & 0xFFFFFFu).c_str(), (aux >> 31) ? " (not)" : "");
        out += args;
        out += BranchTarget((int32_t)pc, D);
        break;
    case LOP_ADD:
    case LOP_SUB:
    case LOP_MUL:
    case LOP_DIV:
    case LOP_MOD:
    case LOP_POW:
    case LOP_IDIV:
    case LOP_AND:
    case LOP_OR:
    case LOP_CONCAT: {
        static const char* syms[] = { "+", "-", "*", "/", "%", "^", "//", "and", "or", ".." };
        int idx = 0;
        if (op >= LOP_ADD && op <= LOP_POW) idx = op - LOP_ADD;
        else if (op == LOP_IDIV) idx = 6;
        else if (op == LOP_AND) idx = 7;
        else if (op == LOP_OR) idx = 8;
        else idx = 9;
        if (op == LOP_CONCAT)
            snprintf(args, sizeof(args), " R%d = R%d .. R%d", A, B, C);
        else
            snprintf(args, sizeof(args), " R%d = R%d %s R%d", A, B, syms[idx], C);
        out += args;
        break;
    }
    case LOP_ADDK:
    case LOP_SUBK:
    case LOP_MULK:
    case LOP_DIVK:
    case LOP_MODK:
    case LOP_POWK:
    case LOP_IDIVK:
    case LOP_ANDK:
    case LOP_ORK: {
        static const char* syms[] = { "+", "-", "*", "/", "%", "^", "//", "and", "or" };
        int idx = 0;
        if (op >= LOP_ADDK && op <= LOP_POWK) idx = op - LOP_ADDK;
        else if (op == LOP_IDIVK) idx = 6;
        else if (op == LOP_ANDK) idx = 7;
        else idx = 8;
        out += " R" + std::to_string(A) + " = R" + std::to_string(B) + " " + syms[idx] + " " + k((uint32_t)C);
        break;
    }
    case LOP_SUBRK:
    case LOP_DIVRK:
        out += " R" + std::to_string(A) + " = " + k((uint32_t)B) + (op == LOP_SUBRK ? " - " : " / ") + "R" + std::to_string(C);
        break;
    case LOP_NOT:
    case LOP_MINUS:
    case LOP_LENGTH: {
        const char* sym = op == LOP_NOT ? "not " : (op == LOP_MINUS ? "-" : "#");
        snprintf(args, sizeof(args), " R%d = %sR%d", A, sym, B);
        out += args;
        break;
    }
    case LOP_NEWTABLE:
        snprintf(args, sizeof(args), " R%d = {} (hash%u, array%u)", A, 1u << (B ? B - 1 : 0), aux);
        out += args;
        break;
    case LOP_DUPTABLE:
        out += " R" + std::to_string(A) + " = " + k((uint32_t)D);
        break;
    case LOP_SETLIST:
        snprintf(args, sizeof(args), " R%d[%u..] = R%d..R%d", A, aux, B, C > 0 ? B + C - 2 : B);
        out += args;
        break;
    case LOP_FORNPREP:
    case LOP_FORNLOOP:
        out += " R" + std::to_string(A) + " -> " + BranchTarget((int32_t)pc, D);
        break;
    case LOP_FORGPREP:
    case LOP_FORGPREP_INEXT:
    case LOP_FORGPREP_NEXT:
        out += " R" + std::to_string(A) + " -> " + BranchTarget((int32_t)pc, D);
        break;
    case LOP_FORGLOOP:
        out += " R" + std::to_string(A) + " vars=" + std::to_string(aux & 0xFF) + (aux & 0x80000000u ? " ipairs" : "") + " -> " + BranchTarget((int32_t)pc, D);
        break;
    case LOP_GETVARARGS:
        snprintf(args, sizeof(args), " R%d.. (%s)", A, B == 0 ? "all" : std::to_string(B - 1).c_str());
        out += args;
        break;
    case LOP_PREPVARARGS:
        snprintf(args, sizeof(args), " nparams=%d", A);
        out += args;
        break;
    case LOP_CAPTURE: {
        const char* kinds[] = { "VAL", "REF", "UPVAL" };
        snprintf(args, sizeof(args), " %s R%d", A >= 0 && A < 3 ? kinds[A] : "?", B);
        out += args;
        break;
    }
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
        snprintf(args, sizeof(args), " builtin=%d B=%d C=%d AUX=0x%X", A, B, C, aux);
        out += args;
        break;
    case LOP_COVERAGE:
        out += " count=" + std::to_string(E);
        break;
    case LOP_NOP:
    case LOP_BREAK:
        break;
    default:
        snprintf(args, sizeof(args), " A=%d B=%d C=%d D=%d%s", A, B, C, D, hasAux ? " (aux)" : "");
        out += args;
        break;
    }
    if (hasAux) {
        char tail[64];
        snprintf(tail, sizeof(tail), "     ; aux=0x%08X", aux);
        out += tail;
    }
    return out;
}

std::string DecompileChunkText(const BcChunk& chunk) {
    std::string out;
    out.reserve(chunk.protos.size() * 512 + 1024);
    out += "-- Decompiled Luau bytecode (version " + std::to_string((int)chunk.version) +
           ", type encoding " + std::to_string((int)chunk.typesVersion) + ", protos " +
           std::to_string(chunk.protos.size()) + ", main proto " + std::to_string(chunk.mainFunction) + ")\n";
    out += "-- String table (" + std::to_string(chunk.strings.size()) + " entries):\n";
    for (size_t i = 0; i < chunk.strings.size(); ++i) {
        out += "--   S" + std::to_string(i + 1) + " = " + Quote(chunk.strings[i]) + "\n";
    }
    out += "\n";

    for (size_t fi = 0; fi < chunk.protos.size(); ++fi) {
        const BcProto& p = chunk.protos[fi];
        const std::string& dbgName = ChunkString(chunk, p.debugNameRef);
        std::string fnName = dbgName.empty() ? ("proto" + std::to_string(fi)) : dbgName;
        bool simpleName = !fnName.empty();
        for (size_t i = 0; simpleName && i < fnName.size(); ++i) {
            unsigned char c = (unsigned char)fnName[i];
            if (!(isalnum(c) || c == '_')) simpleName = false;
        }
        if (!simpleName || (fnName[0] >= '0' && fnName[0] <= '9')) fnName = "proto" + std::to_string(fi);

        out += "-- ===== " + ProtoLabel(chunk, (uint32_t)fi) + " =====\n";
        out += "-- line " + std::to_string(p.lineDefined) + ", params " + std::to_string((int)p.numParams) +
               ", upvalues " + std::to_string((int)p.numUpvalues) + (p.isVararg ? ", vararg" : "") +
               ", maxstack " + std::to_string((int)p.maxStack) + ", flags 0x";
        {
            char fb[8];
            snprintf(fb, sizeof(fb), "%02X", (unsigned)p.flags);
            out += fb;
        }
        if (p.hasCost) out += ", cost " + std::to_string(p.cost);
        out += "\n";
        if (!p.children.empty()) {
            out += "-- child protos:";
            for (uint32_t c : p.children) out += " " + std::to_string(c);
            out += "\n";
        }
        if (!p.upvalueNames.empty()) {
            out += "-- upvalues:";
            for (size_t i = 0; i < p.upvalueNames.size(); ++i) {
                out += " U" + std::to_string(i) + "=" + Quote(ChunkString(chunk, p.upvalueNames[i]));
            }
            out += "\n";
        }
        if (!p.locals.empty()) {
            out += "-- locals:";
            for (const BcLocal& l : p.locals) {
                out += " " + Quote(ChunkString(chunk, l.nameRef)) + "@R" + std::to_string((int)l.reg) +
                       "[" + std::to_string(l.startPc) + ".." + std::to_string(l.endPc) + "]";
            }
            out += "\n";
        }
        if (!p.constants.empty()) {
            out += "-- constants:\n";
            for (size_t ci = 0; ci < p.constants.size(); ++ci) {
                out += "--   K" + std::to_string(ci) + " = " + ConstRepr(chunk, p, (uint32_t)ci, 0) + "\n";
            }
        }
        if (!p.feedbackPcs.empty()) {
            out += "-- feedback slots:";
            for (uint32_t pc : p.feedbackPcs) out += " pc" + std::to_string(pc);
            out += "\n";
        }

        std::string paramList;
        uint32_t named = p.numParams;
        for (uint32_t i = 0; i < named; ++i) {
            if (i) paramList += ", ";
            paramList += "a" + std::to_string(i + 1);
        }
        if (p.isVararg) {
            if (!paramList.empty()) paramList += ", ";
            paramList += "...";
        }
        out += "local function " + fnName + "(" + paramList + ")\n";
        size_t wi = 0;
        while (wi < p.code.size()) {
            uint32_t word = p.code[wi];
            int op = RawToCanonical((uint8_t)(word & 0xFF));
            int len = OpLength(op);
            if (wi + (size_t)len > p.code.size()) len = 1;
            uint32_t aux = len > 1 ? p.code[wi + 1] : 0;
            out += "  -- ";
            out += InstructionRepr(chunk, p, wi, word, aux, len > 1);
            if (!p.lines.empty() && wi < p.lines.size()) {
                out += "    -- line " + std::to_string(p.lines[wi]);
            }
            out += "\n";
            wi += (size_t)len;
        }
        out += "end\n\n";
    }
    return out;
}

} // namespace

static uint8_t ClientOpcodeResolver(uint8_t raw) {
    static uint8_t table[256];
    static bool init = false;
    if (!init) {
        init = true;
        for (int i = 0; i < 256; ++i) table[i] = 255;
        if (g_exe) {
            __try {
                const uint8_t* lookup = (const uint8_t*)(g_exe + R::OpcodeLookup);
                int8_t rev[256];
                for (int i = 0; i < 256; ++i) rev[i] = -1;
                for (int v = 0; v < (int)LOP__COUNT; ++v) {
                    uint8_t encoded = (uint8_t)((uint32_t)v * 227u);
                    uint8_t internal = lookup[encoded];
                    rev[internal] = (int8_t)v;
                }
                for (int rawByte = 0; rawByte < 256; ++rawByte) {
                    uint8_t internal = lookup[rawByte];
                    if (rev[internal] >= 0) table[rawByte] = (uint8_t)rev[internal];
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        for (int i = 0; i < 256; ++i) {
            if (table[i] == 255 && i < (int)LOP__COUNT) table[i] = (uint8_t)i;
        }
    }
    return table[raw];
}

bool DecompileLuauBytecode(const std::string& bytecode, std::string& out, std::string& err) {
    if (bytecode.empty()) {
        err = "empty bytecode";
        return false;
    }
    using namespace Miscellaneous::DecompilerImpl;
    Bytecode::OpcodeResolver = &ClientOpcodeResolver;
    std::vector<Bytecode::Proto> protos;
    uint32_t mainId = 0;
    std::string parseErr;
    if (!Bytecode::Parse(bytecode, false, 1, protos, mainId, parseErr, 24)) {
        err = parseErr.empty() ? "failed to parse bytecode" : parseErr;
        return false;
    }
    try {
        out = Source::Emitter(protos, 4, false).emit(mainId);
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
    return true;
}
