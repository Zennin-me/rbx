#include "../vm/api.hpp"
#include "../vm/lua.hpp"
#include "../vm/call_helpers.hpp"
#include "../vm/closures.hpp"
#include "../roblox/roblox.hpp"
#include "../logging/logging.hpp"
#include "../lifecycle/runtime.hpp"
#include "raknet_api.hpp"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace {

// ---- safe POD memory helpers (kept free of C++ objects for SEH) ------------
bool ReadMemPOD(uint64_t src, void* dst, size_t n) {
    bool ok = false;
    __try {
        if (src >= 0x10000 && dst && n) { memcpy(dst, (const void*)src, n); ok = true; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}

uint64_t S64(uint64_t a) {
    uint64_t v = 0;
    if (a < 0x10000) return 0;
    ReadMemPOD(a, &v, sizeof(v));
    return v;
}
uint32_t S32(uint64_t a) {
    uint32_t v = 0;
    if (a < 0x10000) return 0;
    ReadMemPOD(a, &v, sizeof(v));
    return v;
}
uint8_t S8(uint64_t a) {
    uint8_t v = 0;
    if (a < 0x10000) return 0;
    ReadMemPOD(a, &v, 1);
    return v;
}
bool SafeWrite64(uint64_t a, uint64_t v) {
    bool ok = false;
    __try {
        if (a >= 0x10000) { *(volatile uint64_t*)a = v; ok = true; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    return ok;
}

struct MsStringHeader {
    char unionBuf[16];
    uint64_t size;
    uint64_t capacity;
};

bool JobNameEquals(uint64_t job, uint32_t nameOff, const char* expected) {
    if (!job || !expected) return false;
    const size_t want = strlen(expected);
    if (want == 0 || want >= 96) return false;
    MsStringHeader h{};
    if (!ReadMemPOD(job + nameOff, &h, sizeof(h))) return false;
    if (h.size != want || h.capacity < h.size) return false;
    uint64_t src = job + nameOff;
    if (h.capacity >= 16) {
        uint64_t ptr = 0;
        memcpy(&ptr, h.unionBuf, sizeof(ptr));
        if (ptr < 0x10000) return false;
        src = ptr;
    }
    char buf[96] = {};
    if (!ReadMemPOD(src, buf, want)) return false;
    return memcmp(buf, expected, want) == 0;
}

// ---- function types --------------------------------------------------------
using SendRawFn = uint32_t(__fastcall*)(void*, const void*, int, int, int, uint8_t, void*, bool, uint32_t);
using SendStreamFn = uint32_t(__fastcall*)(void*, void*, int, int, uint8_t, void*, bool, uint32_t, void*);
using SendSharedFn = uint32_t(__fastcall*)(void*, void*, int, int, uint8_t, void*, bool, uint32_t, void*);
using ClientRecvFn = uint64_t(__fastcall*)(void*, void*);
using RbxConnSendRawFn = uint32_t(__fastcall*)(void*, int, void*);
using RbxConnSendFn = uint32_t(__fastcall*)(void*, int, void*);
using RbxConnRecvFn = uint64_t(__fastcall*)(void*, void*);

SendRawFn g_origSendRaw = nullptr;
SendStreamFn g_origSendStream = nullptr;
SendSharedFn g_origSendShared = nullptr;
ClientRecvFn g_origClientRecv = nullptr;
RbxConnSendRawFn g_origConnSendRaw = nullptr;
RbxConnSendFn g_origConnSend = nullptr;
RbxConnRecvFn g_origConnRecv = nullptr;

struct HookedVtable {
    uint64_t object = 0;
    void** orig = nullptr;
    void** ours = nullptr;
};
HookedVtable g_peerHook;
HookedVtable g_clientHook;
HookedVtable g_connHook;

// ---- Lua hook state / queues -----------------------------------------------
struct HookEntry {
    uint64_t fn = 0;
    int packetId = -1;
};

struct NetEvent {
    bool send = true;
    std::string data;
    int priority = 2;
    int reliability = 3;
    int channel = 0;
    bool broadcast = false;
    uint32_t receipt = 0;
};

std::mutex g_mutex;
std::deque<NetEvent> g_events;
std::vector<HookEntry> g_sendHooks;
std::vector<HookEntry> g_recvHooks;

std::mutex g_peerMutex;
uint64_t g_peer = 0;
uint8_t g_address[64]{};
bool g_hasAddress = false;

std::atomic<uint64_t> g_sentCount{0};
std::atomic<uint64_t> g_receivedCount{0};
std::atomic<uint64_t> g_injectedCount{0};
std::atomic<uint64_t> g_cRpSendRaw{0};
std::atomic<uint64_t> g_cRpSendStream{0};
std::atomic<uint64_t> g_cRpSendShared{0};
std::atomic<uint64_t> g_cRpRecv{0};
std::atomic<uint64_t> g_cConnSendRaw{0};
std::atomic<uint64_t> g_cConnSend{0};
std::atomic<uint64_t> g_cConnRecv{0};
std::atomic<bool> g_ready{false};
std::atomic<bool> g_pumpRequested{false};
std::atomic<bool> g_rootsDirty{false};
std::atomic<uint64_t> g_netClientInst{0};
std::atomic<uint64_t> g_clientReplicatorInst{0};
std::atomic<int> g_sendArg2{0};
std::mutex g_initMutex;

void RecordPeer(uint64_t peer, uint64_t address) {
    if (peer < 0x10000) return;
    std::lock_guard<std::mutex> lk(g_peerMutex);
    g_peer = peer;
    if (address >= 0x10000) {
        uint8_t buf[64]{};
        size_t n = R::RaknetAddressSize;
        if (n == 0 || n > sizeof(buf)) n = sizeof(buf);
        if (ReadMemPOD(address, buf, n)) {
            memcpy(g_address, buf, n);
            g_hasAddress = true;
        }
    }
}

bool StreamBytesPOD(void* stream, const void** outData, uint32_t* outSize) {
    bool ok = false;
    const void* d = nullptr;
    uint32_t sz = 0;
    __try {
        if (stream) {
            void* vt = *(void**)stream;
            if (vt) {
                typedef void* (__fastcall *GetDataFn)(void*);
                typedef uint32_t (__fastcall *GetSizeFn)(void*);
                GetDataFn gd = *(GetDataFn*)((uint8_t*)vt + R::RaknetAbstractStreamData);
                GetSizeFn gs = *(GetSizeFn*)((uint8_t*)vt + R::RaknetAbstractStreamSize);
                if (gd && gs) {
                    d = gd(stream);
                    sz = gs(stream);
                    ok = true;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (ok) {
        *outData = d;
        *outSize = sz;
    }
    return ok;
}

void EnqueuePacket(bool send, const void* data, uint32_t size, int priority, int reliability, int channel, bool broadcast, uint32_t receipt) {
    if (!data || size == 0) return;
    if (size > 65536) size = 65536;
    bool pushed = false;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto& hooks = send ? g_sendHooks : g_recvHooks;
        if (hooks.empty() || g_events.size() >= 8192) return;
        NetEvent e;
        e.send = send;
        e.data.assign((const char*)data, size);
        e.priority = priority;
        e.reliability = reliability;
        e.channel = channel;
        e.broadcast = broadcast;
        e.receipt = receipt;
        g_events.push_back(std::move(e));
        pushed = true;
    }
    if (pushed) NotifyMainThreadWork();
}

void EnqueueFromPtr(bool send, uint64_t dataPtr, uint32_t size, int priority, int reliability, int channel) {
    if (dataPtr < 0x10000 || size == 0 || size > 65536) return;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto& hooks = send ? g_sendHooks : g_recvHooks;
        if (hooks.empty() || g_events.size() >= 8192) return;
    }
    uint8_t stackBuf[2048];
    if (size <= sizeof(stackBuf)) {
        if (ReadMemPOD(dataPtr, stackBuf, size)) EnqueuePacket(send, stackBuf, size, priority, reliability, channel, false, 0);
    } else {
        uint8_t* buf = (uint8_t*)malloc(size);
        if (buf) {
            if (ReadMemPOD(dataPtr, buf, size)) EnqueuePacket(send, buf, size, priority, reliability, channel, false, 0);
            free(buf);
        }
    }
}

// ---- RakPeer virtual function hooks ---------------------------------------
uint32_t __fastcall HookSendRaw(void* peer, const void* data, int size, int priority, int reliability, uint8_t channel, void* address, bool broadcast, uint32_t receipt) {
    g_cRpSendRaw.fetch_add(1, std::memory_order_relaxed);
    RecordPeer((uint64_t)peer, (uint64_t)address);
    g_sentCount.fetch_add(1, std::memory_order_relaxed);
    if (size > 0 && data) EnqueuePacket(true, data, (uint32_t)size, priority, reliability, (int)channel, broadcast, receipt);
    SendRawFn orig = g_origSendRaw;
    return orig ? orig(peer, data, size, priority, reliability, channel, address, broadcast, receipt) : 0;
}

uint32_t __fastcall HookSendStream(void* peer, void* stream, int priority, int reliability, uint8_t channel, void* address, bool broadcast, uint32_t receipt, void* context) {
    g_cRpSendStream.fetch_add(1, std::memory_order_relaxed);
    RecordPeer((uint64_t)peer, (uint64_t)address);
    g_sentCount.fetch_add(1, std::memory_order_relaxed);
    const void* data = nullptr;
    uint32_t size = 0;
    if (StreamBytesPOD(stream, &data, &size) && data && size > 0)
        EnqueuePacket(true, data, size, priority, reliability, (int)channel, broadcast, receipt);
    SendStreamFn orig = g_origSendStream;
    return orig ? orig(peer, stream, priority, reliability, channel, address, broadcast, receipt, context) : 0;
}

uint32_t __fastcall HookSendShared(void* peer, void* shared, int priority, int reliability, uint8_t channel, void* address, bool broadcast, uint32_t receipt, void* context) {
    g_cRpSendShared.fetch_add(1, std::memory_order_relaxed);
    RecordPeer((uint64_t)peer, (uint64_t)address);
    g_sentCount.fetch_add(1, std::memory_order_relaxed);
    uint64_t stream = S64((uint64_t)shared);
    const void* data = nullptr;
    uint32_t size = 0;
    if (stream >= 0x10000 && StreamBytesPOD((void*)stream, &data, &size) && data && size > 0)
        EnqueuePacket(true, data, size, priority, reliability, (int)channel, broadcast, receipt);
    SendSharedFn orig = g_origSendShared;
    return orig ? orig(peer, shared, priority, reliability, channel, address, broadcast, receipt, context) : 0;
}

uint64_t __fastcall HookClientRecv(void* client, void* packet) {
    g_cRpRecv.fetch_add(1, std::memory_order_relaxed);
    if (packet) {
        uint32_t len = S32((uint64_t)packet + R::RaknetPacketLength);
        uint64_t dataPtr = S64((uint64_t)packet + R::RaknetPacketData);
        if (len > 0 && len <= 65536 && dataPtr >= 0x10000) {
            g_receivedCount.fetch_add(1, std::memory_order_relaxed);
            EnqueueFromPtr(false, dataPtr, len, 2, 3, 0);
        }
    }
    ClientRecvFn orig = g_origClientRecv;
    return orig ? orig(client, packet) : 0;
}

// ---- RbxTransport connection virtual function hooks ------------------------
uint32_t __fastcall HookConnSendRaw(void* conn, int arg2, void* packet) {
    g_cConnSendRaw.fetch_add(1, std::memory_order_relaxed);
    g_sendArg2.store(arg2, std::memory_order_relaxed);
    if (packet) {
        uint64_t dataPtr = S64((uint64_t)packet + R::RaknetRbxConnPayloadData);
        uint32_t len = S32((uint64_t)packet + R::RaknetRbxConnPayloadLength);
        g_sentCount.fetch_add(1, std::memory_order_relaxed);
        EnqueueFromPtr(true, dataPtr, len, 1, 3, 0);
    }
    RbxConnSendRawFn orig = g_origConnSendRaw;
    return orig ? orig(conn, arg2, packet) : 0;
}

uint32_t __fastcall HookConnSend(void* conn, int arg2, void* wrapper) {
    g_cConnSend.fetch_add(1, std::memory_order_relaxed);
    g_sendArg2.store(arg2, std::memory_order_relaxed);
    if (wrapper) {
        uint64_t stream = S64((uint64_t)wrapper);
        const void* data = nullptr;
        uint32_t size = 0;
        g_sentCount.fetch_add(1, std::memory_order_relaxed);
        if (stream >= 0x10000 && StreamBytesPOD((void*)stream, &data, &size) && data && size > 0)
            EnqueuePacket(true, data, size, 1, 3, 0, false, 0);
    }
    RbxConnSendFn orig = g_origConnSend;
    return orig ? orig(conn, arg2, wrapper) : 0;
}

uint64_t __fastcall HookConnRecv(void* conn, void* outVec) {
    g_cConnRecv.fetch_add(1, std::memory_order_relaxed);
    RbxConnRecvFn orig = g_origConnRecv;
    uint64_t ret = orig ? orig(conn, outVec) : 0;
    if (outVec) {
        uint64_t begin = S64((uint64_t)outVec);
        uint64_t end = S64((uint64_t)outVec + 8);
        uint64_t stride = R::RaknetRbxConnElemStride;
        if (stride == 0) stride = 0x58;
        if (begin >= 0x10000 && end > begin && (end - begin) % stride == 0 && (end - begin) / stride <= 4096) {
            for (uint64_t elem = begin; elem + stride <= end; elem += stride) {
                uint64_t off = S64(elem + R::RaknetRbxConnElemOffset);
                uint8_t isInline = S8(elem + R::RaknetRbxConnElemInlineFlag);
                uint64_t dataPtr = 0;
                uint64_t size = 0;
                if (isInline) {
                    uint64_t inlineEnd = S64(elem + R::RaknetRbxConnElemInlineEnd);
                    if (inlineEnd > off && inlineEnd <= 0x20) {
                        dataPtr = elem + R::RaknetRbxConnElemInlineData + off;
                        size = inlineEnd - off;
                    }
                } else {
                    uint64_t ptr = S64(elem + R::RaknetRbxConnElemData);
                    uint64_t endPtr = S64(elem + R::RaknetRbxConnElemEnd);
                    if (ptr >= 0x10000 && endPtr > ptr + off) {
                        dataPtr = ptr + off;
                        size = endPtr - (ptr + off);
                    }
                }
                if (dataPtr >= 0x10000 && size > 0 && size <= 65536) {
                    g_receivedCount.fetch_add(1, std::memory_order_relaxed);
                    EnqueueFromPtr(false, dataPtr, (uint32_t)size, 2, 3, 0);
                }
            }
        }
    }
    return ret;
}

bool InjectRtcPacket(uint64_t conn, const void* data, uint32_t len, int arg2) {
    bool ok = false;
    __try {
        if (!conn || !data || !len) return false;
        if (!R::RaknetRbxConnInnerOff || !R::RaknetRtcAppSendSlot ||
            !R::RbxStreamCreate || !R::RbxStreamDestroy || !R::RbxStreamAppend) return false;
        uint64_t inner = S64(conn + R::RaknetRbxConnInnerOff);
        if (inner < 0x10000) return false;
        uint64_t vt = S64(inner);
        if (R::RaknetRtcAppVTable && vt != g_exe + R::RaknetRtcAppVTable) return false;
        uint64_t sendFn = vt >= 0x10000 ? S64(vt + R::RaknetRtcAppSendSlot) : 0;
        if (sendFn < 0x10000) return false;
        uint8_t streamObj[0x100];
        memset(streamObj, 0, sizeof(streamObj));
        uint8_t outBuf[0x80];
        memset(outBuf, 0, sizeof(outBuf));
        typedef void (__fastcall *StreamCreateFn)(void*, uint32_t, uint32_t);
        typedef void (__fastcall *StreamAppendFn)(void*, const void*, uint64_t);
        typedef void (__fastcall *StreamDestroyFn)(void*);
        typedef void* (__fastcall *RtcAppSendFn)(void*, void*, int, void*);
        ((StreamCreateFn)(g_exe + R::RbxStreamCreate))(streamObj, len, 0x20);
        ((StreamAppendFn)(g_exe + R::RbxStreamAppend))(streamObj, data, (uint64_t)len);
        ((RtcAppSendFn)sendFn)((void*)inner, outBuf, arg2, streamObj);
        ((StreamDestroyFn)(g_exe + R::RbxStreamDestroy))(streamObj);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

// ---- object discovery and vtable installation ------------------------------
uint64_t FindRakNetPeer() {
    if (!g_exe || !R::TaskSchedulerPtr || !R::TaskSchedulerJobStart || !R::TaskSchedulerJobEnd) return 0;
    uint64_t ts = S64(g_exe + R::TaskSchedulerPtr);
    if (ts < 0x10000) return 0;
    uint64_t start = S64(ts + R::TaskSchedulerJobStart);
    uint64_t end = S64(ts + R::TaskSchedulerJobEnd);
    uint32_t stride = R::TaskSchedulerJobEntryStride;
    if (!stride) stride = 0x10;
    if (start < 0x10000 || end <= start) return 0;
    uint64_t count = (end - start) / stride;
    if (count > 4096) count = 4096;
    const uint64_t peerVt = g_exe + R::RaknetPeerVTable;
    const uint64_t ourPeerVt = (uint64_t)g_peerHook.ours;
    auto isPeer = [&](uint64_t p) {
        if (p < 0x10000) return false;
        uint64_t vt = S64(p);
        return vt == peerVt || (ourPeerVt && vt == ourPeerVt);
    };
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t job = S64(start + i * stride);
        if (job < 0x10000) continue;
        bool named = false;
        if (R::TaskSchedulerJobName0 && JobNameEquals(job, R::TaskSchedulerJobName0, "Net Peer Send")) named = true;
        if (!named && R::TaskSchedulerJobName1 && JobNameEquals(job, R::TaskSchedulerJobName1, "Net Peer Send")) named = true;
        if (!named) continue;
        if (R::RaknetJobToPeerOff) {
            uint64_t p = S64(job + R::RaknetJobToPeerOff);
            if (isPeer(p)) return p;
        }
        for (uint64_t off = 0x100; off <= 0x300; off += 8) {
            uint64_t p = S64(job + off);
            if (isPeer(p)) return p;
        }
    }
    return 0;
}

bool InstallPeerVtable(uint64_t peer, uint64_t expectedVt) {
    if (!peer || !expectedVt) return false;
    if (g_peerHook.object == peer && g_peerHook.ours && S64(peer) == (uint64_t)g_peerHook.ours) return true;
    if (S64(peer) != expectedVt) return false;
    uint32_t slotCount = R::RaknetPeerVTableSlots;
    if (slotCount < 16 || slotCount > 512) return false;
    uint32_t rawSlot = R::RaknetSendRawSlot;
    uint32_t streamSlot = R::RaknetSendStreamSlot;
    uint32_t sharedSlot = R::RaknetSendSharedSlot;
    if (rawSlot + 8 > slotCount * 8 || streamSlot + 8 > slotCount * 8 || sharedSlot + 8 > slotCount * 8) return false;
    void** copy = (void**)malloc((size_t)slotCount * sizeof(void*));
    if (!copy) return false;
    if (!ReadMemPOD(expectedVt, copy, (size_t)slotCount * sizeof(void*))) { free(copy); return false; }
    SendSharedFn origShared = (SendSharedFn)copy[sharedSlot / 8];
    SendStreamFn origStream = (SendStreamFn)copy[streamSlot / 8];
    SendRawFn origRaw = (SendRawFn)copy[rawSlot / 8];
    if (!origShared || !origStream || !origRaw) { free(copy); return false; }
    g_origSendShared = origShared;
    g_origSendStream = origStream;
    g_origSendRaw = origRaw;
    copy[sharedSlot / 8] = (void*)&HookSendShared;
    copy[streamSlot / 8] = (void*)&HookSendStream;
    copy[rawSlot / 8] = (void*)&HookSendRaw;
    if (!SafeWrite64(peer, (uint64_t)copy)) { free(copy); return false; }
    g_peerHook.object = peer;
    g_peerHook.orig = (void**)expectedVt;
    g_peerHook.ours = copy;
    logf("raknet: hooked RakPeer vtable peer=%llX copy=%llX slots=%u send=%u/%u/%u", (unsigned long long)peer, (unsigned long long)copy, slotCount, sharedSlot, streamSlot, rawSlot);
    return true;
}

bool InstallClientVtable(uint64_t client, uint64_t expectedVt) {
    if (!client || !expectedVt) return false;
    if (g_clientHook.object == client && g_clientHook.ours && S64(client) == (uint64_t)g_clientHook.ours) return true;
    if (S64(client) != expectedVt) return false;
    uint32_t slotCount = R::RaknetPeerVTableSlots;
    if (slotCount < 4 || slotCount > 512) slotCount = 128;
    uint32_t recvSlot = R::RaknetClientRecvSlot;
    if (recvSlot + 8 > slotCount * 8) return false;
    void** copy = (void**)malloc((size_t)slotCount * sizeof(void*));
    if (!copy) return false;
    if (!ReadMemPOD(expectedVt, copy, (size_t)slotCount * sizeof(void*))) { free(copy); return false; }
    ClientRecvFn origRecv = (ClientRecvFn)copy[recvSlot / 8];
    if (!origRecv) { free(copy); return false; }
    g_origClientRecv = origRecv;
    copy[recvSlot / 8] = (void*)&HookClientRecv;
    if (!SafeWrite64(client, (uint64_t)copy)) { free(copy); return false; }
    g_clientHook.object = client;
    g_clientHook.orig = (void**)expectedVt;
    g_clientHook.ours = copy;
    logf("raknet: hooked Network::Client vtable client=%llX copy=%llX recvSlot=%u", (unsigned long long)client, (unsigned long long)copy, recvSlot);
    return true;
}

bool InstallConnVtable(uint64_t conn, uint64_t expectedVt) {
    if (!conn || !expectedVt) return false;
    if (g_connHook.object == conn && g_connHook.ours && S64(conn) == (uint64_t)g_connHook.ours) return true;
    if (S64(conn) != expectedVt) return false;
    uint32_t slotCount = R::RaknetRbxConnVTableSlots;
    if (slotCount < 8 || slotCount > 256) return false;
    uint32_t rawSlot = R::RaknetRbxConnSendRawSlot;
    uint32_t sendSlot = R::RaknetRbxConnSendSlot;
    uint32_t recvSlot = R::RaknetRbxConnRecvSlot;
    if (rawSlot + 8 > slotCount * 8 || sendSlot + 8 > slotCount * 8 || recvSlot + 8 > slotCount * 8) return false;
    void** copy = (void**)malloc((size_t)slotCount * sizeof(void*));
    if (!copy) return false;
    if (!ReadMemPOD(expectedVt, copy, (size_t)slotCount * sizeof(void*))) { free(copy); return false; }
    RbxConnSendRawFn origRaw = (RbxConnSendRawFn)copy[rawSlot / 8];
    RbxConnSendFn origSend = (RbxConnSendFn)copy[sendSlot / 8];
    RbxConnRecvFn origRecv = (RbxConnRecvFn)copy[recvSlot / 8];
    if (!origRaw || !origSend || !origRecv) { free(copy); return false; }
    g_origConnSendRaw = origRaw;
    g_origConnSend = origSend;
    g_origConnRecv = origRecv;
    copy[rawSlot / 8] = (void*)&HookConnSendRaw;
    copy[sendSlot / 8] = (void*)&HookConnSend;
    copy[recvSlot / 8] = (void*)&HookConnRecv;
    if (!SafeWrite64(conn, (uint64_t)copy)) { free(copy); return false; }
    g_connHook.object = conn;
    g_connHook.orig = (void**)expectedVt;
    g_connHook.ours = copy;
    logf("raknet: hooked RbxTransportConnection vtable conn=%llX copy=%llX slots=%u send=%u/%u recv=%u",
         (unsigned long long)conn, (unsigned long long)copy, slotCount, rawSlot, sendSlot, recvSlot);
    return true;
}

uint64_t ScanForConn(uint64_t root, uint32_t maxOff, uint64_t connVt, std::vector<uint64_t>* extra) {
    if (root < 0x10000) return 0;
    const uint64_t ourVt = (uint64_t)g_connHook.ours;
    for (uint64_t off = 0; off < maxOff; off += 8) {
        uint64_t p = S64(root + off);
        if (p < 0x10000) continue;
        uint64_t vt = S64(p);
        if (vt == connVt || (ourVt && vt == ourVt)) return p;
        if (extra && extra->size() < 16 && vt >= g_exe && vt < g_exe + 0x18000000ULL) {
            bool seen = false;
            for (uint64_t x : *extra) if (x == p) { seen = true; break; }
            if (!seen) extra->push_back(p);
        }
    }
    return 0;
}

uint64_t FindConnObject() {
    if (!g_exe || !R::RaknetRbxConnVTable) return 0;
    const uint64_t ourVt = (uint64_t)g_connHook.ours;
    if (g_connHook.object && ourVt && S64(g_connHook.object) == ourVt) return g_connHook.object;
    const uint64_t connVt = g_exe + R::RaknetRbxConnVTable;
    uint64_t nc = g_netClientInst.load(std::memory_order_acquire);
    uint64_t rep = g_clientReplicatorInst.load(std::memory_order_acquire);
    std::vector<uint64_t> extra;
    uint64_t hit = 0;
    if (nc >= 0x10000) hit = ScanForConn(nc, 0x1000, connVt, &extra);
    if (!hit && rep >= 0x10000) hit = ScanForConn(rep, 0x4000, connVt, &extra);
    if (!hit) {
        for (uint64_t node : extra) {
            hit = ScanForConn(node, 0x3000, connVt, nullptr);
            if (hit) break;
        }
    }
    return hit;
}

void ResolveNetworkRoots() {
    g_netClientInst.store(0, std::memory_order_release);
    g_clientReplicatorInst.store(0, std::memory_order_release);
    std::vector<TValue> rr;
    if (!CallHelper("raknet_net_roots", {}, rr)) return;
    uint64_t inst = 0;
    if (rr.size() >= 1 && rr[0].tt == TT_USERDATA && RBXVM::TryGetInstance(rr[0], inst))
        g_netClientInst.store(inst, std::memory_order_release);
    inst = 0;
    if (rr.size() >= 2 && rr[1].tt == TT_USERDATA && RBXVM::TryGetInstance(rr[1], inst))
        g_clientReplicatorInst.store(inst, std::memory_order_release);
    static uint64_t sLastNc = 0, sLastRep = 0;
    uint64_t nc = g_netClientInst.load(), rep = g_clientReplicatorInst.load();
    if (nc != sLastNc || rep != sLastRep) {
        sLastNc = nc; sLastRep = rep;
        logf("raknet: roots nc=%llX rep=%llX", (unsigned long long)nc, (unsigned long long)rep);
    }
}

void EnsureRakNetHooks() {
    std::lock_guard<std::mutex> lk(g_initMutex);
    if (!g_exe) return;
    bool anyHooked = false;

    uint64_t peer = FindRakNetPeer();
    if (peer) {
        const uint64_t peerVt = g_exe + R::RaknetPeerVTable;
        uint64_t curVt = S64(peer);
        if (curVt == peerVt) InstallPeerVtable(peer, peerVt);
        bool peerHooked = g_peerHook.ours && S64(peer) == (uint64_t)g_peerHook.ours;
        if (peerHooked) {
            anyHooked = true;
            {
                std::lock_guard<std::mutex> pl(g_peerMutex);
                g_peer = peer;
            }
            if (R::RaknetPeerClientOff && R::RaknetClientVTable) {
                uint64_t client = S64(peer + R::RaknetPeerClientOff);
                if (client >= 0x10000) {
                    const uint64_t clientVt = g_exe + R::RaknetClientVTable;
                    if (S64(client) == clientVt) InstallClientVtable(client, clientVt);
                }
            }
        }
    }

    if (R::RaknetRbxConnVTable) {
        uint64_t conn = FindConnObject();
        if (conn) {
            const uint64_t connVt = g_exe + R::RaknetRbxConnVTable;
            uint64_t curVt = S64(conn);
            if (curVt == connVt) InstallConnVtable(conn, connVt);
            if (g_connHook.ours && S64(conn) == (uint64_t)g_connHook.ours) {
                g_connHook.object = conn;
                anyHooked = true;
            }
        }
    }
    g_ready.store(anyHooked, std::memory_order_release);
}

// ---- Lua dispatch ----------------------------------------------------------
void DispatchEventToHooks(const NetEvent& e) {
    std::vector<HookEntry> hooks;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        hooks = e.send ? g_sendHooks : g_recvHooks;
    }
    if (hooks.empty()) return;
    int pktId = e.data.empty() ? -1 : (unsigned char)e.data[0];
    bool any = false;
    for (const auto& h : hooks) {
        if (h.packetId < 0 || h.packetId == pktId) { any = true; break; }
    }
    if (!any) return;
    uint64_t mk = FindHelper("raknet_make_packet");
    uint64_t disp = FindHelper("raknet_dispatch");
    if (!mk || !disp) return;
    std::vector<TValue> pkArgs = {
        MakeString(e.data), tvNum(e.priority), tvNum(e.reliability), tvNum(e.channel),
        tvBool(e.broadcast), tvNum((double)e.receipt)
    };
    std::vector<TValue> pkRes;
    if (!CallClosure(mk, pkArgs, 1, pkRes) || pkRes.empty() || pkRes[0].tt != TT_TABLE) return;
    TValue pkt = pkRes[0];
    for (const auto& h : hooks) {
        if (h.packetId >= 0 && h.packetId != pktId) continue;
        std::vector<TValue> a = { tvObj(h.fn, TT_FUNCTION), pkt };
        std::vector<TValue> rr;
        CallClosure(disp, a, 0, rr);
    }
}

int ReadNormalizedSend(const std::vector<TValue>& args, std::string& out, int& priority, int& reliability, int& channel) {
    uint64_t helper = FindHelper("raknet_prepare_send");
    if (!helper) return -1;
    std::vector<TValue> r;
    int status = 0;
    if (!CallClosure(helper, args, -1, r, &status, true)) return -1;
    if (status != 0 || r.size() < 4) return -1;
    if (r[0].tt != TT_STRING || r[1].tt != TT_NUMBER || r[2].tt != TT_NUMBER || r[3].tt != TT_NUMBER) return -1;
    out = ReadTString(r[0].val);
    double d = 0;
    memcpy(&d, &r[1].val, 8); priority = (int)d;
    memcpy(&d, &r[2].val, 8); reliability = (int)d;
    memcpy(&d, &r[3].val, 8); channel = (int)d;
    return 0;
}

} // namespace

void InitializeRakNetHooks() {
    RequestRakNetPump();
}

void RequestRakNetPump() {
    g_pumpRequested.store(true, std::memory_order_release);
    NotifyMainThreadWork();
}

bool RakNetWantsMainThreadWork() {
    return g_pumpRequested.load(std::memory_order_acquire) || RakNetHasPendingEvents();
}

void PumpRakNetHooks() {
    if (!g_pumpRequested.exchange(false, std::memory_order_acq_rel)) return;
    static uint64_t sLastRootsRefresh = 0;
    if (g_lua.ready && g_lua.L) {
        uint64_t now = GetTickCount64();
        bool rootsMissing = g_netClientInst.load(std::memory_order_acquire) == 0;
        bool connStale = !g_connHook.ours || !g_connHook.object ||
                         S64(g_connHook.object) != (uint64_t)g_connHook.ours;
        bool refresh = g_rootsDirty.exchange(false, std::memory_order_acq_rel) || rootsMissing;
        if (!refresh && connStale && now - sLastRootsRefresh >= 2000) refresh = true;
        if (refresh) {
            sLastRootsRefresh = now;
            ResolveNetworkRoots();
        }
    }
    EnsureRakNetHooks();
}

void ResetRakNetState() {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_sendHooks.clear();
    g_recvHooks.clear();
    g_events.clear();
    g_sentCount.store(0, std::memory_order_relaxed);
    g_receivedCount.store(0, std::memory_order_relaxed);
    g_injectedCount.store(0, std::memory_order_relaxed);
    g_netClientInst.store(0, std::memory_order_release);
    g_clientReplicatorInst.store(0, std::memory_order_release);
    g_rootsDirty.store(true, std::memory_order_release);
    g_pumpRequested.store(true, std::memory_order_release);
}

bool RakNetHasPendingEvents() {
    std::lock_guard<std::mutex> lk(g_mutex);
    return !g_events.empty();
}

void DrainRakNetEvents() {
    for (;;) {
        NetEvent e;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_events.empty()) break;
            e = std::move(g_events.front());
            g_events.pop_front();
        }
        if (g_lua.ready && g_lua.L) DispatchEventToHooks(e);
    }
}

int __fastcall fn_ns_raknet_init(void*) {
    EnsureRakNetHooks();
    RequestRakNetPump();
    LRET(tvBool(g_ready.load(std::memory_order_acquire)));
}

int __fastcall fn_raknet_send(void*) {
    std::vector<TValue> args;
    int n = NArgs();
    for (int i = 1; i <= n; ++i) {
        TValue* a = Arg(i);
        args.push_back(a ? *a : tvNil());
    }
    std::string data;
    int priority = 2, reliability = 3, channel = 0;
    if (ReadNormalizedSend(args, data, priority, reliability, channel) != 0) LRET(tvBool(false));

    // Prefer the active RbxTransport connection when hooked.
    if (g_connHook.ours && g_connHook.object) {
        uint64_t conn = g_connHook.object;
        if (S64(conn) == (uint64_t)g_connHook.ours) {
            int arg2 = g_sendArg2.load(std::memory_order_relaxed);
            if (InjectRtcPacket(conn, data.data(), (uint32_t)data.size(), arg2)) {
                EnqueuePacket(true, data.data(), (uint32_t)data.size(), 1, 3, 0, false, 0);
                g_injectedCount.fetch_add(1, std::memory_order_relaxed);
                LRET(tvBool(true));
            }
        }
    }

    if (!g_origSendRaw) return RaiseLuaError("raknet.send: RakNet transport is not available");
    uint64_t peer = 0;
    uint8_t addr[64]{};
    bool hasAddr = false;
    {
        std::lock_guard<std::mutex> lk(g_peerMutex);
        peer = g_peer;
        hasAddr = g_hasAddress;
        memcpy(addr, g_address, sizeof(addr));
    }
    if (!peer || !hasAddr) return RaiseLuaError("raknet.send: not ready yet (wait for the client to send a packet, then retry)");
    uint32_t receipt = g_origSendRaw((void*)peer, data.data(), (int)data.size(), priority, reliability, (uint8_t)channel,
                                     addr, false, 0);
    (void)receipt;
    g_injectedCount.fetch_add(1, std::memory_order_relaxed);
    LRET(tvBool(true));
}

int __fastcall fn_raknet_receive(void*) {
    std::vector<TValue> args;
    int n = NArgs();
    for (int i = 1; i <= n; ++i) {
        TValue* a = Arg(i);
        args.push_back(a ? *a : tvNil());
    }
    std::string data;
    int priority = 2, reliability = 3, channel = 0;
    if (ReadNormalizedSend(args, data, priority, reliability, channel) != 0) LRET(tvBool(false));
    NetEvent e;
    e.send = false;
    e.data = data;
    e.priority = priority;
    e.reliability = reliability;
    e.channel = channel;
    DispatchEventToHooks(e);
    LRET(tvBool(true));
}

static int AddHook(bool send) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) {
        return RaiseLuaError(send ? "raknet.add_send_hook expects a function" : "raknet.add_receive_hook expects a function");
    }
    int packetId = -1;
    TValue* idArg = Arg(2);
    if (idArg && idArg->tt == TT_NUMBER) {
        double d = 0;
        memcpy(&d, &idArg->val, 8);
        if (d >= -1 && d <= 255) packetId = (int)d;
    }
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto& hooks = send ? g_sendHooks : g_recvHooks;
        bool exists = false;
        for (const auto& h : hooks) if (h.fn == a->val) { exists = true; break; }
        if (!exists) hooks.push_back(HookEntry{ a->val, send ? -1 : packetId });
    }
    RootLuaValue(*a);
    LRET(*a);
}

int __fastcall fn_raknet_add_send_hook(void*) { return AddHook(true); }
int __fastcall fn_raknet_add_receive_hook(void*) { return AddHook(false); }

static int RemoveHook(bool send) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_FUNCTION) LRET(tvBool(false));
    bool removed = false;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        auto& hooks = send ? g_sendHooks : g_recvHooks;
        auto it = std::remove_if(hooks.begin(), hooks.end(), [&](const HookEntry& h) { return h.fn == a->val; });
        removed = it != hooks.end();
        hooks.erase(it, hooks.end());
    }
    LRET(tvBool(removed));
}

int __fastcall fn_raknet_remove_send_hook(void*) { return RemoveHook(true); }
int __fastcall fn_raknet_remove_receive_hook(void*) { return RemoveHook(false); }

int __fastcall fn_raknet_clear_send_hooks(void*) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_sendHooks.clear();
    LRET(tvBool(true));
}

int __fastcall fn_raknet_clear_receive_hooks(void*) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_recvHooks.clear();
    LRET(tvBool(true));
}

static int GetHooks(bool send) {
    std::vector<uint64_t> hooks;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        const auto& src = send ? g_sendHooks : g_recvHooks;
        for (const auto& h : src) hooks.push_back(h.fn);
    }
    std::vector<TValue> args;
    args.push_back(tvNum((double)hooks.size()));
    for (uint64_t h : hooks) args.push_back(tvObj(h, TT_FUNCTION));
    std::vector<TValue> rr;
    if (CallHelper("list_build", args, rr) && !rr.empty()) LRET(rr[0]);
    LRET(tvNil());
}

int __fastcall fn_raknet_get_send_hooks(void*) { return GetHooks(true); }
int __fastcall fn_raknet_get_receive_hooks(void*) { return GetHooks(false); }

int __fastcall fn_raknet_is_enabled(void*) {
    LRET(tvBool(true));
}

int __fastcall fn_raknet_hook_all(void*) {
    LRET(tvBool(g_ready.load(std::memory_order_acquire)));
}

int __fastcall fn_raknet_get_stats(void*) {
    uint64_t sendHooks = 0, recvHooks = 0, pending = 0;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        sendHooks = g_sendHooks.size();
        recvHooks = g_recvHooks.size();
        pending = g_events.size();
    }
    std::vector<TValue> kv = {
        MakeString("sent"), tvNum((double)g_sentCount.load(std::memory_order_relaxed)),
        MakeString("received"), tvNum((double)g_receivedCount.load(std::memory_order_relaxed)),
        MakeString("injected"), tvNum((double)g_injectedCount.load(std::memory_order_relaxed)),
        MakeString("rp_sendraw"), tvNum((double)g_cRpSendRaw.load(std::memory_order_relaxed)),
        MakeString("rp_sendstream"), tvNum((double)g_cRpSendStream.load(std::memory_order_relaxed)),
        MakeString("rp_sendshared"), tvNum((double)g_cRpSendShared.load(std::memory_order_relaxed)),
        MakeString("rp_recv"), tvNum((double)g_cRpRecv.load(std::memory_order_relaxed)),
        MakeString("conn_sendraw"), tvNum((double)g_cConnSendRaw.load(std::memory_order_relaxed)),
        MakeString("conn_send"), tvNum((double)g_cConnSend.load(std::memory_order_relaxed)),
        MakeString("conn_recv"), tvNum((double)g_cConnRecv.load(std::memory_order_relaxed)),
        MakeString("send_hooks"), tvNum((double)sendHooks),
        MakeString("receive_hooks"), tvNum((double)recvHooks),
        MakeString("pending"), tvNum((double)pending),
        MakeString("enabled"), tvBool(g_ready.load(std::memory_order_acquire)),
        MakeString("transport"), MakeString("raknet")
    };
    std::vector<TValue> rr;
    if (CallHelper("table_build", kv, rr) && !rr.empty()) LRET(rr[0]);
    LRET(tvNil());
}
