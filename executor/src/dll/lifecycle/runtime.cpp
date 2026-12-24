#include "main_thread.hpp"
#include "runtime.hpp"
#include "environment.hpp"
#include "../scripting/script_runner.hpp"
#include "state.hpp"
#include "../vm/call_helpers.hpp"
#include "../vm/closures.hpp"
#include "../crypto/crypto.hpp"
#include "../filesystem/filesystem.hpp"
#include "../logging/logging.hpp"
#include "../vm/lua.hpp"
#include "../vm/api.hpp"
#include "../networking/raknet_api.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace {

struct Job {
    int type; // 0 exec, 1 eval, 2 status, 3 queue_teleport, 4 quit
    std::string payload;
    std::string response;
    bool done = false;
    bool mtDone = false; // completed by main-thread drain
};

std::mutex g_jobMutex;
std::condition_variable g_jobDoneCv;
std::deque<std::shared_ptr<Job>> g_jobs;
bool g_pipeReady = false;
std::string g_pipeName;

// Main-thread work queue. All Lua execution happens on the game's main thread
// via the TaskScheduler Heartbeat hook so the ScriptContext Lua state is never
// touched concurrently with engine scripts.
std::mutex g_mtMutex;
std::condition_variable g_mtCv;
std::deque<std::shared_ptr<Job>> g_mtJobs;
std::atomic<bool> g_mtWorkFlag{false};
bool g_initPending = false;
bool g_initDone = false;
bool g_initBuilt = false;
uint32_t g_initGen = 0;
bool g_postPending = false;
uint32_t g_postGen = 0;
uint64_t g_postSc = 0, g_postL = 0, g_postDm = 0;
ULONGLONG g_postDue = 0;
bool g_postAutoRan = false;
bool g_postCaptured = false;
std::vector<std::string> g_postQueue;
ULONGLONG g_postLoadedSince = 0;
constexpr ULONGLONG kTeleportStabilityMs = 8000;
thread_local bool t_inMainDrain = false;

void UpdateMtWorkFlagLocked() {
    bool any = g_initPending || g_postPending || !g_mtJobs.empty() || RakNetWantsMainThreadWork();
    g_mtWorkFlag.store(any, std::memory_order_release);
}

void FailQueuedMainJobs(const char* reason) {
    bool any = false;
    {
        std::lock_guard<std::mutex> ml(g_mtMutex);
        g_postPending = false;
        for (auto& j : g_mtJobs) {
            j->response = std::string("ERR ") + (reason ? reason : "context changed");
            j->mtDone = true;
            any = true;
        }
        g_mtJobs.clear();
        UpdateMtWorkFlagLocked();
    }
    if (any) g_mtCv.notify_all();
}

std::string ProcessJob(Job& j) {
    if (j.type == 4) return "OK bye";
    if (j.type == 2) {
        char b[512];
        size_t tpQueue = 0;
        {
            std::lock_guard<std::mutex> lk(g_stateMutex);
            tpQueue = g_teleportQueue.size();
        }
        snprintf(b, sizeof(b),
                 "{\"ready\":%s,\"pid\":%lu,\"generation\":%u,\"execs\":%d,\"tp_queue\":%zu,\"lua_state\":\"%llX\",\"script_context\":\"%llX\"}",
                 (g_lua.ready && g_lua.L) ? "true" : "false", GetCurrentProcessId(), g_lua.generation, g_execCount, tpQueue,
                 (unsigned long long)g_lua.L, (unsigned long long)g_lua.sc);
        return std::string("OK ") + b;
    }
    if (j.type == 3) {
        QueueTeleportScript(j.payload);
        return "OK queued";
    }
    return "ERR unknown";
}

std::string HandleLine(const std::string& line) {
    if (line.empty()) return "";
    if (line.rfind("PING", 0) == 0) {
        char b[128];
        snprintf(b, sizeof(b), "PONG %lu %s", GetCurrentProcessId(), g_lua.ready ? "ready" : "init");
        return b;
    }
    auto mkJob = [&](int type, const std::string& payload) -> std::string {
        auto j = std::make_shared<Job>();
        j->type = type;
        j->payload = payload;
        {
            std::lock_guard<std::mutex> lk(g_jobMutex);
            g_jobs.push_back(j);
        }
        std::unique_lock<std::mutex> lk(g_jobMutex);
        g_jobDoneCv.wait(lk, [&] { return j->done; });
        return j->response;
    };
    if (line.rfind("EXEC_HEX ", 0) == 0) return mkJob(0, HexDecode(line.substr(9)));
    if (line.rfind("EVAL_HEX ", 0) == 0) return mkJob(1, HexDecode(line.substr(9)));
    if (line == "STATUS") return mkJob(2, "");
    if (line.rfind("QUEUE_HEX ", 0) == 0) return mkJob(3, HexDecode(line.substr(10)));
    if (line == "QUIT") {
        auto j = std::make_shared<Job>();
        j->type = 4;
        {
            std::lock_guard<std::mutex> lk(g_jobMutex);
            g_jobs.push_back(j);
        }
        return "OK bye";
    }
    return "ERR unknown command";
}

struct ContextSnapshot {
    bool found = false;
    uint64_t sc = 0;
    uint64_t L = 0;
    uint64_t dm = 0;
};

ContextSnapshot ScanContext() {
    ContextSnapshot c;
    c.found = FindScriptContext(c.sc, c.L, c.dm);
    if (!c.found) { c.sc = 0; c.L = 0; c.dm = 0; }
    return c;
}

bool SameContext(const ContextSnapshot& a, const ContextSnapshot& b) {
    return a.found && b.found && a.sc == b.sc && a.L == b.L && a.dm == b.dm;
}

bool ActiveMatches(const ContextSnapshot& c) {
    return c.found && g_lua.dm == c.dm && g_lua.sc == c.sc && (uint64_t)g_lua.L == c.L;
}

bool HasRuntimeState() {
    return g_lua.ready || g_lua.L || g_lua.sc || g_lua.gt || g_lua.env || g_lua.runtimeEnv || g_lua.dm || g_lua.helpers;
}

// Drops all pointers into a previous ScriptContext/Lua state without touching
// that state. Called when leaving a game, during teleports, or after a failed
// build so stale heap pointers can never be executed later.
void ClearRuntimeStateLocked(const char* reason) {
    bool had = HasRuntimeState();
    if (!had) return;
    ApiMutationGuard mutationGuard;
    logf("context detach: %s (gen=%u sc=%llX L=%llX)", reason, g_lua.generation,
         (unsigned long long)g_lua.sc, (unsigned long long)(uint64_t)g_lua.L);
    g_lua.ready = false;
    {
        std::lock_guard<std::mutex> ml(g_mtMutex);
        g_postPending = false;
        g_postAutoRan = false;
        g_postCaptured = false;
        g_postQueue.clear();
        g_postLoadedSince = 0;
    }
    g_lua.L = nullptr;
    g_lua.sc = 0;
    g_lua.gt = 0;
    g_lua.env = 0;
    g_lua.runtimeEnv = 0;
    g_lua.helpers = 0;
    g_lua.dm = 0;
    ResetClosureState();
    ResetCoreApiState();
    ResetDebugApiState();
    ResetInstanceApiState();
    ResetInstanceHooks();
    ResetSignalsApiState();
    ResetDrawingOverlay();
    ResetRakNetState();
    {
        std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
        g_helpers.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_threadIdentity.clear();
        g_ourClosures.clear();
    }
    FailQueuedMainJobs("context changed");
    g_stage = 95;
}

void DetachState(const char* reason) {
    std::lock_guard<std::mutex> lk(g_luaMutex);
    ClearRuntimeStateLocked(reason);
}

bool QueryGameLoaded() {
    if (!g_lua.ready || !g_lua.L || !g_lua.env) return false;
    std::vector<TValue> res;
    std::string err;
    if (!RunSync("local ok, v = pcall(function() return game:IsLoaded() end); return ok and v == true",
                 "=ns_game_loaded", g_lua.env, {}, res, err))
        return false;
    return !res.empty() && res[0].tt == TT_BOOL && (uint32_t)res[0].val != 0;
}

// Runs autoexec and the persisted teleport queue. The queue is only released
// once the game reports loaded and the ScriptContext has stayed put for a
// stability window, because Roblox/Phantom Forces can replace the context
// several times during a teleport (onboarding/quarantine routing). Caller
// holds g_luaMutex and is on the game's main thread. Returns true when post
// work is finished, false when it must be polled again shortly.
bool RunPostAttachBody(uint32_t generation, uint64_t sc, uint64_t L, uint64_t dm) {
    if (!g_lua.ready || !ValidateScriptContext(sc, L, dm)) {
        ClearRuntimeStateLocked("context changed before autoexec");
        return true;
    }
    if (!g_postCaptured) {
        g_postQueue = LoadPendingTeleportScripts();
        g_postCaptured = true;
        g_postLoadedSince = 0;
        if (!g_postQueue.empty())
            logf("tp handler pending %zu queued script(s) in gen=%u", g_postQueue.size(), generation);
    }
    if (!g_postAutoRan) {
        int autoRan = RunAutoExecScripts();
        if (autoRan > 0) logf("autoexec executed %d script(s)", autoRan);
        g_postAutoRan = true;
    }
    if (g_postQueue.empty()) return true;
    if (TeleportQueueCount() < g_postQueue.size()) {
        logf("tp handler queue cleared before execution");
        return true;
    }
    if (!QueryGameLoaded()) {
        g_postLoadedSince = 0;
        return false;
    }
    ULONGLONG now = GetTickCount64();
    if (!g_postLoadedSince) {
        g_postLoadedSince = now;
        logf("tp handler loaded, stabilizing gen=%u", generation);
    }
    if (now - g_postLoadedSince < kTeleportStabilityMs) return false;
    if (!g_lua.ready || !ValidateScriptContext(sc, L, dm)) {
        ClearRuntimeStateLocked("context changed while stabilizing tp queue");
        return true;
    }
    const size_t count = g_postQueue.size();
    logf("tp handler starting %zu queued script(s)", count);
    size_t executed = 0;
    for (size_t i = 0; i < count; ++i) {
        std::string err;
        std::string nm = "=tp_queue_" + std::to_string(i);
        if (RunUserScript(g_postQueue[i], nm.c_str(), err)) {
            ++executed;
        } else {
            logf("tp queue script error: %s", err.c_str());
        }
    }
    ConsumeTeleportQueuePrefix(count);
    logf("tp handler executed %zu queued script(s) (generation=%u)", executed, generation);
    return true;
}

} // namespace

void RunMainThreadWork() {
    if (t_inMainDrain) return;
    if (!g_mtWorkFlag.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> lk(g_luaMutex, std::try_to_lock);
    if (!lk.owns_lock()) return;
    t_inMainDrain = true;
    struct CallerReset {
        uint64_t prevL, prevTop;
        CallerReset() : prevL(g_cCallL), prevTop(g_cArgTop) {
            g_cCallL = 0;
            g_cArgTop = 0;
        }
        ~CallerReset() {
            g_cCallL = prevL;
            g_cArgTop = prevTop;
        }
    } callerReset;

    // 1) Environment initialization for a newly detected ScriptContext.
    bool doInit = false;
    uint32_t initGen = 0;
    {
        std::lock_guard<std::mutex> ml(g_mtMutex);
        if (g_initPending && !g_initDone) {
            doInit = true;
            initGen = g_initGen;
        }
    }
    if (doInit) {
        bool built = false;
        {
            ApiMutationGuard mutationGuard;
            g_stage = 100 + (initGen % 50);
            try {
                built = EnsureEnvBuilt();
            } catch (...) {
                logf("init exception generation=%u", initGen);
                built = false;
            }
            if (built) {
                if (ValidateScriptContext(g_lua.sc, (uint64_t)g_lua.L, g_lua.dm)) {
                    g_lua.ready = true;
                    logf("ready (generation=%u)", initGen);
                    InitializeRakNetHooks();
                } else {
                    logf("context changed during init generation=%u", initGen);
                    built = false;
                }
            } else {
                logf("env build failed generation=%u", initGen);
            }
            if (!built) ClearRuntimeStateLocked("init incomplete/failed");
        }
        {
            std::lock_guard<std::mutex> ml(g_mtMutex);
            g_initPending = false;
            g_initDone = true;
            g_initBuilt = built;
            g_initGen = initGen;
            if (built) {
                g_postPending = true;
                g_postGen = initGen;
                g_postSc = g_lua.sc;
                g_postL = (uint64_t)g_lua.L;
                g_postDm = g_lua.dm;
                g_postDue = GetTickCount64() + 600;
                g_postAutoRan = false;
                g_postCaptured = false;
                g_postQueue.clear();
                g_postLoadedSince = 0;
            }
            UpdateMtWorkFlagLocked();
        }
        g_mtCv.notify_all();
    }

    // 2) Delayed post-attach work (autoexec + teleport queue).
    bool runPost = false;
    uint32_t postGen = 0;
    uint64_t pSc = 0, pL = 0, pDm = 0;
    {
        std::lock_guard<std::mutex> ml(g_mtMutex);
        if (g_postPending && GetTickCount64() >= g_postDue) {
            g_postPending = false;
            runPost = true;
            postGen = g_postGen;
            pSc = g_postSc;
            pL = g_postL;
            pDm = g_postDm;
            UpdateMtWorkFlagLocked();
        }
    }
    if (runPost) {
        if (!g_lua.ready || !ValidateScriptContext(pSc, pL, pDm)) {
            if (HasRuntimeState()) ClearRuntimeStateLocked("context changed during attach settle");
        } else {
            bool complete = true;
            try {
                complete = RunPostAttachBody(postGen, pSc, pL, pDm);
            } catch (...) {
                logf("post-attach exception generation=%u", postGen);
                ClearRuntimeStateLocked("post-attach exception");
            }
            if (!complete && g_lua.ready && g_lua.generation == postGen &&
                ValidateScriptContext(pSc, pL, pDm)) {
                std::lock_guard<std::mutex> ml(g_mtMutex);
                if (!g_postPending) {
                    g_postPending = true;
                    g_postDue = GetTickCount64() + 250;
                    UpdateMtWorkFlagLocked();
                }
            }
        }
    }

    // 3) Queued exec/eval requests from the CLI/GUI.
    std::deque<std::shared_ptr<Job>> jobs;
    {
        std::lock_guard<std::mutex> ml(g_mtMutex);
        jobs.swap(g_mtJobs);
        UpdateMtWorkFlagLocked();
    }
    for (auto& j : jobs) {
        std::string resp;
        if (!g_lua.ready || !g_lua.L) {
            resp = "ERR not ready";
        } else {
            try {
                if (j->type == 0) {
                    std::string err;
                    if (!RunUserScript(j->payload, "=bewst.me", err)) resp = "ERR " + HexEncode(err);
                    else {
                        g_execCount++;
                        resp = "OK queued";
                    }
                } else if (j->type == 1) {
                    std::vector<TValue> res;
                    std::string err;
                    if (!RunSync(j->payload, "=eval", g_lua.env, {}, res, err)) {
                        resp = "ERR " + HexEncode(err);
                    } else {
                        std::string out;
                        for (size_t i = 0; i < res.size(); ++i) {
                            if (i) out += "\t";
                            out += TVString(res[i]);
                        }
                        resp = "OK " + HexEncode(out);
                    }
                } else {
                    resp = "ERR unknown";
                }
            } catch (...) {
                logf("job exception type=%d", j->type);
                resp = "ERR internal exception";
            }
        }
        {
            std::lock_guard<std::mutex> ml(g_mtMutex);
            j->response = resp;
            j->mtDone = true;
        }
    }
    if (!jobs.empty()) g_mtCv.notify_all();

    // 4) RakNet hook refresh + packet hook dispatch (events queued by network thread hooks).
    try {
        PumpRakNetHooks();
    } catch (...) {
        logf("raknet hook pump exception");
    }
    if (g_lua.ready && g_lua.L && RakNetHasPendingEvents()) {
        try {
            DrainRakNetEvents();
        } catch (...) {
            logf("raknet event drain exception");
        }
    }
    {
        std::lock_guard<std::mutex> ml(g_mtMutex);
        UpdateMtWorkFlagLocked();
    }

    t_inMainDrain = false;
}

void NotifyMainThreadWork() {
    g_mtWorkFlag.store(true, std::memory_order_release);
    NudgeMainThread();
}

DWORD WINAPI PumpThread(LPVOID) {
    InitializeRakNetHooks();
    InstallMainThreadWindowHook();
    ULONGLONG lastHookCheck = GetTickCount64();
    ULONGLONG lastRakNetPump = 0;
    ULONGLONG lastScan = 0;
    ContextSnapshot candidate;
    bool hasCandidate = false;
    ULONGLONG candSince = 0;
    ULONGLONG nextAttempt = 0;

    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (now - lastHookCheck >= 1000) {
            lastHookCheck = now;
            InstallMainThreadWindowHook();
            NudgeMainThread();
        }
        if (now - lastRakNetPump >= 400) {
            lastRakNetPump = now;
            RequestRakNetPump();
        }
        if (now - lastScan >= 120) {
            lastScan = now;
            ContextSnapshot cur = ScanContext();

            if (!cur.found) {
                hasCandidate = false;
                nextAttempt = 0;
                if (HasRuntimeState()) DetachState("ScriptContext unavailable (leaving/loading)");
            } else if (g_lua.ready && ActiveMatches(cur)) {
                hasCandidate = false;
                nextAttempt = 0;
            } else {
                if (HasRuntimeState()) DetachState("ScriptContext changed");
                if (!hasCandidate || !SameContext(candidate, cur)) {
                    candidate = cur;
                    candSince = now;
                    hasCandidate = true;
                    nextAttempt = 0;
                    logf("context candidate sc=%llX L=%llX dm=%llX", (unsigned long long)cur.sc,
                         (unsigned long long)cur.L, (unsigned long long)cur.dm);
                }
                bool loaded = IsDataModelLoaded(cur.dm);
                const ULONGLONG settleMs = g_lua.generation ? 1300 : 600;
                if (loaded && now >= nextAttempt && now - candSince >= settleMs) {
                    if (!ValidateScriptContext(cur.sc, cur.L, cur.dm)) {
                        hasCandidate = false;
                        continue;
                    }
                    bool built = false;
                    uint32_t gen = 0;
                    {
                        std::lock_guard<std::mutex> lk(g_luaMutex);
                        ApiMutationGuard mutationGuard;
                        gen = ++g_lua.generation;
                        g_lua.L = (void*)cur.L;
                        g_lua.sc = cur.sc;
                        g_lua.dm = cur.dm;
                        g_lua.gt = SafeRd64(cur.L + R::L_Gt);
                        g_lua.env = 0;
                        g_lua.runtimeEnv = 0;
                        g_lua.helpers = 0;
                        g_lua.ready = false;
                        g_stage = 100 + (gen % 50);
                        ElevateThreadCaps(cur.L, true);
                        logf("init generation=%u sc=%llX L=%llX gt=%llX teleport=%d", gen,
                             (unsigned long long)cur.sc, (unsigned long long)cur.L,
                             (unsigned long long)g_lua.gt, gen > 1 ? 1 : 0);
                        // Clear per-generation maps now; old-state callbacks are
                        // already gated out by IsActiveLuaState.
                        ResetClosureState();
                        ResetCoreApiState();
                        ResetDebugApiState();
                        ResetInstanceApiState();
                        ResetInstanceHooks();
                        ResetDrawingOverlay();
                        ResetRakNetState();
                        {
                            std::lock_guard<std::recursive_mutex> hl(g_helpersMutex);
                            g_helpers.clear();
                        }
                        {
                            std::lock_guard<std::mutex> lk2(g_stateMutex);
                            g_threadIdentity.clear();
                            g_ourClosures.clear();
                        }
                        {
                            std::lock_guard<std::mutex> ml(g_mtMutex);
                            g_initPending = true;
                            g_initDone = false;
                            g_initBuilt = false;
                            g_initGen = gen;
                            g_postPending = false;
                            g_postAutoRan = false;
                            g_postCaptured = false;
                            g_postQueue.clear();
                            g_postLoadedSince = 0;
                            UpdateMtWorkFlagLocked();
                        }
                    }
                    NudgeMainThread();
                    {
                        std::unique_lock<std::mutex> ml(g_mtMutex);
                        bool done = false;
                        ULONGLONG deadline = GetTickCount64() + 6000;
                        while (!done && GetTickCount64() < deadline) {
                            done = g_mtCv.wait_for(ml, std::chrono::milliseconds(200), [&] {
                                return g_initDone && g_initGen == gen;
                            });
                            if (!done) {
                                ml.unlock();
                                InstallMainThreadWindowHook();
                                NudgeMainThread();
                                ml.lock();
                            }
                        }
                        if (done) {
                            built = g_initBuilt;
                        } else {
                            if (g_initPending && g_initGen == gen) {
                                g_initPending = false;
                                UpdateMtWorkFlagLocked();
                            }
                            ml.unlock();
                            logf("main-thread init timed out generation=%u", gen);
                            std::lock_guard<std::mutex> lk(g_luaMutex);
                            if (g_lua.generation == gen && !g_lua.ready) ClearRuntimeStateLocked("init timeout");
                        }
                    }
                    if (built) {
                        hasCandidate = false;
                        nextAttempt = 0;
                    } else {
                        hasCandidate = false;
                        nextAttempt = now + 2000;
                    }
                }
            }
        }

        std::shared_ptr<Job> job;
        {
            std::unique_lock<std::mutex> lk(g_jobMutex);
            if (g_jobs.empty()) lk.unlock();
            else {
                job = g_jobs.front();
                g_jobs.pop_front();
            }
        }
        if (job) {
            std::string resp;
            if (job->type == 0 || job->type == 1) {
                bool queued = false;
                {
                    std::lock_guard<std::mutex> lk(g_luaMutex);
                    if (!g_lua.ready || !g_lua.L) {
                        resp = "ERR not ready";
                    } else {
                        std::lock_guard<std::mutex> ml(g_mtMutex);
                        g_mtJobs.push_back(job);
                        UpdateMtWorkFlagLocked();
                        queued = true;
                    }
                }
                if (queued) {
                    NudgeMainThread();
                    std::unique_lock<std::mutex> ml(g_mtMutex);
                    bool ok = g_mtCv.wait_for(ml, std::chrono::milliseconds(120000), [&] { return job->mtDone; });
                    resp = ok ? job->response : "ERR main-thread timeout";
                }
            } else {
                std::lock_guard<std::mutex> lk(g_luaMutex);
                resp = ProcessJob(*job);
            }
            {
                std::lock_guard<std::mutex> lk(g_jobMutex);
                job->response = resp;
                job->done = true;
            }
            g_jobDoneCv.notify_all();
            if (job->type == 4) break;
        } else {
            Sleep(8);
        }
    }
    return 0;
}

DWORD WINAPI IpcThread(LPVOID) {
    wchar_t pipename[128];
    swprintf(pipename, L"\\\\.\\pipe\\bewst.me_%lu", GetCurrentProcessId());
    g_pipeName = WideToUtf8(pipename);
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(pipename, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       PIPE_UNLIMITED_INSTANCES, 1 << 20, 1 << 20, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { Sleep(500); continue; }
        g_pipeReady = true;
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            std::string buf;
            char tmp[8192];
            for (;;) {
                DWORD got = 0;
                if (!ReadFile(pipe, tmp, sizeof(tmp), &got, nullptr) || got == 0) break;
                buf.append(tmp, got);
                size_t nl;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    std::string line = buf.substr(0, nl);
                    buf.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    std::string resp = HandleLine(line);
                    if (!resp.empty()) {
                        resp += "\n";
                        DWORD wr = 0;
                        WriteFile(pipe, resp.data(), (DWORD)resp.size(), &wr, nullptr);
                        FlushFileBuffers(pipe);
                    }
                }
            }
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }
    return 0;
}
