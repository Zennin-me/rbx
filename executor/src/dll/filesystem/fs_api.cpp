#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../bytecode/compiler.hpp"
#include "filesystem.hpp"
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace {

std::mutex g_fsApiMutex;

int FileResultError(const std::string& err) {
    PushTV(tvNil());
    PushString(err.empty() ? "filesystem error" : err);
    return 2;
}

std::string ReadStringArg(int index) {
    return ArgStr(index);
}

bool IsBlockedWriteExtension(const std::filesystem::path& p) {
    static const wchar_t* const kBlocked[] = {
        L".exe", L".com", L".scr", L".pif", L".cpl", L".msc", L".bat", L".cmd",
        L".ps1", L".psd1", L".vbs", L".vbe", L".js", L".jse", L".wsf", L".wsh",
        L".hta", L".scf", L".lnk", L".zip", L".rar", L".7z", L".cab", L".iso",
        L".img", L".xml", L".msi", L".msp", L".reg", L".inf", L".url",
    };
    std::wstring ext = p.extension().wstring();
    for (auto& c : ext) c = (wchar_t)towlower(c);
    for (const wchar_t* blocked : kBlocked) {
        if (ext == blocked) return true;
    }
    return false;
}

} // namespace

int __fastcall fn_readfile(void*) {
    std::string in = ReadStringArg(1);
    std::string data, err;
    {
        std::lock_guard<std::mutex> lk(g_fsApiMutex);
        std::filesystem::path p;
        if (!ResolvePath(in, p)) return RaiseLuaError("invalid path");
        if (!ReadFileAll(p, data, err))
            return RaiseLuaError(err.empty() ? "file not found" : err.c_str());
    }
    PushString(data);
    return 1;
}

int __fastcall fn_writefile(void*) {
    std::string in = ReadStringArg(1);
    std::string data = ArgIsNil(2) ? std::string() : ArgStr(2);
    std::string err;
    {
        std::lock_guard<std::mutex> lk(g_fsApiMutex);
        std::filesystem::path p;
        if (!ResolvePath(in, p)) return RaiseLuaError("invalid path");
        if (IsBlockedWriteExtension(p)) return RaiseLuaError("file extension is not allowed");
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec)) return RaiseLuaError("path is a folder");
        if (!WriteFileAtomic(p, data, err))
            return RaiseLuaError(("cannot write file: " + err).c_str());
    }
    return 0;
}

int __fastcall fn_appendfile(void*) {
    std::string in = ReadStringArg(1);
    std::string data = ArgIsNil(2) ? std::string() : ArgStr(2);
    std::string err;
    {
        std::lock_guard<std::mutex> lk(g_fsApiMutex);
        std::filesystem::path p;
        if (!ResolvePath(in, p)) return RaiseLuaError("invalid path");
        if (IsBlockedWriteExtension(p)) return RaiseLuaError("file extension is not allowed");
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec)) return RaiseLuaError("path is a folder");
        std::string existing;
        if (std::filesystem::is_regular_file(p, ec)) {
            if (!ReadFileAll(p, existing, err))
                return RaiseLuaError(("cannot read file: " + err).c_str());
        }
        existing += data;
        if (!WriteFileAtomic(p, existing, err))
            return RaiseLuaError(("cannot append file: " + err).c_str());
    }
    return 0;
}

int __fastcall fn_isfile(void*) {
    std::string in = ReadStringArg(1);
    std::lock_guard<std::mutex> lk(g_fsApiMutex);
    std::filesystem::path p;
    if (!ResolvePath(in, p)) LRET(tvBool(false));
    std::error_code ec;
    LRET(tvBool(std::filesystem::is_regular_file(p, ec)));
}

int __fastcall fn_isfolder(void*) {
    std::string in = ReadStringArg(1);
    std::lock_guard<std::mutex> lk(g_fsApiMutex);
    std::filesystem::path p;
    if (!ResolvePath(in, p)) LRET(tvBool(false));
    std::error_code ec;
    LRET(tvBool(std::filesystem::is_directory(p, ec)));
}

int __fastcall fn_makefolder(void*) {
    std::string in = ReadStringArg(1);
    std::lock_guard<std::mutex> lk(g_fsApiMutex);
    std::filesystem::path p;
    if (!ResolvePath(in, p)) return RaiseLuaError("invalid path");
    std::error_code ec;
    if (std::filesystem::is_regular_file(p, ec)) return RaiseLuaError("path is a file");
    std::filesystem::create_directories(p, ec);
    if (ec) return RaiseLuaError("failed to create folder");
    return 0;
}

int __fastcall fn_delfile(void*) {
    std::string in = ReadStringArg(1);
    std::lock_guard<std::mutex> lk(g_fsApiMutex);
    std::filesystem::path p;
    if (!ResolvePath(in, p)) return RaiseLuaError("invalid path");
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) return 0;
    if (std::filesystem::is_directory(p, ec)) return RaiseLuaError("path is a folder");
    std::filesystem::remove(p, ec);
    if (ec) return RaiseLuaError("failed to delete file");
    return 0;
}

int __fastcall fn_delfolder(void*) {
    std::string in = ReadStringArg(1);
    std::lock_guard<std::mutex> lk(g_fsApiMutex);
    std::filesystem::path p;
    if (!ResolvePath(in, p)) return RaiseLuaError("invalid path");
    std::filesystem::path root;
    if (ResolvePath(".", root)) {
        std::wstring a = p.lexically_normal().wstring(), b = root.lexically_normal().wstring();
        std::transform(a.begin(), a.end(), a.begin(), towlower);
        std::transform(b.begin(), b.end(), b.begin(), towlower);
        if (a == b) return RaiseLuaError("cannot delete workspace root");
    }
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) return 0;
    if (std::filesystem::is_regular_file(p, ec)) return RaiseLuaError("path is a file");
    std::filesystem::remove_all(p, ec);
    if (ec) return RaiseLuaError("failed to delete folder");
    return 0;
}

int __fastcall fn_listfiles(void*) {
    std::string in = ReadStringArg(1);
    std::vector<std::string> entries;
    {
        std::lock_guard<std::mutex> lk(g_fsApiMutex);
        std::filesystem::path root, target;
        std::error_code ec;
        std::filesystem::path rootAbs = std::filesystem::weakly_canonical(WorkspaceDir(), ec);
        if (ec) rootAbs = WorkspaceDir();
        bool resolved = in.empty() ? (target = rootAbs, true) : ResolvePathIn(WorkspaceDir(), in, target);
        if (resolved && std::filesystem::is_directory(target, ec)) {
            for (const auto& e : std::filesystem::directory_iterator(target, ec)) {
                if (ec) break;
                std::filesystem::path rel = e.path().lexically_relative(rootAbs);
                if (rel.empty()) continue;
                entries.push_back(WideToUtf8(rel.generic_wstring()));
            }
        }
    }
    std::sort(entries.begin(), entries.end(), [](const std::string& a, const std::string& b) {
        size_t n = std::min<size_t>(a.size(), b.size());
        for (size_t i = 0; i < n; ++i) {
            unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
            if (ca == cb) continue;
            unsigned char la = (ca >= 'A' && ca <= 'Z') ? (unsigned char)(ca + 32) : ca;
            unsigned char lb = (cb >= 'A' && cb <= 'Z') ? (unsigned char)(cb + 32) : cb;
            if (la != lb) return la < lb;
            return ca < cb;
        }
        return a.size() < b.size();
    });
    std::vector<TValue> r;
    std::vector<TValue> hargs;
    hargs.push_back(tvNum((double)entries.size()));
    for (auto& s : entries) hargs.push_back(MakeString(s));
    if (CallHelper("list_build", hargs, r) && !r.empty()) LRET(r[0]);
    LRET(tvNil());
}

namespace {
bool ReadScriptSource(const std::string& in, std::string& src, std::string& err) {
    std::filesystem::path p;
    if (!ResolvePath(in, p)) {
        err = "invalid path";
        return false;
    }
    return ReadFileAll(p, src, err);
}
} // namespace

int __fastcall fn_loadfile(void*) {
    std::string in = ReadStringArg(1);
    std::string src, err;
    {
        std::lock_guard<std::mutex> lk(g_fsApiMutex);
        if (!ReadScriptSource(in, src, err)) return FileResultError(err);
    }
    std::string bc;
    if (!CompileSource(src, bc, err)) return FileResultError(err);
    uint64_t L = CurL();
    uint64_t stack0 = rd64(L + R::L_Stack);
    uint64_t top = LTop(), base = LBase();
    size_t topOff = (size_t)(top - stack0);
    *(TValue*)top = tvObj(g_lua.env, TT_TABLE);
    wr64(L + R::L_Top, top + 16);
    int envIdx = (int)((top - base) / 16) + 1;
    std::vector<uint8_t> blob(8 + bc.size());
    uint64_t magic = R::BytecodeMagic;
    memcpy(blob.data(), &magic, 8);
    memcpy(blob.data() + 8, bc.data(), bc.size());
    struct Blob { const void* data; size_t size; } bl{ blob.data(), blob.size() };
    std::string cname = "=" + in;
    int st = RawLoad((void*)L, &bl, cname.c_str(), envIdx);
    uint64_t nt = LTop();
    uint64_t topN = rd64(L + R::L_Stack) + topOff;
    if (st == 0) {
        TValue closure = *(TValue*)(nt - 16);
        RewriteLoadedChunkOpcodes(closure);
        *(TValue*)topN = closure;
        wr64(L + R::L_Top, topN + 16);
        return 1;
    }
    TValue ev{};
    if (nt >= rd64(L + R::L_Stack) + 16) ev = *(TValue*)(nt - 16);
    wr64(L + R::L_Top, topN);
    PushTV(tvNil());
    PushTV(ev.tt == TT_STRING ? ev : MakeString("compile error"));
    return 2;
}

int __fastcall fn_dofile(void*) {
    std::string in = ReadStringArg(1);
    std::string src, err;
    {
        std::lock_guard<std::mutex> lk(g_fsApiMutex);
        if (!ReadScriptSource(in, src, err)) return FileResultError(err);
    }
    std::vector<TValue> res;
    if (!RunSync(src, ("=" + in).c_str(), g_lua.env, {}, res, err)) {
        PushTV(tvNil());
        PushString(err);
        return 2;
    }
    for (auto& tv : res) PushTV(tv);
    return (int)res.size();
}
