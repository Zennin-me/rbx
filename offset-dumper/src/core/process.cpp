#include "process.hpp"

#include <tlhelp32.h>
#include <psapi.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace rbx {

namespace {

using NtProtectVirtualMemoryFn = LONG(NTAPI*)(HANDLE, PVOID*, PSIZE_T, ULONG, PULONG);

NtProtectVirtualMemoryFn nt_protect_virtual_memory() {
    static NtProtectVirtualMemoryFn fn = []() -> NtProtectVirtualMemoryFn {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        if (!nt) return nullptr;
        return reinterpret_cast<NtProtectVirtualMemoryFn>(
            reinterpret_cast<void*>(GetProcAddress(nt, "NtProtectVirtualMemory")));
    }();
    return fn;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                        nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len,
                        nullptr, nullptr);
    return out;
}

}  // namespace

uint32_t find_process_id(const std::wstring& exe_name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    uint32_t pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exe_name.c_str()) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

std::optional<std::string> version_hash_from_path(const std::string& path) {
    std::string p = path;
    std::replace(p.begin(), p.end(), '\\', '/');
    const std::string needle = "version-";
    size_t pos = p.rfind(needle);
    if (pos == std::string::npos) return std::nullopt;
    const size_t begin = pos + needle.size();
    size_t end = begin;
    while (end < p.size() && ((p[end] >= '0' && p[end] <= '9') ||
                              (p[end] >= 'a' && p[end] <= 'f') ||
                              (p[end] >= 'A' && p[end] <= 'F'))) {
        ++end;
    }
    if (end - begin < 8) return std::nullopt;
    return p.substr(pos, end - pos);
}

Process::~Process() { close(); }

void Process::close() {
    if (handle_) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
    pid_ = 0;
}

bool Process::open(uint32_t pid) {
    close();
    if (!pid) return false;
    const DWORD access = PROCESS_VM_READ | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION;
    handle_ = OpenProcess(access, FALSE, pid);
    if (!handle_) return false;
    pid_ = pid;
    return true;
}

bool Process::open_by_name(const std::wstring& exe_name, uint32_t* out_pid) {
    const uint32_t pid = find_process_id(exe_name);
    if (out_pid) *out_pid = pid;
    return open(pid);
}

std::vector<ModuleInfo> Process::enumerate_modules() const {
    std::vector<ModuleInfo> out;
    if (!handle_) return out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid_);
    if (snap == INVALID_HANDLE_VALUE) return out;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            ModuleInfo m;
            m.name = me.szModule;
            m.path = wide_to_utf8(me.szExePath);
            m.base = reinterpret_cast<uint64_t>(me.modBaseAddr);
            // MODULEENTRY32W has no SizeOfImage; read it from the remote PE header.
            IMAGE_DOS_HEADER dos{};
            IMAGE_NT_HEADERS64 nt{};
            if (read(m.base, &dos, sizeof(dos)) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
                read(m.base + dos.e_lfanew, &nt, sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE) {
                m.size = nt.OptionalHeader.SizeOfImage;
            }
            out.push_back(std::move(m));
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return out;
}

std::optional<ModuleInfo> Process::find_module(const std::wstring& name) const {
    for (auto& m : enumerate_modules()) {
        if (_wcsicmp(m.name.c_str(), name.c_str()) == 0) return m;
    }
    return std::nullopt;
}

std::optional<ModuleInfo> Process::main_module() const {
    const auto mods = enumerate_modules();
    if (mods.empty()) return std::nullopt;
    for (auto& m : mods) {
        if (m.base == 0) continue;
        // Match by process executable name.
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (pe.th32ProcessID == pid_ && _wcsicmp(pe.szExeFile, m.name.c_str()) == 0) {
                        CloseHandle(snap);
                        return m;
                    }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
    }
    return mods.front();
}

bool Process::read(uint64_t address, void* buffer, size_t size) const {
    if (!handle_ || !buffer || size == 0) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(address), buffer, size, &got) &&
           got == size;
}

bool Process::write(uint64_t address, const void* buffer, size_t size) const {
    if (!handle_ || !buffer || size == 0) return false;
    SIZE_T written = 0;
    return WriteProcessMemory(handle_, reinterpret_cast<LPVOID>(address), buffer, size, &written) &&
           written == size;
}

bool Process::read_cstring(uint64_t address, std::string& out, size_t max_len) const {
    out.clear();
    if (!is_canonical_user_ptr(address)) return false;
    char buf[256]{};
    const size_t want = std::min(max_len, sizeof(buf) - 1);
    SIZE_T got = 0;
    if (!ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(address), buf, want, &got) || got == 0)
        return false;
    const size_t len = strnlen(buf, got);
    if (len == 0 || len > max_len) return false;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(buf[i]);
        if (c < 0x20 || c >= 0x7F) return false;
    }
    out.assign(buf, len);
    return true;
}

bool Process::protect_once(uint64_t address, size_t size, uint32_t new_protect,
                           uint32_t& old_protect) const {
    auto fn = nt_protect_virtual_memory();
    if (!fn) return false;
    PVOID base = reinterpret_cast<PVOID>(address);
    SIZE_T region = size;
    ULONG oldp = 0;
    const LONG st = fn(handle_, &base, &region, new_protect, &oldp);
    old_protect = oldp;
    return st >= 0;
}

bool Process::read_memory_with_fallback(uint64_t address, void* buffer, size_t size) const {
    if (!handle_ || !buffer || size == 0) return false;
    SIZE_T got = 0;
    if (ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(address), buffer, size, &got) &&
        got == size) {
        return true;
    }
    // Try page-by-page with protection changes.
    uint8_t* out = static_cast<uint8_t*>(buffer);
    const uint64_t page_size = 0x1000;
    const uint64_t first_page = address & ~(page_size - 1);
    const uint64_t last_page = (address + size - 1) & ~(page_size - 1);
    for (uint64_t page = first_page; page <= last_page; page += page_size) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(handle_, reinterpret_cast<LPCVOID>(page), &mbi, sizeof(mbi))) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const uint64_t copy_begin = std::max(page, address);
        const uint64_t copy_end = std::min(page + page_size, address + size);
        const size_t copy_len = static_cast<size_t>(copy_end - copy_begin);
        uint8_t* dst = out + (copy_begin - address);

        got = 0;
        if (ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(copy_begin), dst, copy_len, &got) &&
            got == copy_len) {
            continue;
        }
        uint32_t oldp = 0;
        bool changed = protect_once(page, page_size, PAGE_EXECUTE_READ, oldp);
        if (!changed) changed = protect_once(page, page_size, PAGE_READONLY, oldp);
        if (!changed) return false;
        got = 0;
        const bool ok = ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(copy_begin), dst, copy_len, &got) &&
                        got == copy_len;
        uint32_t dummy = 0;
        protect_once(page, page_size, mbi.Protect, dummy);
        if (!ok) return false;
    }
    return true;
}

bool Process::dump_module_flat(const ModuleInfo& mod, std::vector<uint8_t>& out,
                               DumpStats* stats) const {
    DumpStats local{};
    out.assign(mod.size, 0);
    if (!handle_ || mod.base == 0 || mod.size == 0) return false;

    uint64_t cursor = mod.base;
    const uint64_t end = mod.base + mod.size;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(handle_, reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi))) {
            cursor += 0x1000;
            ++local.failed;
            continue;
        }
        const uint64_t region_start = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        const uint64_t region_end = region_start + mbi.RegionSize;
        const uint64_t chunk_begin = std::max(cursor, region_start);
        const uint64_t chunk_end = std::min(end, region_end);

        if (mbi.State != MEM_COMMIT) {
            const uint32_t pages = static_cast<uint32_t>((chunk_end - chunk_begin + 0xFFF) / 0x1000);
            local.uncommitted += pages;
            cursor = chunk_end;
            continue;
        }

        for (uint64_t va = chunk_begin; va < chunk_end; va += 0x1000) {
            const size_t remain = static_cast<size_t>(std::min<uint64_t>(0x1000, end - va));
            uint8_t* dst = out.data() + (va - mod.base);
            SIZE_T got = 0;
            bool ok = ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(va), dst, remain, &got) &&
                      got == remain;
            if (ok) {
                ++local.direct;
                continue;
            }
            // Temporarily make the page readable. Hyperion allows NOACCESS -> PAGE_EXECUTE_READ
            // (and refuses transitions that add write access).
            uint32_t oldp = 0;
            bool changed = protect_once(va, 0x1000, PAGE_EXECUTE_READ, oldp);
            if (!changed) changed = protect_once(va, 0x1000, PAGE_READONLY, oldp);
            if (!changed) {
                ++local.failed;
                continue;
            }
            got = 0;
            ok = ReadProcessMemory(handle_, reinterpret_cast<LPCVOID>(va), dst, remain, &got) &&
                 got == remain;
            uint32_t dummy = 0;
            protect_once(va, 0x1000, mbi.Protect, dummy);
            if (ok) ++local.unprotected;
            else ++local.failed;
        }
        cursor = chunk_end;
    }
    if (stats) *stats = local;
    return true;
}

namespace {

uintptr_t decode_jmp(uint64_t at, const uint8_t* code, const Process& proc) {
    if (code[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, code + 1, 4);
        return static_cast<uintptr_t>(at + 5 + rel);
    }
    if (code[0] == 0xFF && code[1] == 0x25) {
        int32_t disp = 0;
        std::memcpy(&disp, code + 2, 4);
        uint64_t ptr = 0;
        if (proc.read(at + 6 + disp, &ptr, 8)) return static_cast<uintptr_t>(ptr);
    }
    if (code[0] == 0x48 && code[1] == 0xB8 && code[10] == 0xFF && code[11] == 0xE0) {
        uint64_t imm = 0;
        std::memcpy(&imm, code + 2, 8);
        return static_cast<uintptr_t>(imm);
    }
    if (code[0] == 0x49 && code[1] == 0xBB && code[10] == 0x41 && code[11] == 0xFF && code[12] == 0xE3) {
        uint64_t imm = 0;
        std::memcpy(&imm, code + 2, 8);
        return static_cast<uintptr_t>(imm);
    }
    return 0;
}

}  // namespace

std::optional<uint32_t> Process::resolve_kued_handler_rva(const ModuleInfo& dll_mod) const {
    if (!handle_ || dll_mod.base == 0 || dll_mod.size == 0) return std::nullopt;
    HMODULE nt_local = GetModuleHandleW(L"ntdll.dll");
    if (!nt_local) return std::nullopt;
    auto local_kued = reinterpret_cast<uintptr_t>(GetProcAddress(nt_local, "KiUserExceptionDispatcher"));
    if (!local_kued) return std::nullopt;
    const uint32_t kued_rva = static_cast<uint32_t>(local_kued - reinterpret_cast<uintptr_t>(nt_local));

    auto nt_remote = find_module(L"ntdll.dll");
    if (!nt_remote) return std::nullopt;

    uint8_t remote_bytes[32]{};
    if (!read(nt_remote->base + kued_rva, remote_bytes, sizeof(remote_bytes))) return std::nullopt;
    uintptr_t target = decode_jmp(nt_remote->base + kued_rva, remote_bytes, *this);
    if (target == 0) return std::nullopt;

    for (int hop = 0; hop < 3 && target; ++hop) {
        if (target >= dll_mod.base && target < dll_mod.base + dll_mod.size) break;
        uint8_t hop_bytes[32]{};
        if (!read(target, hop_bytes, sizeof(hop_bytes))) break;
        const uintptr_t next = decode_jmp(target, hop_bytes, *this);
        if (!next) break;
        target = next;
    }

    if (target < dll_mod.base || target >= dll_mod.base + dll_mod.size) return std::nullopt;

    // Hyperion's KiUserExceptionDispatcher hook is a short wrapper that calls the real handler.
    uint8_t wrap[32]{};
    if (read(target, wrap, sizeof(wrap))) {
        for (int i = 0; i < 24; ++i) {
            if (wrap[i] == 0xE8) {
                int32_t rel = 0;
                std::memcpy(&rel, wrap + i + 1, 4);
                const uintptr_t inner = target + i + 5 + rel;
                if (inner >= dll_mod.base && inner < dll_mod.base + dll_mod.size) {
                    target = inner;
                }
                break;
            }
        }
    }
    return static_cast<uint32_t>(target - dll_mod.base);
}

bool write_flat_pe_file(const std::string& path, const std::vector<uint8_t>& flat_image) {
    if (flat_image.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    std::vector<uint8_t> copy = flat_image;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(copy.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const size_t nt_off = static_cast<size_t>(dos->e_lfanew);
    if (nt_off + sizeof(IMAGE_NT_HEADERS64) > copy.size()) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(copy.data() + nt_off);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        sec[i].PointerToRawData = sec[i].VirtualAddress;
        sec[i].SizeOfRawData = sec[i].Misc.VirtualSize;
    }
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(copy.data()), static_cast<std::streamsize>(copy.size()));
    return static_cast<bool>(ofs);
}

}  // namespace rbx
