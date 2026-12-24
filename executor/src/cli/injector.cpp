#include "injector.hpp"
#include "ipc.hpp"
#include "win.hpp"
#include "../../include/patches.hpp"
#include "../dll/roblox/config.hpp"
#include <winternl.h>
#include <TlHelp32.h>
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <vector>
#include <filesystem>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")

namespace {

typedef LONG (NTAPI *NtSuspendProcess_t)(HANDLE);
typedef LONG (NTAPI *NtResumeProcess_t)(HANDLE);
typedef LONG (NTAPI *NtUnmapViewOfSection_t)(HANDLE, PVOID);
typedef NTSTATUS (NTAPI *NtQueryInformationProcess_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS (NTAPI *NtQueryObject_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS (NTAPI *NtQueryInformationWorkerFactory_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS (NTAPI *NtSetIoCompletion_t)(HANDLE, PVOID, PVOID, NTSTATUS, ULONG_PTR);
typedef NTSTATUS (NTAPI *NtCreateSection_t)(PHANDLE, ACCESS_MASK, PVOID, PLARGE_INTEGER, ULONG, ULONG, HANDLE);
typedef NTSTATUS (NTAPI *NtMapViewOfSection_t)(HANDLE, HANDLE, PVOID*, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG, ULONG);

struct PROCESS_HANDLE_TABLE_ENTRY_INFO {
    HANDLE HandleValue;
    ULONG_PTR HandleCount;
    ULONG_PTR PointerCount;
    ACCESS_MASK GrantedAccess;
    ULONG ObjectTypeIndex;
    ULONG HandleAttributes;
    ULONG Reserved;
};
struct PROCESS_HANDLE_SNAPSHOT_INFORMATION {
    ULONG_PTR NumberOfHandles;
    ULONG_PTR Reserved;
    PROCESS_HANDLE_TABLE_ENTRY_INFO Handles[1];
};
struct WORKER_FACTORY_BASIC_INFORMATION {
    LARGE_INTEGER Timeout, RetryTimeout, IdleTimeout;
    BOOLEAN Paused, TimerSet, QueuedToExWorker, MayCreate, CreateInProgress, InsertedIntoQueue, Shutdown;
    ULONG BindingCount, ThreadMinimum, ThreadMaximum, PendingWorkerCount, WaitingWorkerCount, TotalWorkerCount, ReleaseCount;
    LONGLONG InfiniteWaitGoal;
    PVOID StartRoutine, StartParameter;
    HANDLE ProcessId;
    SIZE_T StackReserve, StackCommit;
    NTSTATUS LastThreadCreationStatus;
};

bool IsFileBackedView(HANDLE h, uint64_t addr) {
    wchar_t path[MAX_PATH]{};
    return GetMappedFileNameW(h, (void*)addr, path, MAX_PATH) != 0;
}

std::wstring QueryType(HANDLE dup, NtQueryObject_t qo) {
    std::vector<uint8_t> buf(0x10000);
    ULONG len = 0;
    NTSTATUS st = qo(dup, 2, buf.data(), (ULONG)buf.size(), &len);
    if (st == (NTSTATUS)0xC0000004) {
        buf.resize(len + 0x1000);
        st = qo(dup, 2, buf.data(), (ULONG)buf.size(), &len);
    }
    if (st < 0) return L"";
    auto* u = (UNICODE_STRING*)buf.data();
    return std::wstring(u->Buffer, u->Length / 2);
}

// Build an equivalent patch whose first bytes differ from the public patch
// table while preserving the patched control flow.
bool BuildStealthPatch(const std::vector<uint8_t>& expected, const uint8_t* orig, size_t origAvail,
                       std::vector<uint8_t>& out) {
    auto eq = [&](std::initializer_list<uint8_t> v) {
        return expected.size() == v.size() && std::equal(expected.begin(), expected.end(), v.begin());
    };
    if (eq({ 0xFF, 0xE0, 0xC3 })) { out = { 0xFF, 0xE0, 0x90 }; return true; }
    if (eq({ 0xFF, 0xE0 })) { out = { 0xFF, 0xE0 }; return true; }
    if (eq({ 0x90, 0xE9 })) {
        // Original site is a 6-byte near conditional branch. Replace it with a
        // near JMP at the same site to the same target (the branch was forced).
        if (origAvail < 6 || orig[0] != 0x0F || (orig[1] & 0xF0) != 0x80) return false;
        uint32_t disp = (uint32_t)orig[2] | ((uint32_t)orig[3] << 8) |
                        ((uint32_t)orig[4] << 16) | ((uint32_t)orig[5] << 24);
        uint32_t nd = disp + 1; // target = site+6+disp = (site+5)+nd
        out = { 0xE9, (uint8_t)(nd & 0xFF), (uint8_t)((nd >> 8) & 0xFF),
                (uint8_t)((nd >> 16) & 0xFF), (uint8_t)((nd >> 24) & 0xFF), 0x90 };
        return true;
    }
    if (eq({ 0x31, 0xC0 })) { out = { 0x33, 0xC0 }; return true; } // xor eax,eax alt encoding
    if (eq({ 0xC3 })) { out = { 0xC2, 0x00, 0x00 }; return true; } // ret 0
    if (eq({ 0x41, 0xB0, 0x01, 0x90, 0x90, 0x90, 0x90, 0x90 })) {
        out = { 0x41, 0xB0, 0x01, 0x0F, 0x1F, 0x44, 0x00, 0x00 }; // mov r8b,1; 5-byte nop
        return true;
    }
    if (eq({ 0x41, 0xB1, 0x01, 0x90, 0x90, 0x90, 0x90, 0x90 })) {
        out = { 0x41, 0xB1, 0x01, 0x0F, 0x1F, 0x44, 0x00, 0x00 }; // mov r9b,1; 5-byte nop
        return true;
    }
    if (eq({ 0x38, 0xC9, 0x90, 0x90, 0x90 })) {
        out = { 0x39, 0xC9, 0x0F, 0x1F, 0x00 }; // cmp ecx,ecx; 3-byte nop
        return true;
    }
    if (eq({ 0x38, 0xC0, 0x90, 0x90, 0x90 })) {
        out = { 0x39, 0xC0, 0x0F, 0x1F, 0x00 }; // cmp eax,eax; 3-byte nop
        return true;
    }
    if (eq({ 0x90, 0x90 })) { out = { 0x66, 0x90 }; return true; }
    if (eq({ 0x90, 0x90, 0x90 })) { out = { 0x0F, 0x1F, 0x00 }; return true; }
    if (eq({ 0x90, 0x90, 0x90, 0x90 })) {
        out = { 0x0F, 0x1F, 0x40, 0x00 }; // 4-byte nop
        return true;
    }
    if (eq({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 })) {
        out = { 0x0F, 0x1F, 0x44, 0x00, 0x00, 0x90 }; // 5-byte nop + nop
        return true;
    }
    if (eq({ 0xEB })) {
        // Original site is a short conditional branch (70..7F) that is forced.
        // Keep the raw EB encoding: NOP-filling the skipped block broke control
        // flow on c1f9d027 because several guards target overlapping byte ranges.
        if (origAvail < 2 || orig[0] < 0x70 || orig[0] > 0x7F) return false;
        out = { 0xEB };
        return true;
    }
    return false;
}

std::wstring StageExecutorDll(const std::wstring& src, bool quiet) {
    if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) return src;
    wchar_t appdata[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata))) return src;
    const wchar_t* subdirs[] = { L"\\Roblox\\LocalStorage", L"\\Roblox\\logs" };
    for (auto* sub : subdirs) {
        std::wstring dir = std::wstring(appdata) + sub;
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring dst = dir + L"\\runtime_x64.dll";
        if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            if (!quiet) printf("[*] staged runtime module at %ls\n", dst.c_str());
            return dst;
        }
    }
    if (!quiet) printf("[!] could not stage executor DLL to a trusted path (error %lu); using original path\n", GetLastError());
    return src;
}

std::wstring ProcessImagePath(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t buf[MAX_PATH * 2];
    DWORD sz = (DWORD)_countof(buf);
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &sz)) out.assign(buf, sz);
    CloseHandle(h);
    return out;
}

bool IsPinnedProcess(DWORD pid) {
    std::wstring path = ProcessImagePath(pid);
    if (path.empty()) return false;
    std::wstring want = std::wstring(L"\\Versions\\") + Target::kVersion + L"\\RobloxPlayerBeta.exe";
    for (auto& c : path) c = (wchar_t)towlower(c);
    for (auto& c : want) c = (wchar_t)towlower(c);
    return path.size() >= want.size() &&
           path.compare(path.size() - want.size(), want.size(), want) == 0;
}

DWORD FindPinnedPid() {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{ sizeof(pe) };
    DWORD found = 0;
    if (Process32FirstW(s, &pe)) do {
        if (_wcsicmp(pe.szExeFile, L"RobloxPlayerBeta.exe") != 0) continue;
        if (IsPinnedProcess(pe.th32ProcessID)) { found = pe.th32ProcessID; break; }
    } while (Process32NextW(s, &pe));
    CloseHandle(s);
    return found;
}

// Reads the place ID from a running client's roblox:// launch command line so
// an unsupported build can be relaunched on the pinned profile in the same place.
uint64_t GetProcessPlaceId(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    uint64_t place = 0;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    auto qip = nt ? (NtQueryInformationProcess_t)GetProcAddress(nt, "NtQueryInformationProcess") : nullptr;
    if (qip) {
        ULONG len = 0;
        NTSTATUS st = qip(h, 60, nullptr, 0, &len);
        if ((st == (NTSTATUS)0xC0000004 || st == (NTSTATUS)0x80000005) && len > 0 && len < 0x10000) {
            std::vector<uint8_t> buf(len + 32, 0);
            ULONG ret = 0;
            st = qip(h, 60, buf.data(), (ULONG)buf.size(), &ret);
            if (st >= 0) {
                const wchar_t* ws = (const wchar_t*)buf.data();
                size_t n = buf.size() / sizeof(wchar_t);
                const wchar_t key[] = L"placeid=";
                for (size_t i = 0; i + 8 < n; ++i) {
                    bool hit = true;
                    for (size_t k = 0; k < 8; ++k) {
                        if (towlower(ws[i + k]) != key[k]) { hit = false; break; }
                    }
                    if (!hit) continue;
                    size_t p = i + 8;
                    unsigned long long v = 0;
                    while (p < n && iswdigit(ws[p])) {
                        v = v * 10 + (unsigned)(ws[p] - L'0');
                        ++p;
                        if (v > 0x7FFFFFFFFFFFFFFFULL) break;
                    }
                    if (v > 0) { place = (uint64_t)v; break; }
                }
            }
        }
    }
    CloseHandle(h);
    return place;
}

bool LaunchPinned(uint64_t place, bool quiet) {
    wchar_t url[160];
    if (place) {
        swprintf(url, L"roblox://experiences/start?placeId=%llu", (unsigned long long)place);
    } else {
        wcscpy_s(url, L"roblox://home");
    }
    wchar_t appdata[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata))) return false;
    std::wstring pinned = std::wstring(appdata) + L"\\Roblox\\Versions\\" + Target::kVersion + L"\\RobloxPlayerBeta.exe";
    if (GetFileAttributesW(pinned.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("[-] pinned Roblox %ls (%ls) is not installed; cannot launch a supported client\n",
               Target::kRobloxVersion, Target::kVersion);
        return false;
    }
    if (!quiet) {
        if (place) printf("[*] launching pinned Roblox %ls (place %llu)...\n",
                          Target::kRobloxVersion, (unsigned long long)place);
        else printf("[*] launching pinned Roblox %ls (home)...\n", Target::kRobloxVersion);
    }
    SHELLEXECUTEINFOW sei{ sizeof(sei) };
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = pinned.c_str();
    sei.lpParameters = url;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        printf("[-] failed to launch pinned Roblox (%lu)\n", GetLastError());
        return false;
    }
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return true;
}

} // namespace

bool RemapAndPatch(DWORD pid, HANDLE h, bool quiet) {
    uint64_t dll = ModBase(pid, L"RobloxPlayerBeta.dll");
    if (!dll) { printf("[-] RobloxPlayerBeta.dll not found\n"); return false; }
    uint8_t hdr[0x1000];
    SIZE_T got = 0;
    if (!ReadProcessMemory(h, (void*)dll, hdr, sizeof(hdr), &got)) { printf("[-] cannot read DLL headers\n"); return false; }
    auto* nt = (IMAGE_NT_HEADERS64*)(hdr + ((IMAGE_DOS_HEADER*)hdr)->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    IMAGE_SECTION_HEADER bf{};
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (memcmp(sec[i].Name, ".byfron", 7) == 0) bf = sec[i];
    uint64_t sb = dll + (bf.VirtualAddress & ~0xFFFULL);
    size_t ss = (size_t)AlignUp(bf.Misc.VirtualSize, 0x1000);
    if (!ss) { printf("[-] .byfron section not found\n"); return false; }
    if (!IsFileBackedView(h, sb)) {
        if (!quiet) printf("[*] .byfron already remapped (patched)\n");
        return true;
    }

    HMODULE nt_ = GetModuleHandleW(L"ntdll.dll");
    auto susp = (NtSuspendProcess_t)GetProcAddress(nt_, "NtSuspendProcess");
    auto res = (NtResumeProcess_t)GetProcAddress(nt_, "NtResumeProcess");
    auto unmap = (NtUnmapViewOfSection_t)GetProcAddress(nt_, "NtUnmapViewOfSection");
    auto createSec = (NtCreateSection_t)GetProcAddress(nt_, "NtCreateSection");
    auto mapView = (NtMapViewOfSection_t)GetProcAddress(nt_, "NtMapViewOfSection");
    if (susp(h)) { printf("[-] NtSuspendProcess failed\n"); return false; }

    std::vector<uint8_t> img(ss);
    for (size_t o = 0; o < ss; o += 0x1000) {
        SIZE_T r = 0;
        if (!ReadProcessMemory(h, (void*)(sb + o), img.data() + o, 0x1000, &r) || r != 0x1000) {
            printf("[-] snapshot failed at +%zX\n", o);
            res(h);
            return false;
        }
    }

    // Apply equivalent patch encodings derived from the clean snapshot. They
    // preserve behavior but do not leave the exact bytes from the public patch
    // table in memory.
    std::vector<uint8_t> orig = img;
    int n = 0, stealthOk = 0, stealthFallback = 0;
    for (auto& p : Patches) {
        uint64_t a = dll + p.rva;
        if (a < sb || a >= sb + ss) continue;
        size_t off = (size_t)(a - sb);
        std::vector<uint8_t> bytes;
        bool ok = off < orig.size();
        if (ok) {
            size_t avail = orig.size() - off;
            ok = BuildStealthPatch(p.patch, orig.data() + off, avail, bytes) && off + bytes.size() <= img.size();
        }
        if (!ok) {
            bytes = p.patch;
            if (off + bytes.size() > img.size()) continue;
            ++stealthFallback;
        } else {
            ++stealthOk;
        }
        memcpy(img.data() + off, bytes.data(), bytes.size());
        ++n;
    }

    // Prepare a pagefile-backed section containing the patched .byfron image.
    // Mapping it into the target yields MEM_MAPPED pages instead of a
    // VirtualAllocEx MEM_PRIVATE region.
    HANDLE section = nullptr;
    bool useSection = createSec && mapView;
    if (useSection) {
        LARGE_INTEGER maxSize{};
        maxSize.QuadPart = (LONGLONG)ss;
        NTSTATUS cs = createSec(&section, 0x000F001F, nullptr, &maxSize, PAGE_EXECUTE_READWRITE, SEC_COMMIT, nullptr);
        if (cs < 0 || !section) {
            useSection = false;
            section = nullptr;
        } else {
            PVOID local = nullptr;
            SIZE_T localSize = ss;
            NTSTATUS ls = mapView(section, GetCurrentProcess(), &local, 0, 0, nullptr, &localSize, 1, 0, PAGE_EXECUTE_READWRITE);
            if (ls < 0 || !local || localSize < ss) {
                useSection = false;
                if (ls >= 0 && local) unmap(GetCurrentProcess(), local);
                CloseHandle(section);
                section = nullptr;
            } else {
                memcpy(local, img.data(), ss);
                unmap(GetCurrentProcess(), local);
            }
        }
    }

    LONG st = unmap(h, (void*)sb);
    if (st) {
        printf("[-] NtUnmapViewOfSection failed %08lX\n", (unsigned long)st);
        if (section) CloseHandle(section);
        res(h);
        return false;
    }

    bool mapped = false;
    if (useSection && section) {
        PVOID viewBase = (PVOID)sb;
        SIZE_T viewSize = ss;
        NTSTATUS ms = mapView(section, h, &viewBase, 0, 0, nullptr, &viewSize, 1, 0, PAGE_EXECUTE_READ);
        if (ms >= 0 && viewBase == (PVOID)sb) {
            mapped = true;
            FlushInstructionCache(h, viewBase, ss);
        } else {
            if (ms >= 0 && viewBase) unmap(h, viewBase);
            printf("[!] section-backed .byfron mapping failed (status %08lX); falling back to private allocation\n", (unsigned long)ms);
        }
    }

    if (!mapped) {
        void* a = VirtualAllocEx(h, (void*)sb, ss, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (a != (void*)sb) { printf("[-] VirtualAllocEx mismatch %p\n", a); if (section) CloseHandle(section); res(h); return false; }
        SIZE_T wr = 0;
        if (!WriteProcessMemory(h, a, img.data(), ss, &wr)) { printf("[-] WriteProcessMemory failed\n"); if (section) CloseHandle(section); res(h); return false; }
        DWORD old = 0;
        if (!VirtualProtectEx(h, a, ss, PAGE_EXECUTE_READ, &old)) { printf("[-] VirtualProtectEx failed\n"); if (section) CloseHandle(section); res(h); return false; }
        FlushInstructionCache(h, a, ss);
    }

    if (section) CloseHandle(section);
    res(h);
    if (!quiet) {
        printf("[+] remapped .byfron (%zX bytes) and applied %d patches [%s, stealth %d/%d]\n",
               ss, n, mapped ? "MEM_MAPPED" : "MEM_PRIVATE fallback", stealthOk, n);
        if (stealthFallback)
            printf("[!] %d patch site(s) used fallback encoding\n", stealthFallback);
    }
    return true;
}

bool PoolPartyInject(DWORD pid, HANDLE h, const std::wstring& dllPath, bool quiet) {
    HMODULE nt_ = GetModuleHandleW(L"ntdll.dll");
    auto qip = (NtQueryInformationProcess_t)GetProcAddress(nt_, "NtQueryInformationProcess");
    auto qo = (NtQueryObject_t)GetProcAddress(nt_, "NtQueryObject");
    auto qiwf = (NtQueryInformationWorkerFactory_t)GetProcAddress(nt_, "NtQueryInformationWorkerFactory");
    auto setioc = (NtSetIoCompletion_t)GetProcAddress(nt_, "NtSetIoCompletion");

    std::vector<uint8_t> buf(8 * 1024 * 1024);
    ULONG len = 0;
    NTSTATUS qs = qip(h, 51, buf.data(), (ULONG)buf.size(), &len);
    if (qs < 0) { printf("[-] handle snapshot failed %08lX\n", (long)qs); return false; }
    auto* snap = (PROCESS_HANDLE_SNAPSHOT_INFORMATION*)buf.data();

    HANDLE iocp = nullptr;
    for (int attempt = 0; attempt < 40 && !iocp; ++attempt) {
        if (attempt) Sleep(250);
        for (ULONG_PTR i = 0; i < snap->NumberOfHandles && !iocp; i++) {
            auto& e = snap->Handles[i];
            HANDLE dup = nullptr;
            if (!DuplicateHandle(h, (HANDLE)e.HandleValue, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS)) continue;
            if (QueryType(dup, qo) != L"TpWorkerFactory") { CloseHandle(dup); continue; }
            WORKER_FACTORY_BASIC_INFORMATION wfbi{};
            NTSTATUS w = qiwf(dup, 7, &wfbi, sizeof(wfbi), nullptr);
            HANDLE poolIocp = nullptr;
            SIZE_T rd = 0;
            if (w >= 0 && wfbi.StartParameter &&
                (wfbi.WaitingWorkerCount > 0 || wfbi.TotalWorkerCount > 0) &&
                ReadProcessMemory(h, (void*)((uint64_t)wfbi.StartParameter + 0x40), &poolIocp, 8, &rd) &&
                poolIocp) {
                HANDLE local = nullptr;
                if (DuplicateHandle(h, poolIocp, GetCurrentProcess(), &local, 0, FALSE, DUPLICATE_SAME_ACCESS) &&
                    QueryType(local, qo) == L"IoCompletion") {
                    iocp = local;
                } else if (local) CloseHandle(local);
            }
            CloseHandle(dup);
        }
    }
    if (!iocp) { printf("[-] no threadpool iocp found\n"); return false; }

    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    wcscat_s(sys, L"\\kernel32.dll");
    HMODULE k = LoadLibraryW(sys);
    uint64_t loadlib = (uint64_t)GetProcAddress(k, "LoadLibraryW");
    const wchar_t* path = dllPath.c_str();
    size_t plen = (wcslen(path) + 1) * sizeof(wchar_t);
    if (plen > 0x300) { printf("[-] path too long\n"); CloseHandle(iocp); return false; }

    uint64_t codeAddr = (uint64_t)VirtualAllocEx(h, nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!codeAddr) { printf("[-] remote alloc failed\n"); CloseHandle(iocp); return false; }

    std::vector<uint8_t> sc;
    auto emit = [&](std::initializer_list<uint8_t> b) { sc.insert(sc.end(), b.begin(), b.end()); };
    auto imm64 = [&](uint64_t v) { for (int i = 0; i < 8; i++) sc.push_back((v >> (8 * i)) & 0xFF); };
    emit({ 0x48, 0x83, 0xEC, 0x28 });
    emit({ 0x48, 0xB9 }); imm64(codeAddr + 0x200);
    emit({ 0x48, 0xB8 }); imm64(loadlib);
    emit({ 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3 });

    std::vector<uint8_t> page(0x1000, 0);
    memcpy(page.data(), sc.data(), sc.size());
    memcpy(page.data() + 0x200, path, plen);
    uint8_t direct[0x48]{};
    uint64_t cb = codeAddr;
    memcpy(direct + 0x38, &cb, 8);
    memcpy(page.data() + 0x100, direct, sizeof(direct));
    SIZE_T wr = 0;
    WriteProcessMemory(h, (void*)codeAddr, page.data(), page.size(), &wr);

    NTSTATUS ps = setioc(iocp, (void*)(codeAddr + 0x100), nullptr, 0, 0);
    CloseHandle(iocp);
    if (ps < 0) { printf("[-] NtSetIoCompletion failed %08lX\n", (long)ps); return false; }

    std::wstring mod = BaseName(path);
    for (int i = 0; i < 60; ++i) {
        Sleep(100);
        if (ModBase(pid, mod.c_str())) {
            if (!quiet) printf("[+] injected %ls\n", mod.c_str());
            return true;
        }
    }
    printf("[-] module load not detected\n");
    return false;
}

DWORD EnsureExecutor(DWORD requestedPid, uint64_t placeId, bool allowRelaunch, bool quiet, const std::wstring& processName) {
    std::wstring srcDllPath = ExeDir() + L"\\executor.dll";
    DWORD pid = 0;
    bool launched = false;

    if (requestedPid) {
        if (!ProcessAlive(requestedPid)) {
            printf("[-] process %lu is not running\n", requestedPid);
            return 0;
        }
        pid = requestedPid;
    } else if (!processName.empty()) {
        pid = FindPidByName(processName);
        if (!pid) {
            printf("[-] process '%ls' is not running\n", processName.c_str());
            return 0;
        }
    } else {
        pid = FindPid();
        if (pid && !ProcessAlive(pid)) pid = 0;
    }

    if (!pid) {
        if (!allowRelaunch) {
            printf("[-] no running Roblox process to attach to\n");
            return 0;
        }
        if (!LaunchPinned(placeId, quiet)) return 0;
        ULONGLONG t0 = GetTickCount64();
        while (!pid && GetTickCount64() - t0 < 30000) { Sleep(50); pid = FindPinnedPid(); }
        if (!pid) { printf("[-] Roblox process did not appear\n"); return 0; }
        launched = true;
    }

    // An attached executor already owns the pipe; don't touch .byfron again.
    if (PipeAlive(pid)) {
        WaitForPipeAndReady(pid, 15000);
        return pid;
    }

    // Pre-running clients launched from the normal Roblox shortcut/website may
    // be on a different build than the active profile. Never remap an
    // unsupported build with mismatched patches; relaunch the pinned build at
    // the same place and attach to that instead.
    if (!launched && !IsPinnedProcess(pid)) {
        DWORD oldPid = pid;
        uint64_t place = GetProcessPlaceId(oldPid);
        if (!place) place = placeId;
        printf("[!] running Roblox build does not match supported profile %ls (%ls)\n",
               Target::kVersion, Target::kRobloxVersion);
        if (place) printf("[*] relaunching pinned Roblox %ls at place %llu...\n",
                          Target::kRobloxVersion, (unsigned long long)place);
        else printf("[*] relaunching pinned Roblox %ls (home)...\n", Target::kRobloxVersion);
        if (!LaunchPinned(place, quiet)) return 0;
        DWORD np = 0;
        ULONGLONG t0 = GetTickCount64();
        while (GetTickCount64() - t0 < 30000) {
            Sleep(100);
            np = FindPinnedPid();
            if (np && np != oldPid) break;
            np = 0;
        }
        if (!np) { printf("[-] pinned Roblox process did not appear\n"); return 0; }
        pid = np;
        launched = true;
    }

    HANDLE h = OpenProcess(PROCESS_ALL_ACCESS | SYNCHRONIZE, FALSE, pid);
    if (!h) { printf("[-] OpenProcess failed (%lu)\n", GetLastError()); return 0; }

    uint64_t dllBase = ModBase(pid, L"RobloxPlayerBeta.dll");
    if (!dllBase) {
        printf("[-] PID %lu is not a supported Roblox client (RobloxPlayerBeta.dll is not loaded)\n", pid);
        CloseHandle(h);
        return 0;
    }
    bool remapped = false;
    if (dllBase) {
        uint8_t hdr[0x1000];
        SIZE_T got = 0;
        if (ReadProcessMemory(h, (void*)dllBase, hdr, sizeof(hdr), &got)) {
            auto* nt = (IMAGE_NT_HEADERS64*)(hdr + ((IMAGE_DOS_HEADER*)hdr)->e_lfanew);
            auto* sec = IMAGE_FIRST_SECTION(nt);
            IMAGE_SECTION_HEADER bf{};
            for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
                if (memcmp(sec[i].Name, ".byfron", 7) == 0) bf = sec[i];
            uint64_t sb = dllBase + (bf.VirtualAddress & ~0xFFFULL);
            if (sb) remapped = !IsFileBackedView(h, sb);
        }
    }

    if (!remapped) {
        if (!launched) {
            ULONGLONG ct = ProcessCreateTime(pid);
            FILETIME nowFt;
            GetSystemTimeAsFileTime(&nowFt);
            ULARGE_INTEGER n;
            n.LowPart = nowFt.dwLowDateTime;
            n.HighPart = nowFt.dwHighDateTime;
            double ageSec = (n.QuadPart > ct) ? (double)(n.QuadPart - ct) / 1e7 : 999.0;
            if (ageSec > 6.0 && !quiet)
                printf("[!] attaching to a long-running Roblox process (age %.1fs). Late remapping can destabilise the client; consider closing Roblox and re-running.\n", ageSec);
        } else {
            FILETIME nowFt;
            GetSystemTimeAsFileTime(&nowFt);
            ULARGE_INTEGER n;
            n.LowPart = nowFt.dwLowDateTime;
            n.HighPart = nowFt.dwHighDateTime;
            ULONGLONG ct = ProcessCreateTime(pid);
            double age = (n.QuadPart > ct) ? (double)(n.QuadPart - ct) / 1e7 : 0.0;
            if (age < 1.9) Sleep((DWORD)((1.9 - age) * 1000));
        }
        if (!RemapAndPatch(pid, h, quiet)) { CloseHandle(h); return 0; }
    } else if (!quiet) {
        printf("[*] Roblox already remapped; reusing\n");
    }
    CloseHandle(h);

    if (PipeAlive(pid)) {
        WaitForPipeAndReady(pid, 15000);
        return pid;
    }

    if (launched) {
        for (;;) {
            FILETIME nowFt;
            GetSystemTimeAsFileTime(&nowFt);
            ULARGE_INTEGER n;
            n.LowPart = nowFt.dwLowDateTime;
            n.HighPart = nowFt.dwHighDateTime;
            ULONGLONG ct = ProcessCreateTime(pid);
            double age = (n.QuadPart > ct) ? (double)(n.QuadPart - ct) / 1e7 : 99.0;
            if (age >= 13.5) break;
            if (!ProcessAlive(pid)) { printf("[-] Roblox exited before injection\n"); return 0; }
            Sleep(100);
        }
    }

    std::wstring injectPath = StageExecutorDll(srcDllPath, quiet);
    bool injected = false;
    for (int attempt = 0; attempt < 12 && !injected; ++attempt) {
        if (!ProcessAlive(pid)) { printf("[-] target process exited before injection\n"); return 0; }
        HANDLE hp = OpenProcess(PROCESS_ALL_ACCESS | SYNCHRONIZE, FALSE, pid);
        if (!hp) { Sleep(300); continue; }
        bool modLoaded = ModBase(pid, L"runtime_x64.dll") != 0 || ModBase(pid, L"executor.dll") != 0;
        if (modLoaded) {
            injected = true;
            CloseHandle(hp);
            break;
        }
        injected = PoolPartyInject(pid, hp, injectPath, quiet);
        CloseHandle(hp);
        if (!injected) Sleep(400);
    }
    if (!injected) { printf("[-] injection failed\n"); return 0; }
    if (WaitForPipeAndReady(pid, 20000)) {
        if (!quiet) printf("[+] executor ready (pid=%lu)\n", pid);
        return pid;
    }
    printf("[-] executor pipe did not become ready\n");
    return 0;
}
