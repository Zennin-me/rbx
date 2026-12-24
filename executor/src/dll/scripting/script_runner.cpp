#include "script_runner.hpp"
#include "../vm/call_helpers.hpp"
#include "../bytecode/compiler.hpp"
#include "../crypto/crypto.hpp"
#include "../filesystem/filesystem.hpp"
#include "../logging/logging.hpp"
#include "../vm/lua.hpp"
#include "../lifecycle/state.hpp"
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
bool ValidateLuaStateSafe(uint64_t L) {
    if (L < 0x10000 || L > 0x7FFFFFFFFFFFULL || (L & 0xFFF) != 0) return false;
    bool ok = false;
    __try {
        uint64_t extra = rd64(L + R::L_Extra);
        uint64_t gt = rd64(L + R::L_Gt);
        uint64_t stack = rd64(L + R::L_Stack);
        uint64_t top = rd64(L + R::L_Top);
        uint64_t base = rd64(L + R::L_Base);
        uint64_t global = rd64(L + 0x20);
        if (extra < 0x10000 || extra > 0x7FFFFFFFFFFFULL) return false;
        if (gt < 0x10000 || gt > 0x7FFFFFFFFFFFULL) return false;
        if (stack < 0x10000 || top < stack || base < stack) return false;
        if (global < 0x10000 || global > 0x7FFFFFFFFFFFULL) return false;
        volatile uint64_t touchExtra = rd64(extra + R::Extra_Capabilities);
        volatile uint64_t touchGlobal = rd64(global + 0x8);
        volatile uint8_t touchGt = rd8(gt);
        (void)touchExtra; (void)touchGlobal; (void)touchGt;
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}
} // namespace

bool FindScriptContext(uint64_t& scOut, uint64_t& LOut, uint64_t& dmOut) {
    scOut = 0; LOut = 0; dmOut = 0;
    if (!g_exe) return false;
    bool found = false;
    __try {
        uint64_t fake = rd64(g_exe + R::FakeDataModel);
        if (fake < 0x10000 || fake > 0x7FFFFFFFFFFFULL) return false;
        uint64_t dm = rd64(fake + R::DataModelOff);
        if (dm < 0x10000 || dm > 0x7FFFFFFFFFFFULL) return false;
        uint64_t cptr = rd64(dm + R::ChildrenOff);
        if (cptr < 0x10000 || cptr > 0x7FFFFFFFFFFFULL) return false;
        uint64_t a = rd64(cptr), b = rd64(cptr + 8);
        if (a < 0x10000 || b <= a || b - a > 0x10000) return false;
        uint64_t scanEnd = a + 0x4000;
        if (b < scanEnd) scanEnd = b;
        for (uint64_t p = a; p + 16 <= scanEnd; p += 16) {
            uint64_t obj = rd64(p);
            if (obj < 0x10000 || obj > 0x7FFFFFFFFFFFULL) continue;
            uint64_t vt = rd64(obj);
            if (vt != g_exe + R::ScriptContextVTable) continue;
            uint64_t slot = obj + R::Scratch_Base, raw = rd64(slot), key = (uint32_t)slot;
            uint64_t L = ((uint64_t)((uint32_t)(raw >> 32) ^ (uint32_t)key) << 32) | ((uint32_t)raw ^ (uint32_t)key);
            if (!ValidateLuaStateSafe(L)) continue;
            scOut = obj;
            LOut = L;
            dmOut = dm;
            found = true;
            break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = false;
    }
    if (!found) scOut = LOut = dmOut = 0;
    return found;
}

bool ValidateScriptContext(uint64_t sc, uint64_t L, uint64_t dm) {
    uint64_t s = 0, l = 0, d = 0;
    if (!FindScriptContext(s, l, d)) return false;
    return s == sc && l == L && d == dm;
}

bool IsDataModelLoaded(uint64_t dm) {
    if (dm < 0x10000 || dm > 0x7FFFFFFFFFFFULL) return false;
    bool loaded = false;
    __try {
        loaded = rd64(dm + R::DataModel_GameLoaded) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        loaded = false;
    }
    return loaded;
}

static const char* kRunner =
    "local f = ...\n"
    "task.defer(function()\n"
    "  if __ns_elevate_thread then pcall(__ns_elevate_thread) end\n"
    "  local ok, err = xpcall(f, function(e) return tostring(e) end)\n"
    "  if not ok then warn('[bewst.me] script error: ' .. tostring(err)) end\n"
    "end)\n";

bool RunUserScript(const std::string& source, const char* name, std::string& errOut) {
    if (!g_lua.ready) { errOut = "executor not ready"; return false; }
    std::string bc;
    if (!CompileSource(source, bc, errOut)) return false;
    TValue scriptEnvTv = tvObj(g_lua.env, TT_TABLE);
    {
        std::vector<TValue> er;
        if (CallHelper("new_script_env", { tvObj(g_lua.env, TT_TABLE) }, er) &&
            !er.empty() && er[0].tt == TT_TABLE) {
            scriptEnvTv = er[0];
        }
    }
    uint64_t L = CurL();
    uint64_t stack0 = rd64(L + R::L_Stack);
    uint64_t top = LTop(), base = LBase();
    size_t topOff = (size_t)(top - stack0);
    *(TValue*)top = scriptEnvTv;
    wr64(L + R::L_Top, top + 16);
    int envIdx = (int)((top - base) / 16) + 1;
    std::vector<uint8_t> blob(8 + bc.size());
    uint64_t magic = R::BytecodeMagic;
    memcpy(blob.data(), &magic, 8);
    memcpy(blob.data() + 8, bc.data(), bc.size());
    struct Blob { const void* data; size_t size; } bl{ blob.data(), blob.size() };
    int st = RawLoad((void*)L, &bl, name, envIdx);
    uint64_t topN = rd64(L + R::L_Stack) + topOff;
    if (st == -777) {
        errOut = "LuaVMLoad exception";
        wr64(L + R::L_Top, topN);
        return false;
    }
    uint64_t nt = LTop();
    if (st != 0) {
        TValue ev{};
        if (nt >= rd64(L + R::L_Stack) + 16) ev = *(TValue*)(nt - 16);
        errOut = TVString(ev);
        wr64(L + R::L_Top, topN);
        wr64(L + R::L_Ci, rd64(L + R::L_BaseCi));
        wr8(L + R::L_Status, 0);
        return false;
    }
    TValue userClosure = *(TValue*)(nt - 16);
    RewriteLoadedChunkOpcodes(userClosure);
    wr64(L + R::L_Top, topN);
    std::vector<TValue> res;
    if (!RunSync(kRunner, "=ns_run", g_lua.env, { userClosure }, res, errOut)) return false;
    return true;
}

namespace {
std::mutex g_queueDiskMutex;

std::string SerializeQueue(const std::vector<std::string>& queue) {
    std::string out;
    for (const auto& source : queue) {
        out += B64Encode(source);
        out.push_back('\n');
    }
    return out;
}

void PersistQueueSnapshot(const std::vector<std::string>& snapshot) {
    std::string err;
    std::lock_guard<std::mutex> disk(g_queueDiskMutex);
    if (!WriteFileAtomic(QueueFilePath(), SerializeQueue(snapshot), err))
        logf("teleport queue persist failed: %s", err.c_str());
}

void DeleteQueueFile() {
    std::lock_guard<std::mutex> disk(g_queueDiskMutex);
    DeleteFileW(QueueFilePath().c_str());
}
} // namespace

void QueueTeleportScript(const std::string& source) {
    if (source.empty()) return;
    std::vector<std::string> snapshot;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_teleportQueue.push_back(source);
        snapshot = g_teleportQueue;
    }
    PersistQueueSnapshot(snapshot);
}

void ClearTeleportQueue() {
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_teleportQueue.clear();
    }
    DeleteQueueFile();
}

std::vector<std::string> TakeTeleportQueue() {
    std::lock_guard<std::mutex> lk(g_stateMutex);
    std::vector<std::string> out;
    out.swap(g_teleportQueue);
    return out;
}

std::vector<std::string> LoadPendingTeleportScripts() {
    std::vector<std::string> out;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        out = g_teleportQueue;
    }
    if (!out.empty()) return out;
    auto disk = LoadQueuedScriptsFromDisk();
    if (!disk.empty()) {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        if (g_teleportQueue.empty()) g_teleportQueue = disk;
        out = g_teleportQueue;
    }
    return out;
}

size_t TeleportQueueCount() {
    std::lock_guard<std::mutex> lk(g_stateMutex);
    return g_teleportQueue.size();
}

void ConsumeTeleportQueuePrefix(size_t count) {
    std::vector<std::string> remaining;
    bool empty = false;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        if (count >= g_teleportQueue.size()) g_teleportQueue.clear();
        else g_teleportQueue.erase(g_teleportQueue.begin(), g_teleportQueue.begin() + (std::ptrdiff_t)count);
        empty = g_teleportQueue.empty();
        if (!empty) remaining = g_teleportQueue;
    }
    if (empty) DeleteQueueFile();
    else PersistQueueSnapshot(remaining);
}

void RemoveTeleportQueueFile() { DeleteQueueFile(); }

std::vector<std::string> LoadQueuedScriptsFromDisk() {
    std::vector<std::string> out;
    std::string all, err;
    {
        std::lock_guard<std::mutex> disk(g_queueDiskMutex);
        if (!ReadFileAll(QueueFilePath(), all, err, 64ULL * 1024ULL * 1024ULL)) return out;
    }
    size_t p = 0;
    while (p < all.size() && out.size() < 256) {
        size_t e = all.find('\n', p);
        if (e == std::string::npos) e = all.size();
        std::string line = all.substr(p, e - p);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (!line.empty()) {
            std::string decoded = B64Decode(line);
            if (!decoded.empty()) out.push_back(std::move(decoded));
        }
        p = e + 1;
    }
    return out;
}

int RunAutoExecScripts() {
    std::vector<std::pair<std::string, std::filesystem::path>> files;
    std::error_code ec;
    const auto dir = AutoExecDir();
    std::filesystem::recursive_directory_iterator it(
        dir, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    if (!ec) {
        for (; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            const auto& entry = *it;
            std::error_code sec;
            if (entry.is_symlink(sec)) {
                if (entry.is_directory(sec)) it.disable_recursion_pending();
                continue;
            }
            if (entry.is_directory(sec)) {
                if (entry.path().filename().wstring().rfind(L".", 0) == 0) it.disable_recursion_pending();
                continue;
            }
            if (!entry.is_regular_file(sec)) continue;
            std::wstring ext = entry.path().extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
            if (ext != L".lua" && ext != L".luau" && ext != L".txt") continue;
            std::wstring base = entry.path().filename().wstring();
            std::transform(base.begin(), base.end(), base.begin(), ::towlower);
            if (base.rfind(L"readme", 0) == 0) continue;
            std::filesystem::path rel = entry.path().lexically_relative(dir);
            files.emplace_back(WideToUtf8(rel.generic_wstring()), entry.path());
        }
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        std::string x = a.first, y = b.first;
        std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c) { return (char)tolower(c); });
        std::transform(y.begin(), y.end(), y.begin(), [](unsigned char c) { return (char)tolower(c); });
        return x < y;
    });
    int ran = 0;
    for (const auto& item : files) {
        std::string src, err;
        if (!ReadFileAll(item.second, src, err, 4ULL * 1024ULL * 1024ULL)) {
            logf("autoexec skipped %s: %s", item.first.c_str(), err.c_str());
            continue;
        }
        if (src.empty()) continue;
        std::string nm = "=autoexec/" + item.first;
        if (RunUserScript(src, nm.c_str(), err)) {
            ++ran;
            logf("autoexec ran %s", item.first.c_str());
        } else {
            logf("autoexec error %s: %s", item.first.c_str(), err.c_str());
        }
    }
    return ran;
}
