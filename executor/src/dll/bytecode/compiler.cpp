#include "compiler.hpp"
#include <exception>
#include "Luau/Compiler.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Common.h"
LUAU_FASTFLAGVARIABLE(LuauCostModel)
LUAU_FASTFLAGVARIABLE(LuauCallFeedback)
#include "Luau/Bytecode.h"
#include "signer.hpp"

namespace {

class NorthstarEncoder : public Luau::BytecodeEncoder {
public:
    void encode(uint32_t* data, size_t count) override {
        for (size_t i = 0; i < count;) {
            uint8_t op = LUAU_INSN_OP(data[i]);
            data[i] = (uint8_t)(op * 227) | (data[i] & ~0xFFu);
            i += Luau::getOpLength((LuauOpcode)op);
        }
    }
};

} // namespace

bool CompileSource(const std::string& source, std::string& bytecode, std::string& err) {
    try {
        NorthstarEncoder enc;
        Luau::CompileOptions opts;
        opts.optimizationLevel = 1;
        opts.debugLevel = 2; // keep locals/line info while folding constants (UNC debug.getstack/getconstants)
        static const char* globals[] = {"Game","Workspace","game","plugin","script","shared","workspace","_G","_ENV",nullptr};
        opts.mutableGlobals = globals;
        opts.vectorLib = "Vector3"; opts.vectorCtor = "new"; opts.vectorType = "Vector3";
        bytecode = Luau::compile(source, opts, {}, &enc);
        // Bytecode version 0 marks an encoded compile error; signing must not
        // append a trailer to error blobs or the VM's error message includes it.
        if (!bytecode.empty() && (uint8_t)bytecode[0] == 0) return true;
        if (!g_signer.Sign(bytecode)) { err = "bytecode signer not ready"; return false; }
        return true;
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
}
